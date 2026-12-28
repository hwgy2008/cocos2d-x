#include <spine/v4/GpuDrawMethods.h>

#include <spine/DrawSupport.h>
#include <spine/SkeletonRenderer.h>
#include <spine/playback/AnimationCache.h>
#include <spine/v4/GpuMemory.h>
#include <spine/v4/InstancedBatch.h>
#include <spine/v4/SkinnedBatch.h>

USING_NS_CC;

namespace spine {

	void SkinnedMethod::release() {
		_mesh.reset();
		_meshes.reset();
	}

	PlayReason SkinnedMethod::findMesh(unsigned int frame) {
		if (!canCompileShaders()) return PlayReason::DeviceUnsupported;
		if (hasOwnShader()) return PlayReason::CustomShader;
		if (!_meshes) _meshes = SkinnedMeshes::acquire(getSkeleton().getData());
		switch (_meshes->find(getDrawInput(), frame, _mesh)) {
			case playback::SkinningLayout::Blocker::None: break;
			case playback::SkinningLayout::Blocker::HasClipping: return PlayReason::HasClipping;
			case playback::SkinningLayout::Blocker::Deformed: return PlayReason::Deformed;
			case playback::SkinningLayout::Blocker::TooManyBones: return PlayReason::TooManyBones;
			case playback::SkinningLayout::Blocker::TooManyVertices: return PlayReason::TooManyShapes;
		}
		return PlayReason::None;
	}

	bool SkinnedMethod::draw(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags, unsigned int frame) {
		// The pose decides which slots are drawn. Some constraints even change attachments along with the world transform, so both are computed first.
		computePose(frame);
		setReason(findMesh(frame));
		if (getReason() != PlayReason::None) return false;
		const playback::SkinningLayout &layout = _mesh->getLayout();
		if (layout.draws.empty() || isOffScreen(transform, layout.getBounds(getSkeleton()))) return true;
		const playback::DrawInput input = getDrawInput();
		for (const playback::SkinningLayout::Draw &draw : layout.draws) {
			Texture2D *texture = static_cast<Texture2D *>(draw.texture);
			// If the texture of the atlas was not loaded, there is nothing to draw.
			if (!texture) continue;
			const BlendFunc blend = makeBlendFunc(draw.blendMode, *texture);
			if (SkinnedBatch::getInstance()->addCommand(renderer, getNode().getGlobalZOrder(), _mesh, draw, input, texture, blend, transform, transformFlags)) setBlendFunc(blend);
		}
		drawDebug(renderer, transform, transformFlags);
		return true;
	}

	void InstancedMethod::prepare(playback::DrawRequest &request, unsigned int frame) {
		CachedMethod::prepare(request, frame);
		// The cache can be used, but not instancing.
		if (getReason() == PlayReason::None) setReason(_instancingReason);
	}

	void InstancedMethod::beginVisit(const Mat4 &parentTransform) {
		InstancedBatch::getInstance()->beginVisit(getNode(), parentTransform);
	}

	bool InstancedMethod::draw(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags, unsigned int frame) {
		_instancingReason = drawInstance(renderer, transform, transformFlags, frame);
		setReason(_instancingReason);
		// This node uses another command. Later ones must not be added to earlier commands, or they would be covered by it or cover it.
		if (_instancingReason != PlayReason::None) InstancedBatch::getInstance()->close();
		return _instancingReason == PlayReason::None;
	}

	PlayReason InstancedMethod::drawInstance(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags, unsigned int frame) {
		InstancedBatch *batch = InstancedBatch::getInstance();
		if (hasOwnShader()) return PlayReason::CustomShader;
		if (getNode().isTwoColorTint()) return PlayReason::SeveralMaterials;
		if (!canCompileShaders() || !batch->isSupported()) return PlayReason::DeviceUnsupported;
		const playback::CachedAnimation *cached = nullptr;
		float time = 0;
		const PlayReason reason = choose(frame, cached, time);
		if (reason != PlayReason::None) return reason;
		// The same limit is used for GPU memory and for memory.
		if (!batch->fits(*cached, playback::AnimationCache::getInstance().getAnimationLimit())) return PlayReason::OverBudget;
		const playback::CachedAnimation::Moment moment = cached->locate(time);
		const playback::CachedAnimation::PartList &parts = cached->partLists[moment.a->partList];
		if (parts.batches.size() > 1) return PlayReason::SeveralMaterials;
		if (parts.batches.empty() || !parts.batches[0].texture || isOffScreen(transform, moment.getBounds())) return PlayReason::None;
		Texture2D *texture = static_cast<Texture2D *>(parts.batches[0].texture);
		const BlendFunc blend = makeBlendFunc(parts.batches[0].blendMode, *texture);
		// A subclass may submit other commands when it is drawn, and the commands of children come in between. In both cases it cannot be merged with
		// its neighbors.
		const bool canMerge = isPlainNode() && getNode().getChildrenCount() == 0;
		if (!batch->add(renderer, getNode(), canMerge, *cached, moment, getDrawInput(), texture, blend, transform, transformFlags)) return PlayReason::DeviceUnsupported;
		setBlendFunc(blend);
		// The debug shapes are drawn after this skeleton and before the next one, which must not be added to the earlier command.
		if (drawDebug(renderer, transform, transformFlags)) batch->close();
		return PlayReason::None;
	}
}

