#include <spine/v4/InstancedBatch.h>
#include <spine/EngineEvents.h>
#include <spine/v4/GpuMemory.h>

#include "renderer/backend/Device.h"
#include "renderer/backend/DeviceInfo.h"
#include "renderer/ccShaders.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

USING_NS_CC;

namespace spine {

	namespace {
		typedef playback::CachedAnimation Cached;

		// OpenGL ES 2.0 only guarantees 128 constants in the vertex shader. An instance takes 7, the projection matrix 4 and the size of the texture
		// 1.
		const int MAX_INSTANCES = 16;
		// Every group of slots has a mesh, which contains its vertices many times. An animation of a complex skeleton can have dozens of groups, so
		// the size of a mesh is limited:
		// with more vertices there are fewer copies and more draw calls. There must be at least this many copies, or merging would be useless.
		const size_t MESH_BYTES = 256 * 1024;
		const int MIN_INSTANCES = 4;
		const int INSTANCE_VECTORS = 7;
		// Has to be a power of two: the shader multiplies by its reciprocal to get the row, only then is nothing rounded.
		const int TEXTURE_WIDTH = 1024;

		struct Vertex {
			float u, v;
			/// The index within the vertices of a time, within the slot colors, and within the instances of this draw call
			float vertex, color, instance;
		};

		/// How many copies the mesh of a group of slots has
		int countCopies(size_t vertexCount, size_t indexCount) {
			const size_t bytes = std::max<size_t>(vertexCount * sizeof(Vertex) + indexCount * sizeof(unsigned short), 1);
			const int copies = std::max(MIN_INSTANCES, static_cast<int>(std::min<size_t>(MESH_BYTES / bytes, MAX_INSTANCES)));
			return std::max(1, std::min(copies, static_cast<int>(65535 / std::max<size_t>(vertexCount, 1))));
		}

		int getTextureHeight(const Cached &cached) {
			return std::max(1, static_cast<int>((cached.positions.size() / 2 + cached.colors.size() / 2 + TEXTURE_WIDTH - 1) / TEXTURE_WIDTH));
		}

		/// How much GPU memory the whole animation needs. Meshes with the same content are shared, so it may be a little less.
		size_t getRequiredBytes(const Cached &cached) {
			size_t bytes = static_cast<size_t>(TEXTURE_WIDTH) * getTextureHeight(cached) * 4;
			for (const Cached::PartList &list : cached.partLists)
				bytes += countCopies(list.vertexCount, list.indices.size()) * (list.vertexCount * sizeof(Vertex) + list.indices.size() * sizeof(unsigned short));
			return bytes;
		}

		const char *VERTEX_SHADER = R"(
attribute vec2 a_texCoord;
attribute vec3 a_indices;

#ifdef GL_ES
uniform highp sampler2D u_frames; // samplers are lowp by default, but the texture holds positions
#else
uniform sampler2D u_frames;
#endif
varying vec4 v_color;
varying vec2 v_texCoord;
uniform mat4 u_MVPMatrix;
uniform vec4 u_instances[MAX_INSTANCES * INSTANCE_VECTORS];
// Width, height and their reciprocals
uniform vec4 u_frameSize;

// A number of which the fraction is cut off must not come from a division or mix: a difference in the last bit becomes a difference of one.
// A GPU may be off by 2.5 units in the last place when dividing, and mix may be computed as a * (1 - t) + b * t, which is inexact even if
// both ends are the same. Multiplications, additions and subtractions are rounded as on the CPU.
vec4 readBytes(float index)
{
	float row = floor(index * u_frameSize.z);
	vec2 position = vec2((index - row * u_frameSize.x + 0.5) * u_frameSize.z, (row + 0.5) * u_frameSize.w);
	return floor(texture2DLod(u_frames, position, 0.0) * 255.0 + 0.5);
}

// Two 16 bit integers
vec2 readPair(float index)
{
	vec4 bytes = readBytes(index);
	return bytes.xz + bytes.yw * 256.0;
}

vec4 readColor(float index)
{
	return vec4(readPair(index), readPair(index + 1.0));
}

// Every step is the same as in CachedAnimation::draw, only then does the picture of both modes just differ in the last bit of the coordinates.
void main()
{
	// 1 / 255
	const float BYTE = 0.00392156862745098;
	int base = int(a_indices.z + 0.5) * INSTANCE_VECTORS;
	vec4 rowX = u_instances[base];
	vec4 rowY = u_instances[base + 1];
	vec4 rowZ = u_instances[base + 2];
	vec4 starts = u_instances[base + 3];
	vec4 scale = u_instances[base + 4];
	float ratio = rowX.w;

	vec2 local = u_instances[base + 5].xy + readPair(starts.x + a_indices.x) * scale.xy + readPair(starts.y + a_indices.x) * scale.zw;
	vec3 position = vec3(local, 1.0);
	gl_Position = u_MVPMatrix * vec4(dot(rowX.xyz, position), dot(rowY.xyz, position), dot(rowZ.xyz, position), 1.0);

	vec4 first = readColor(starts.z + a_indices.y);
	vec4 color = (first + (readColor(starts.w + a_indices.y) - first) * ratio) * u_instances[base + 6];
	if (color.a <= 0.0) color.rgb = vec3(0.0);
	else if (rowY.w > 0.5) color.rgb *= color.a * BYTE;
	v_color = floor(color) * BYTE;
	v_texCoord = a_texCoord;
}
)";

