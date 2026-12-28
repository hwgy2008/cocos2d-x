#include <spine/v4/SkinnedBatch.h>

#include "renderer/backend/Device.h"

#include <spine/Bone.h>
#include <spine/Skeleton.h>
#include <spine/SkeletonData.h>
#include <spine/Slot.h>
#include <spine/SlotData.h>
#include <spine/playback/DrawListBuilder.h>

#include <cstddef>

USING_NS_CC;

namespace spine {

	namespace {
		typedef playback::SkinningLayout Layout;

		// A combination of slots takes some dozens of KB of GPU memory. A skeleton data keeps this many at most.
		const size_t MAX_MESHES = 64;
		// When it is full, combinations that were used within this many frames are not replaced. That means they change too often, and uploading them
		// again and again would be slower than computing the vertices on the processor.
		const unsigned int MIN_IDLE_FRAMES = 60;

		const char *VERTEX_SHADER = R"(
attribute vec4 a_influence0;
attribute vec4 a_influence1;
attribute vec4 a_influence2;
attribute vec4 a_influence3;
attribute vec3 a_texCoordAndPart;

uniform mat4 u_MVPMatrix;
uniform vec4 u_bones[MAX_BONES * 2];
uniform vec4 u_lights[MAX_PARTS];
#ifdef TWO_COLOR
uniform vec4 u_darks[MAX_PARTS];
#endif

#ifdef GL_ES
varying lowp vec4 v_light;
varying lowp vec4 v_dark;
varying mediump vec2 v_texCoord;
#else
varying vec4 v_light;
varying vec4 v_dark;
varying vec2 v_texCoord;
#endif

vec2 transform(vec4 influence)
{
	int bone = int(influence.w + 0.5) * 2;
	vec3 local = vec3(influence.xy, 1.0);
	return vec2(dot(u_bones[bone].xyz, local), dot(u_bones[bone + 1].xyz, local)) * influence.z;
}

void main()
{
	vec2 position = transform(a_influence0) + transform(a_influence1) + transform(a_influence2) + transform(a_influence3);
	gl_Position = u_MVPMatrix * vec4(position, 0.0, 1.0);
	int part = int(a_texCoordAndPart.z + 0.5);
	v_light = u_lights[part];
#ifdef TWO_COLOR
	v_dark = u_darks[part];
#else
	v_dark = vec4(0.0);
#endif
	v_texCoord = a_texCoordAndPart.xy;
}
)";

