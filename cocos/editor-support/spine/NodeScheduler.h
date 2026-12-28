#ifndef SPINE_NODESCHEDULER_H_
#define SPINE_NODESCHEDULER_H_

#include <spine/SpineInternals.h>
#include <spine/SpotCheck.h>
#include <spine/playback/DrawScheduler.h>

#include <memory>
#include <vector>

namespace spine {
	class SkeletonRenderer;

	/// What a node needs from a batch
	enum class Demand {
		Nothing,
		/// Only the world transform
		World,
		/// The draw content
		Content
	};

	/// The scheduling that all nodes share: registers the running nodes, computes their world transforms and draw contents in batches, and recycles
	/// what is used within a frame.
	/// Only used on the main thread.
	class NodeScheduler {
	public:
		static NodeScheduler &getInstance();

		void setThreadCount(int count);
		int getThreadCount() const { return _threadCount; }
		/// Totals since the number of threads was changed
		playback::DrawScheduler::Statistics getStatistics() const;
		SpotCheck &getSpotCheck() { return _spotCheck; }

		/// A node enters or leaves the running scene. One or two frames after the last one has left, all memory and GPU memory that is not used any
		/// more is released.
		void add(SkeletonRenderer &node);
		void remove(SkeletonRenderer &node);
		const std::vector<SkeletonRenderer *> &getNodes() const { return _nodes; }
		/// The content that was computed for a node is not valid any more. It is computed along with the next node that needs something in this frame.
		void markStale(SkeletonRenderer &node);

		/// Called before every node is drawn, returns the frame number. The first call in a new frame releases what was left by releaseLater.
		unsigned int beginDraw();
		/// Draw commands submitted in this frame may still point to it, so it is released in the next one.
		void releaseLater(std::shared_ptr<const void> resource);
		/// Whether the pose of another node may be confirmed in this frame, see CachedMethod.
		bool takeVerification();

		/// Computes node, and with it all other nodes that will be drawn in this frame and have not been computed yet.
		void compute(SkeletonRenderer &node, Demand demand, unsigned int frame);
		/// Only computes node.
		void computeAlone(SkeletonRenderer &node, Demand demand, unsigned int frame);

		/// A node still puts off computing after its skeleton pointer was handed out. Nodes that borrow a skeleton have to tell it before they use the
		/// skeleton.
		void setLendsPendingSkeleton() { _lendsPendingSkeleton = true; }
		bool lendsPendingSkeleton() const { return _lendsPendingSkeleton; }

		/// A node went on using its previous content.
		void countKeptDraw() { _keptDraws++; }
		long long getKeptDraws() const { return _keptDraws; }

		/// The total number of pose updates that were put off
		struct PoseCounts {
			long long deferred = 0;
			/// Those that skipped the timelines that never change
			long long shortened = 0;
			/// Those that were never needed and so never applied
			long long dropped = 0;
		};
		void countDeferredPose(bool isShortened) {
			_poseCounts.deferred++;
			_poseCounts.shortened += isShortened;
		}
		void countDroppedPose() { _poseCounts.dropped++; }
		const PoseCounts &getPoseCounts() const { return _poseCounts; }

		/// Releases memory, textures and GPU memory that is not in use. Does nothing if something was drawn in this frame already.
		void releaseIdle();
		/// Releases everything when the engine is shut down or restarted.
		void releaseAll();

	private:
		NodeScheduler();

		void append(SkeletonRenderer &node, Demand demand, bool isCurrent, unsigned int frame);
		void run(unsigned int frame);

		int _threadCount;
		std::unique_ptr<playback::DrawScheduler> _scheduler;
		std::vector<SkeletonRenderer *> _nodes, _stale;
		bool _hasGathered = false, _hasRun = false, _hasDrawn = false, _lendsPendingSkeleton = false;
		unsigned int _gatheredFrame = 0, _lastRunFrame = 0, _drawnFrame = 0;
		int _verifications = 0;
		long long _keptDraws = 0;
		PoseCounts _poseCounts;

		/// Only meaningful during a computation, kept to avoid allocating again. The two correspond to each other.
		std::vector<playback::DrawRequest> _requests;
		std::vector<SkeletonRenderer *> _requestNodes;
		std::vector<playback::AnimationSampler *> _samplers;

		std::vector<std::shared_ptr<const void>> _retired;
		SpotCheck _spotCheck;
	};
}

#endif
