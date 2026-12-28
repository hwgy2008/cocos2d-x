#ifndef SPINE_SKINNEDBATCH_H_
#define SPINE_SKINNEDBATCH_H_

#include "cocos2d.h"

#include <spine/CommandPool.h>
#include <spine/playback/SharedPerData.h>
#include <spine/playback/SkinningLayout.h>
#include <spine/EngineEvents.h>
#include <spine/v4/GpuMemory.h>

#include <list>
#include <memory>
#include <vector>

namespace spine {
	class SkeletonData;

	/// The vertices and indices of a group of slots, which stay in GPU memory unchanged.
	class SkinnedMesh {
	public:
		explicit SkinnedMesh(const std::shared_ptr<playback::SkinningLayout> &layout) : _layout(layout), _vertices(cocos2d::backend::BufferType::VERTEX, layout->vertices), _indices(cocos2d::backend::BufferType::INDEX, layout->indices), _generation(EngineEvents::getContextGeneration()) {}

		const playback::SkinningLayout &getLayout() const { return *_layout; }
		cocos2d::backend::Buffer *getVertexBuffer() const { return _vertices.get(); }
		cocos2d::backend::Buffer *getIndexBuffer() const { return _indices.get(); }
		/// After the graphics context was lost, those from before cannot be used any more.
		bool isLost() const { return _generation != EngineEvents::getContextGeneration(); }

	private:
		std::shared_ptr<playback::SkinningLayout> _layout;
		StaticBuffer _vertices, _indices;
		int _generation;
	};

	/// The GPU data that nodes with the same skeleton data share, one for every combination of slots. Only used on the main thread.
	class SkinnedMeshes {
	public:
		/// Destroyed when the last user releases it.
		static std::shared_ptr<SkinnedMeshes> acquire(const SkeletonData *data);

		/// Finds or creates the GPU data for the current slots of the skeleton and puts it into mesh. If mesh is the right one already, it is not
		/// changed.
		/// Returns TooManyVertices if the combination of slots changes too often.
		playback::SkinningLayout::Blocker find(const playback::DrawInput &input, unsigned int frame, std::shared_ptr<SkinnedMesh> &mesh);

	private:
		friend class playback::SharedPerData<SkinnedMeshes>;
		SkinnedMeshes() {}

		struct Entry {
			std::shared_ptr<SkinnedMesh> mesh;
			unsigned int lastUsedFrame;
		};
		/// The ones that were used last come first
		std::list<Entry> _entries;
		std::vector<playback::SkinnedPart> _parts;
	};

	/// Submits the commands for skinning on the GPU, which are used again in every frame.
	class SkinnedBatch : public FrameResource {
	public:
		static SkinnedBatch *getInstance();

		/// If all slots are transparent, submits nothing and returns false.
		bool addCommand(cocos2d::Renderer *renderer, float globalOrder, const std::shared_ptr<SkinnedMesh> &mesh, const playback::SkinningLayout::Draw &draw, const playback::DrawInput &input, cocos2d::Texture2D *texture, const cocos2d::BlendFunc &blend, const cocos2d::Mat4 &transform, uint32_t flags);

	private:
		class Command;

		SkinnedBatch();
		~SkinnedBatch();
		void releaseIdle() override;
		void onEngineReset() override;

		/// One color and two colors
		CommandPool<Command> _commands[2];
		cocos2d::backend::ProgramState *_prototypes[2] = {nullptr, nullptr};
	};
}

#endif