		const char *FRAGMENT_SHADER = R"(
#ifdef GL_ES
precision mediump float;
varying lowp vec4 v_light;
varying lowp vec4 v_dark;
#else
varying vec4 v_light;
varying vec4 v_dark;
#endif
varying vec2 v_texCoord;
uniform sampler2D u_texture;

void main()
{
	vec4 texColor = texture2D(u_texture, v_texCoord);
#ifdef TWO_COLOR
	gl_FragColor.a = texColor.a * v_light.a;
	gl_FragColor.rgb = ((texColor.a - 1.0) * v_dark.a + 1.0 - texColor.rgb) * v_dark.rgb + texColor.rgb * v_light.rgb;
#else
	gl_FragColor = v_light * texColor;
#endif
}
)";

		backend::ProgramState *createProgramState(bool twoColorTint) {
			const std::string defines = StringUtils::format("#define MAX_BONES %d\n#define MAX_PARTS %d\n%s", Layout::MAX_BONES, Layout::MAX_PARTS, twoColorTint ? "#define TWO_COLOR\n" : "");
			backend::Program *program = backend::Device::getInstance()->newProgram(defines + VERTEX_SHADER, defines + FRAGMENT_SHADER);
			auto *state = new backend::ProgramState(program);
			program->release();
			return state;
		}

		void setLayout(backend::ProgramState &state) {
			auto layout = state.getVertexLayout();
			const char *const INFLUENCES[] = {"a_influence0", "a_influence1", "a_influence2", "a_influence3"};
			for (int i = 0; i < Layout::MAX_INFLUENCES; i++) layout->setAttribute(INFLUENCES[i], state.getAttributeLocation(INFLUENCES[i]), backend::VertexFormat::FLOAT4, offsetof(Layout::Vertex, influences) + i * 4 * sizeof(float), false);
			layout->setAttribute("a_texCoordAndPart", state.getAttributeLocation("a_texCoordAndPart"), backend::VertexFormat::FLOAT3, offsetof(Layout::Vertex, u), false);
			layout->setLayout(sizeof(Layout::Vertex));
		}
	}

	std::shared_ptr<SkinnedMeshes> SkinnedMeshes::acquire(const SkeletonData *data) {
		return playback::SharedPerData<SkinnedMeshes>::acquire(data);
	}

	Layout::Blocker SkinnedMeshes::find(const playback::DrawInput &input, unsigned int frame, std::shared_ptr<SkinnedMesh> &mesh) {
		const Layout::Blocker blocker = Layout::collectParts(input, _parts);
		if (blocker != Layout::Blocker::None) return blocker;
		for (auto entry = _entries.begin(); entry != _entries.end(); ++entry) {
			if (entry->mesh->getLayout().parts != _parts) continue;
			if (entry->mesh->isLost()) {
				_entries.erase(entry);
				break;
			}
			entry->lastUsedFrame = frame;
			mesh = entry->mesh;
			_entries.splice(_entries.begin(), _entries, entry);
			return Layout::Blocker::None;
		}
		if (_entries.size() >= MAX_MESHES) {
			if (frame - _entries.back().lastUsedFrame < MIN_IDLE_FRAMES) return Layout::Blocker::TooManyVertices;
			_entries.pop_back();
		}
		std::shared_ptr<Layout> layout(new Layout());
		const Layout::Blocker failure = layout->build(*input.skeleton, _parts);
		if (failure != Layout::Blocker::None) return failure;
		mesh.reset(new SkinnedMesh(layout));
		_entries.push_front({mesh, frame});
		return Layout::Blocker::None;
	}

	class SkinnedBatch::Command : public CustomCommand {
	public:
		Command(backend::ProgramState *prototype, bool twoColorTint) : _twoColorTint(twoColorTint), _state(prototype->clone()) {
			setLayout(*_state);
			_locationMatrix = _state->getUniformLocation("u_MVPMatrix");
			_locationBones = _state->getUniformLocation("u_bones");
			_locationLights = _state->getUniformLocation("u_lights");
			if (twoColorTint) _locationDarks = _state->getUniformLocation("u_darks");
			_locationTexture = _state->getUniformLocation("u_texture");
			getPipelineDescriptor().programState = _state;
			setDrawType(DrawType::ELEMENT);
			setPrimitiveType(PrimitiveType::TRIANGLE);
		}

		~Command() {
			CC_SAFE_RELEASE(_state);
		}

		bool prepare(const SkinnedMesh &mesh, const Layout::Draw &draw, const playback::DrawInput &input) {
			float lights[Layout::MAX_PARTS][4], darks[Layout::MAX_PARTS][4];
			bool isVisible = false;
			for (size_t i = 0; i < draw.parts.size(); i++) {
				const playback::SkinnedPart &part = mesh.getLayout().parts[draw.parts[i]];
				const playback::PartColors colors = playback::getPartColors(input, *input.skeleton->getSlots()[part.slot->getIndex()], *part.attachment, part.isRegion);
				isVisible = isVisible || !colors.transparent;
				// The slot is in GPU memory and cannot be removed. If all colors are 0, no blend mode changes the picture.
				const float scale = colors.transparent ? 0 : 1 / 255.f;
				for (int k = 0; k < 4; k++) {
					lights[i][k] = colors.light[k] * scale;
					darks[i][k] = colors.dark[k] * scale;
				}
			}
			if (!isVisible) return false;
			float bones[Layout::MAX_BONES][2][4];
			for (size_t i = 0; i < draw.bones.size(); i++) {
				auto &bone = *input.skeleton->getBones()[draw.bones[i]];
				const float matrix[2][4] = {{bone.getA(), bone.getB(), bone.getWorldX(), 0}, {bone.getC(), bone.getD(), bone.getWorldY(), 0}};
				memcpy(bones[i], matrix, sizeof(matrix));
			}
			_state->setUniform(_locationBones, bones, draw.bones.size() * sizeof(bones[0]));
			_state->setUniform(_locationLights, lights, draw.parts.size() * sizeof(lights[0]));
			if (_twoColorTint) _state->setUniform(_locationDarks, darks, draw.parts.size() * sizeof(darks[0]));
			return true;
		}

		void releaseResources() {
			_state->setTexture(_locationTexture, 0, nullptr);
			setVertexBuffer(nullptr);
			setIndexBuffer(nullptr, IndexFormat::U_SHORT);
		}

		void submit(Renderer *renderer, float globalOrder, const SkinnedMesh &mesh, const Layout::Draw &draw, Texture2D *texture, const BlendFunc &blend, const Mat4 &transform, uint32_t flags) {
			init(globalOrder, transform, flags);
			const Mat4 matrix = Director::getInstance()->getMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION) * transform;
			_state->setUniform(_locationMatrix, matrix.m, sizeof(matrix.m));
			_state->setTexture(_locationTexture, 0, texture->getBackendTexture());
			auto &blendDescriptor = getPipelineDescriptor().blendDescriptor;
			blendDescriptor.blendEnabled = true;
			blendDescriptor.sourceRGBBlendFactor = blendDescriptor.sourceAlphaBlendFactor = blend.src;
			blendDescriptor.destinationRGBBlendFactor = blendDescriptor.destinationAlphaBlendFactor = blend.dst;
			setVertexBuffer(mesh.getVertexBuffer());
			setIndexBuffer(mesh.getIndexBuffer(), IndexFormat::U_SHORT);
			setIndexDrawInfo(draw.firstIndex, draw.indexCount);
			renderer->addCommand(this);
		}

	private:
		const bool _twoColorTint;
		backend::ProgramState *_state;
		backend::UniformLocation _locationMatrix, _locationBones, _locationLights, _locationDarks, _locationTexture;
	};

	SkinnedBatch::SkinnedBatch() {
	}

	SkinnedBatch::~SkinnedBatch() {
	}

	SkinnedBatch *SkinnedBatch::getInstance() {
		// Never destroyed: commands hold GPU buffers, and the engine may be gone when static objects are destructed.
		static SkinnedBatch *instance = new SkinnedBatch();
		return instance;
	}

	void SkinnedBatch::releaseIdle() {
		for (CommandPool<Command> &pool : _commands) pool.clear();
	}

	void SkinnedBatch::onEngineReset() {
		releaseIdle();
		for (backend::ProgramState *&prototype : _prototypes) CC_SAFE_RELEASE_NULL(prototype);
	}

	bool SkinnedBatch::addCommand(Renderer *renderer, float globalOrder, const std::shared_ptr<SkinnedMesh> &mesh, const Layout::Draw &draw, const playback::DrawInput &input, Texture2D *texture, const BlendFunc &blend, const Mat4 &transform, uint32_t flags) {
		if (isNewFrame())
			for (CommandPool<Command> &pool : _commands) pool.recycle();
		const bool twoColorTint = input.twoColorTint;
		CommandPool<Command> &pool = _commands[twoColorTint];
		Command &command = pool.next([&] {
			if (!_prototypes[twoColorTint]) _prototypes[twoColorTint] = createProgramState(twoColorTint);
			return new Command(_prototypes[twoColorTint], twoColorTint);
		});
		if (!command.prepare(*mesh, draw, input)) {
			pool.undoNext();
			return false;
		}
		command.submit(renderer, globalOrder, *mesh, draw, texture, blend, transform, flags);
		return true;
	}
}

