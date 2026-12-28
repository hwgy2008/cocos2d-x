#include <spine/DrawMethod.h>

#include <spine/SkeletonRenderer.h>
#include <spine/playback/AnimationCache.h>
#include <spine/playback/CachedAnimation.h>
#include <spine/playback/SkeletonPose.h>
#include <spine/v4/GpuDrawMethods.h>

#include <algorithm>
#include <limits>

USING_NS_CC;

namespace spine {

	namespace {
		const int MAX_VERIFY_DELAY = 64;

	}

	std::unique_ptr<DrawMethod> DrawMethod::create(PlayMode mode, SkeletonRenderer &node) {
		switch (mode) {
			case PlayMode::Cached: return std::unique_ptr<DrawMethod>(new CachedMethod(node));
			case PlayMode::GpuSkinned: return std::unique_ptr<DrawMethod>(new SkinnedMethod(node));
			case PlayMode::GpuInstanced: return std::unique_ptr<DrawMethod>(new InstancedMethod(node));
			case PlayMode::Exact:
			case PlayMode::Original: break;
		}
		return nullptr;
	}

	Skeleton &DrawMethod::getSkeleton() const { return *_node._skeleton; }
	playback::DrawInput DrawMethod::getDrawInput() const { return _node.getDrawInput(); }
	ParallelBlocker DrawMethod::getAccessBlocker() const { return _node.getAccessBlocker(); }
	bool DrawMethod::ownsSkeletonData() const { return _node._ownsSkeletonData; }
	bool DrawMethod::drawsAllSlots() const { return _node._startSlotIndex <= 0 && _node._endSlotIndex == std::numeric_limits<int>::max(); }
	PlayReason DrawMethod::getSingleAnimation(Animation *&animation, float &time) const { return _node.getSingleAnimation(animation, time); }
	float DrawMethod::getMaxErrorPixels() const { return _node._maxErrorPixels; }
	float DrawMethod::getPixelsPerUnit() const { return _node._pixelsPerUnit; }
	void DrawMethod::setBlendFunc(const BlendFunc &blend) { _node._blendFunc = blend; }
	bool DrawMethod::isPlainNode() const { return _node._isSubclass == 0; }

	bool DrawMethod::drawDebug(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags) {
		_node.drawDebugIfEnabled(renderer, transform, transformFlags);
		return _node.hasDebugDraw();
	}

	bool DrawMethod::hasOwnShader() const {
		return _node.getShaderState() != nullptr;
	}

	void DrawMethod::computePose(unsigned int frame) {
		if (!_node._worldPending) return;
		// What could not be drawn last time most likely cannot be drawn now either, so the draw content is computed along with the rest.
		if (_node.getParallelBlocker() == ParallelBlocker::None) NodeScheduler::getInstance().compute(_node, getDemand(), frame);
		else _node.finishPose();
	}

	void DrawMethod::applyPose() { _node._pose.apply(*_node._skeleton); }

	void CachedMethod::prepare(playback::DrawRequest &request, unsigned int frame) {
		setReason(choose(frame, request.cached, request.cachedTime));
	}

	bool CachedMethod::isAccurate() const {
		return !_cached || _cached->maxError * getPixelsPerUnit() <= getMaxErrorPixels();
	}

	void CachedMethod::onPoseEdited() {
		_verifiedAnimation = nullptr;
		_verifyDelay = 0;
	}

	void CachedMethod::release() {
		setCached(nullptr);
		_knownAnimation = _verifiedAnimation = nullptr;
		if (_data) playback::AnimationCache::getInstance().releaseData(_data);
		_data = nullptr;
	}

	void CachedMethod::setCached(const std::shared_ptr<const playback::CachedAnimation> &cached) {
		if (_cached == cached) return;
		// Commands submitted in this frame may still point to the old one.
		NodeScheduler::getInstance().releaseLater(_cached);
		_cached = cached;
	}

	bool CachedMethod::belongsToData(Skin *skin, Animation *animation) {
		if (_knownAnimation == animation && _knownSkin == skin) return true;
		SkeletonData &data = *getSkeleton().getData();
		if (!api::contains(data.getAnimations(), animation) || (skin && !api::contains(data.getSkins(), skin))) return false;
		_knownAnimation = animation;
		_knownSkin = skin;
		return true;
	}

	PlayReason CachedMethod::choose(unsigned int frame, const playback::CachedAnimation *&cached, float &time) {
		Skeleton &skeleton = getSkeleton();
		if (getAccessBlocker() != ParallelBlocker::None) return PlayReason::PoseAccessible;
		if (ownsSkeletonData()) return PlayReason::DataNotShared;
		if (!drawsAllSlots()) return PlayReason::SlotsRange;
		Animation *animation = nullptr;
		const PlayReason reason = getSingleAnimation(animation, time);
		if (reason != PlayReason::None) {
			// After a mix has ended or another track was stopped, it has to be confirmed again that nothing of it is left.
			_verifiedAnimation = nullptr;
			return reason;
		}
		if (!belongsToData(skeleton.getSkin(), animation)) return PlayReason::PoseModified;
		if (getPixelsPerUnit() <= 0) return PlayReason::Preparing;

		playback::AnimationCache &cache = playback::AnimationCache::getInstance();
		if (!_data) {
			_data = skeleton.getData();
			cache.retainData(_data);
		}
		const float allowedError = getMaxErrorPixels() / getPixelsPerUnit();
		const playback::AnimationCache::Entry &entry = cache.request(_data, skeleton.getSkin(), animation, allowedError, frame, _requestedFrame != frame);
		_requestedFrame = frame;
		setCached(entry.animation);
		if (!_cached) {
			switch (entry.state) {
				case playback::AnimationCache::State::HasClipping:
					return PlayReason::HasClipping;
				case playback::AnimationCache::State::Undefined:
					return PlayReason::PoseUndefined;
				case playback::AnimationCache::State::DependsOnHistory:
					return PlayReason::PoseModified;
				case playback::AnimationCache::State::OverBudget:
				case playback::AnimationCache::State::TooLarge:
					return PlayReason::OverBudget;
				default:
					return entry.sampler ? PlayReason::Preparing : PlayReason::RarelyPlayed;
			}
		}
		if (_cached->maxError > allowedError) return entry.sampler ? PlayReason::Preparing : PlayReason::ErrorTooLarge;

		if (_verifiedAnimation != animation || _verifiedSkin != skeleton.getSkin()) {
			if (_verifyDelay && static_cast<int>(frame - _verifyFrame) < _verifyDelay) return PlayReason::PoseModified;
			if (!NodeScheduler::getInstance().takeVerification()) return PlayReason::Preparing;
			applyPose();
			if (!cache.isPosedBy(skeleton, _data, animation, time)) {
				_verifyFrame = frame;
				_verifyDelay = std::min(std::max(_verifyDelay * 2, 1), MAX_VERIFY_DELAY);
				return PlayReason::PoseModified;
			}
			_verifyDelay = 0;
			_verifiedAnimation = animation;
			_verifiedSkin = skeleton.getSkin();
		}
		cached = _cached.get();
		return PlayReason::None;
	}
}
