#ifndef SPINE_GPUDRAWMETHODS_H_
#define SPINE_GPUDRAWMETHODS_H_

#include <spine/DrawMethod.h>

namespace spine {
	class SkinnedMesh;
	class SkinnedMeshes;

	/// PlayMode::GpuSkinned: the GPU computes the vertices from the bone matrices, the processor only computes world transforms.
	class SkinnedMethod : public DrawMethod {
	public:
		explicit SkinnedMethod(SkeletonRenderer &node) : DrawMethod(node) {}
		~SkinnedMethod() override { release(); }

		Demand getDemand() const override { return getReason() == PlayReason::None ? Demand::World : Demand::Content; }
		bool draw(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, unsigned int frame) override;
		void release() override;

	private:
		PlayReason findMesh(unsigned int frame);

		std::shared_ptr<SkinnedMeshes> _meshes;
		std::shared_ptr<SkinnedMesh> _mesh;
	};

	/// PlayMode::GpuInstanced: drawn at once with adjacent nodes of the same kind. If that is not possible, it is drawn like CachedMethod.
	class InstancedMethod : public CachedMethod {
	public:
		explicit InstancedMethod(SkeletonRenderer &node) : CachedMethod(node) {}

		Demand getDemand() const override { return getReason() == PlayReason::None ? Demand::Nothing : Demand::Content; }
		void prepare(playback::DrawRequest &request, unsigned int frame) override;
		void beginVisit(const cocos2d::Mat4 &parentTransform) override;
		bool draw(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, unsigned int frame) override;

	private:
		PlayReason drawInstance(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, unsigned int frame);

		/// Why it could not be instanced the last time
		PlayReason _instancingReason = PlayReason::NotDrawn;
	};
}

#endif