		const char *FRAGMENT_SHADER = CC_FRAGMENT_PRECISION R"(
varying vec4 v_color;
varying vec2 v_texCoord;
uniform sampler2D u_texture;

void main()
{
	gl_FragColor = v_color * texture2D(u_texture, v_texCoord);
}
)";
	}

	/// The positions of all times of an animation followed by all colors, as 16 bit integers. A texel holds two of them: a position, or two components
	/// of a color.
	struct InstancedBatch::FrameTexture {
		DataTexture texture;
		int firstColor;
		/// How much GPU memory this needs including all meshes
		size_t requiredBytes;
		int generation;
	};

	/// Several copies of the vertices and indices of a group of slots
	struct InstancedBatch::Mesh {
		/// The content of one copy, used to decide whether two groups of slots can share it
		std::vector<Vertex> vertices;
		std::vector<unsigned short> indices;
		int copies;
		int generation;
		std::unique_ptr<StaticBuffer> vertexBuffer, indexBuffer;
	};

	class InstancedBatch::Command : public CustomCommand {
	public:
		explicit Command(backend::ProgramState *prototype) : _state(prototype->clone()) {
			auto layout = _state->getVertexLayout();
			layout->setAttribute("a_texCoord", _state->getAttributeLocation("a_texCoord"), backend::VertexFormat::FLOAT2, offsetof(Vertex, u), false);
			layout->setAttribute("a_indices", _state->getAttributeLocation("a_indices"), backend::VertexFormat::FLOAT3, offsetof(Vertex, vertex), false);
			layout->setLayout(sizeof(Vertex));
			_locationMatrix = _state->getUniformLocation("u_MVPMatrix");
			_locationInstances = _state->getUniformLocation("u_instances");
			_locationFrameSize = _state->getUniformLocation("u_frameSize");
			_locationTexture = _state->getUniformLocation("u_texture");
			_locationFrames = _state->getUniformLocation("u_frames");
			getPipelineDescriptor().programState = _state;
			setDrawType(DrawType::ELEMENT);
			setPrimitiveType(PrimitiveType::TRIANGLE);
		}

		~Command() {
			CC_SAFE_RELEASE(_state);
		}

		void begin(float globalOrder, const std::shared_ptr<FrameTexture> &frames, const std::shared_ptr<Mesh> &mesh, Texture2D *texture, const BlendFunc &blend, const Mat4 &transform, uint32_t flags) {
			init(globalOrder, transform, flags);
			// The cache may be evicted before this frame ends.
			_frames = frames;
			_mesh = mesh;
			_count = 0;
			const Mat4 &projection = Director::getInstance()->getMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
			_state->setUniform(_locationMatrix, projection.m, sizeof(projection.m));
			const float width = static_cast<float>(TEXTURE_WIDTH), height = static_cast<float>(frames->texture.getHeight());
			const float size[4] = {width, height, 1 / width, 1 / height};
			_state->setUniform(_locationFrameSize, size, sizeof(size));
			_state->setTexture(_locationTexture, 0, texture->getBackendTexture());
			_state->setTexture(_locationFrames, 1, frames->texture.get());
			auto &blendDescriptor = getPipelineDescriptor().blendDescriptor;
			blendDescriptor.blendEnabled = true;
			blendDescriptor.sourceRGBBlendFactor = blendDescriptor.sourceAlphaBlendFactor = blend.src;
			blendDescriptor.destinationRGBBlendFactor = blendDescriptor.destinationAlphaBlendFactor = blend.dst;
			setVertexBuffer(mesh->vertexBuffer->get());
			setIndexBuffer(mesh->indexBuffer->get(), IndexFormat::U_SHORT);
		}

		bool isFull() const { return _count >= _mesh->copies; }

		/// The engine reads the command later in this frame, so more can be added after it was submitted.
		void append(const Cached::Moment &moment, const playback::DrawInput &input, const Mat4 &transform) {
			const float *m = transform.m;
			const Cached::Frame &a = *moment.a, &b = *moment.b;
			const Cached::Moment::Scale scale = moment.getScale();
			const float unit = Cached::getColorUnit();
			const float values[INSTANCE_VECTORS][4] = {
					{m[0], m[4], m[12], moment.ratio},
					{m[1], m[5], m[13], input.premultipliedAlpha ? 1.f : 0.f},
					{m[2], m[6], m[14], 0},
					{a.firstPosition / 2.f, b.firstPosition / 2.f, _frames->firstColor + a.firstColor / 2.f, _frames->firstColor + b.firstColor / 2.f},
					{scale.scaleXA, scale.scaleYA, scale.scaleXB, scale.scaleYB},
					{scale.baseX, scale.baseY, 0, 0},
					{input.tint.r * unit, input.tint.g * unit, input.tint.b * unit, input.tint.a * unit}};
			memcpy(_instances[_count], values, sizeof(values));
			_count++;
			_state->setUniform(_locationInstances, _instances, _count * sizeof(values));
			setIndexDrawInfo(0, _count * _mesh->indices.size());
		}

		void releaseResources() {
			_frames.reset();
			_mesh.reset();
			_state->setTexture(_locationTexture, 0, nullptr);
			_state->setTexture(_locationFrames, 1, nullptr);
			setVertexBuffer(nullptr);
			setIndexBuffer(nullptr, IndexFormat::U_SHORT);
		}

	private:
		backend::ProgramState *_state;
		backend::UniformLocation _locationMatrix, _locationInstances, _locationFrameSize, _locationTexture, _locationFrames;
		std::shared_ptr<FrameTexture> _frames;
		std::shared_ptr<Mesh> _mesh;
		int _count = 0;
		float _instances[MAX_INSTANCES][INSTANCE_VECTORS][4];
	};

	InstancedBatch::InstancedBatch() {
		// OpenGL ES 2.0 allows devices not to support textures in the vertex shader, since 3.0 all do. Other backends always have them.
		const int version = backend::Device::getInstance()->getDeviceInfo()->getGLESVersion();
		_isSupported = !version || version >= 30;
	}

	InstancedBatch::~InstancedBatch() {
	}

	InstancedBatch *InstancedBatch::getInstance() {
		// Never destroyed: commands hold GPU buffers, and the engine may be gone when static objects are destructed.
		static InstancedBatch *instance = new InstancedBatch();
		return instance;
	}

	void InstancedBatch::releaseIdle() {
		_open = Open();
		_position = Position();
		_commands.clear();
	}

	void InstancedBatch::onEngineReset() {
		releaseIdle();
		CC_SAFE_RELEASE_NULL(_prototype);
	}

	InstancedBatch::Command &InstancedBatch::nextCommand() {
		return _commands.next([this] {
			if (!_prototype) {
				const std::string defines = StringUtils::format("#define MAX_INSTANCES %d\n#define INSTANCE_VECTORS %d\n", MAX_INSTANCES, INSTANCE_VECTORS);
				backend::Program *program = backend::Device::getInstance()->newProgram(defines + VERTEX_SHADER, FRAGMENT_SHADER);
				_prototype = new backend::ProgramState(program);
				program->release();
			}
			return new Command(_prototype);
		});
	}

	bool InstancedBatch::fits(const Cached &cached, size_t limit) const {
		const std::shared_ptr<FrameTexture> frames = std::static_pointer_cast<FrameTexture>(cached.gpuData);
		if ((frames ? frames->requiredBytes : getRequiredBytes(cached)) <= limit) return true;
		cached.gpuData.reset();
		for (const Cached::PartList &list : cached.partLists) list.gpuData.reset();
		return false;
	}

	std::shared_ptr<InstancedBatch::FrameTexture> InstancedBatch::getFrameTexture(const Cached &cached) {
		std::shared_ptr<FrameTexture> frames = std::static_pointer_cast<FrameTexture>(cached.gpuData);
		if (frames && frames->generation == EngineEvents::getContextGeneration()) return frames;
		const size_t positionCount = cached.positions.size() / 2, colorCount = cached.colors.size() / 2;
		const int height = getTextureHeight(cached);
		if (height > Configuration::getInstance()->getMaxTextureSize()) return nullptr;
		// The low byte comes first, which makes two components of a color.
		std::vector<unsigned char> bytes(static_cast<size_t>(TEXTURE_WIDTH) * height * 4);
		if (positionCount) memcpy(bytes.data(), cached.positions.data(), positionCount * 4);
		if (colorCount) memcpy(bytes.data() + positionCount * 4, cached.colors.data(), colorCount * 4);
		frames.reset(new FrameTexture{{bytes, TEXTURE_WIDTH, height}, static_cast<int>(positionCount), getRequiredBytes(cached), EngineEvents::getContextGeneration()});
		cached.gpuData = frames;
		return frames;
	}

	std::shared_ptr<InstancedBatch::Mesh> InstancedBatch::getMesh(const Cached::PartList &parts) {
		std::shared_ptr<Mesh> mesh = std::static_pointer_cast<Mesh>(parts.gpuData);
		if (mesh && mesh->generation == EngineEvents::getContextGeneration()) return mesh;
		std::vector<Vertex> vertices;
		int color = 0;
		for (const Cached::Part &part : parts.parts) {
			for (int i = 0; i < part.vertexCount; i++) {
				const size_t index = vertices.size();
				vertices.push_back({parts.uvs[index * 2], parts.uvs[index * 2 + 1], static_cast<float>(index), static_cast<float>(color), 0});
			}
			color += part.hasDark ? 4 : 2;
		}
		// Most animations of a skeleton have the same slots.
		_meshes.erase(std::remove_if(_meshes.begin(), _meshes.end(), [](const std::weak_ptr<Mesh> &item) { return item.expired(); }), _meshes.end());
		for (const std::weak_ptr<Mesh> &item : _meshes) {
			const std::shared_ptr<Mesh> known = item.lock();
			if (known->generation != EngineEvents::getContextGeneration() || known->indices != parts.indices || known->vertices.size() != vertices.size() || memcmp(known->vertices.data(), vertices.data(), vertices.size() * sizeof(Vertex))) continue;
			parts.gpuData = known;
			return known;
		}
		mesh = std::make_shared<Mesh>();
		mesh->generation = EngineEvents::getContextGeneration();
		mesh->copies = countCopies(vertices.size(), parts.indices.size());
		std::vector<Vertex> allVertices;
		std::vector<unsigned short> allIndices;
		allVertices.reserve(vertices.size() * mesh->copies);
		allIndices.reserve(parts.indices.size() * mesh->copies);
		for (int copy = 0; copy < mesh->copies; copy++) {
			const size_t first = allVertices.size();
			for (Vertex vertex : vertices) {
				vertex.instance = static_cast<float>(copy);
				allVertices.push_back(vertex);
			}
			for (unsigned short index : parts.indices) allIndices.push_back(static_cast<unsigned short>(first + index));
		}
		mesh->vertexBuffer.reset(new StaticBuffer(backend::BufferType::VERTEX, allVertices));
		mesh->indexBuffer.reset(new StaticBuffer(backend::BufferType::INDEX, allIndices));
		mesh->vertices = std::move(vertices);
		mesh->indices = parts.indices;
		_meshes.push_back(mesh);
		parts.gpuData = mesh;
		return mesh;
	}

	ssize_t InstancedBatch::findIndex(const cocos2d::Vector<Node *> &children, const Node *node, ssize_t from) {
		// The parent visits its children in order. Searching from the last one on means that all of them are only passed once.
		for (ssize_t i = from; i < children.size(); i++)
			if (children.at(i) == node) return i;
		for (ssize_t i = 0; i < std::min(from, children.size()); i++)
			if (children.at(i) == node) return i;
		return -1;
	}

	void InstancedBatch::beginVisit(Node &node, const Mat4 &parentTransform) {
		if (isNewFrame()) {
			_commands.recycle();
			_open = Open();
			_position = Position();
		}
		/// Node has no public access to its model view matrix.
		struct ParentAccess : public Node {
			static const Mat4 &getModelViewTransform(const Node &parent) { return parent.*(&ParentAccess::_modelViewTransform); }
		};
		const Position previous = _position;
		_position.node = &node;
		_position.parent = node.getParent();
		_position.camera = Camera::getVisitingCamera();
		_position.index = -1;
		// When a parent visits its children, it passes its own matrix. The game may also call visit directly, for example to draw a single node into a
		// RenderTexture.
		// The render target may have changed between two nodes then, so they cannot be merged.
		if (!_position.parent || &parentTransform != &ParentAccess::getModelViewTransform(*_position.parent)) {
			close();
			return;
		}
		const cocos2d::Vector<Node *> &children = _position.parent->getChildren();
		const bool isSameParent = previous.parent == _position.parent && previous.index >= 0;
		_position.index = findIndex(children, &node, isSameParent ? previous.index + 1 : 0);
		// The position has not advanced, so the parent visits its children again, for example for another camera or RenderTexture.
		bool isNext = isSameParent && previous.camera == _position.camera && _position.index > previous.index && children.at(previous.index) == previous.node;
		// The parent draws itself between the children with a localZOrder below 0 and the others.
		isNext = isNext && (previous.node->getLocalZOrder() < 0) == (node.getLocalZOrder() < 0);
		for (ssize_t i = previous.index + 1; isNext && i < _position.index; i++) isNext = !children.at(i)->isVisible();
		if (!isNext) close();
	}

	bool InstancedBatch::add(Renderer *renderer, Node &node, bool canMerge, const Cached &cached, const Cached::Moment &moment, const playback::DrawInput &input, Texture2D *texture, const BlendFunc &blend, const Mat4 &transform, uint32_t flags) {
		// If draw is called without visit, it is not known what was drawn before.
		canMerge = canMerge && _position.node == &node && _position.index >= 0;
		if (canMerge && _open.command && !_open.command->isFull() && _open.cached == &cached && _open.partList == moment.a->partList && _open.texture == texture && _open.blend == blend && _open.globalOrder == node.getGlobalZOrder()) {
			_open.command->append(moment, input, transform);
			return true;
		}
		close();
		const std::shared_ptr<FrameTexture> frames = getFrameTexture(cached);
		if (!frames) return false;
		if (isNewFrame()) _commands.recycle();
		Command &command = nextCommand();
		command.begin(node.getGlobalZOrder(), frames, getMesh(cached.partLists[moment.a->partList]), texture, blend, transform, flags);
		command.append(moment, input, transform);
		renderer->addCommand(&command);
		if (!canMerge) return true;
		_open.command = &command;
		_open.cached = &cached;
		_open.partList = moment.a->partList;
		_open.texture = texture;
		_open.blend = blend;
		_open.globalOrder = node.getGlobalZOrder();
		return true;
	}
}

