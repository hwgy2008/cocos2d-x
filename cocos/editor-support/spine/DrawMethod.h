#ifndef SPINE_DRAWMETHOD_H_
#define SPINE_DRAWMETHOD_H_

#include "cocos2d.h"
#include <spine/SpineInternals.h>
#include <spine/NodeScheduler.h>
#include <spine/PlayMode.h>

#include <memory>

namespace spine {
	class Animation;
	class Skeleton;
	class SkeletonData;
	class SkeletonRenderer;
	class Skin;

	namespace playback {
		class CachedAnimation;
	}

	/// A way to draw other than the exact one. Every node has an instance of its own for the state of the method. It is replaced when the mode
	/// changes.
	///
	/// Every method can meet something it cannot draw. The node then draws what the exact mode computes, and getReason tells why.
	class DrawMethod {
	public:
		/// Returns null for Exact and Original, which the node handles itself.
		static std::unique_ptr<DrawMethod> create(PlayMode mode, SkeletonRenderer &node);

		virtual ~DrawMethod() {}
		DrawMethod(const DrawMethod &) = delete;
		DrawMethod &operator=(const DrawMethod &) = delete;

		/// What the node needs when a batch is computed
		virtual Demand getDemand() const { return Demand::Content; }
		/// The world transform may turn out not to be needed for drawing. Such nodes put it off even without other threads.
		virtual bool mayAvoidWorldTransform() const { return false; }

		/// Called when the draw content is to be computed. It can be taken from the cache instead.
		virtual void prepare(playback::DrawRequest &request, unsigned int frame) {}
		/// Whether the content is still fine enough after the node was enlarged since it was computed.
		virtual bool isAccurate() const { return true; }

		/// The parent starts to visit this node, or the game calls visit directly. parentTransform is the argument of visit.
		virtual void beginVisit(const cocos2d::Mat4 &parentTransform) {}
		/// Submits commands of its own instead of using the computed content. Returns false if nothing was submitted, the node then draws the computed
		/// content.
		virtual bool draw(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, unsigned int frame) { return false; }

		/// The pose was changed by something other than advancing the animation.
		virtual void onPoseEdited() {}
		/// The node leaves the scene. Everything that refers to the skeleton data is released, because the data may be released before the node.
		virtual void release() {}

		PlayReason getReason() const { return _reason; }

	protected:
		explicit DrawMethod(SkeletonRenderer &node) : _node(node) {}

		/// Subclasses reach state of the node that is not public through these functions.
		SkeletonRenderer &getNode() const { return _node; }
		Skeleton &getSkeleton() const;
		playback::DrawInput getDrawInput() const;
		ParallelBlocker getAccessBlocker() const;
		bool ownsSkeletonData() const;
		bool drawsAllSlots() const;
		PlayReason getSingleAnimation(Animation *&animation, float &time) const;
		float getMaxErrorPixels() const;
		/// How many pixels one unit of the skeleton covered at most when it was drawn last, 0 if it has not been drawn yet
		float getPixelsPerUnit() const;
		/// Computes the pose and the world transform now if that was put off, together with other nodes if possible.
		void computePose(unsigned int frame);
		/// Only applies the pose updates that were put off. Does not compute the world transform.
		void applyPose();
		void setBlendFunc(const cocos2d::BlendFunc &blend);
		bool hasOwnShader() const;
		bool isPlainNode() const;
		/// Submits the debug shapes if debug drawing is on. Returns whether it did.
		bool drawDebug(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags);

		void setReason(PlayReason reason) { _reason = reason; }

	private:
		SkeletonRenderer &_node;
		PlayReason _reason = PlayReason::NotDrawn;
	};

	/// PlayMode::Cached: the draw content comes from the cache.
	class CachedMethod : public DrawMethod {
	public:
		explicit CachedMethod(SkeletonRenderer &node) : DrawMethod(node) {}
		~CachedMethod() override { release(); }

		bool mayAvoidWorldTransform() const override { return true; }
		void prepare(playback::DrawRequest &request, unsigned int frame) override;
		bool isAccurate() const override;
		void onPoseEdited() override;
		void release() override;

	protected:
		/// Gives the cache and the time in it and returns PlayReason::None if the cache can be used.
		PlayReason choose(unsigned int frame, const playback::CachedAnimation *&cached, float &time);

	private:
		void setCached(const std::shared_ptr<const playback::CachedAnimation> &cached);
		/// The cache tells skins and animations apart by address. So only those that belong to the skeleton data can be used, they live as long as the
		/// data.
		bool belongsToData(Skin *skin, Animation *animation);

		/// The skeleton data that is registered with AnimationCache, null if none is
		SkeletonData *_data = nullptr;
		/// Held, so that this node is not affected if the cache is evicted when memory runs short.
		std::shared_ptr<const playback::CachedAnimation> _cached;
		/// The skin and the animation that are known to belong to the skeleton data
		Skin *_knownSkin = nullptr;
		Animation *_knownAnimation = nullptr;
		/// The real pose was confirmed to be the pose of this animation. That stays true as long as nothing else changes it.
		Skin *_verifiedSkin = nullptr;
		Animation *_verifiedAnimation = nullptr;
		/// After a failed confirmation, the next try waits for some frames, twice as many each time.
		unsigned int _verifyFrame = 0;
		int _verifyDelay = 0;
		/// The last frame in which the cache was requested. Drawing instanced requests it twice, which counts as one time.
		unsigned int _requestedFrame = ~0u;
	};
}

#endif
