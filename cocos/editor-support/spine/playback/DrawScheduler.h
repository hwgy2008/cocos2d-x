#ifndef SPINE_PLAYBACK_DRAWSCHEDULER_H_
#define SPINE_PLAYBACK_DRAWSCHEDULER_H_

#include <spine/playback/DrawListBuilder.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace spine {
	namespace playback {
		class AnimationSampler;
		class CachedAnimation;
		class PosePlayer;
		class ThreadPool;
		class WorldTransform;

		struct DrawResult {
			/// How many microseconds a computation takes, used to estimate the next one. 0 means not measured yet.
			float microseconds = 0;
			/// Whether there is a visible region or mesh. If false, the rest is not valid.
			bool hasGeometry = false;
			/// Whether list was built. False if only the bounds were requested.
			bool built = false;
			/// The range before clipping
			Bounds bounds;
			DrawList list;
			/// The slot that has no texture and so was not drawn
			const Slot *slotWithoutRegion = nullptr;
		};

		struct DrawRequest {
			DrawInput input;
			BatchLimits limits;

			/// Computes the world transform first and the vertices then.
			bool updateWorld = false;
			/// The pose updates it has recorded are applied before the world transform is computed. Required if updateWorld is true.
			PosePlayer *pose = nullptr;
			/// Used to compute the world transform. Required if updateWorld is true.
			WorldTransform *world = nullptr;
			/// Whether vertices are needed. If false, only the world transform is computed.
			bool draw = true;
			/// Only the bounds are needed. Used when the skeleton is probably outside of the screen, saves writing vertices.
			bool boundsOnly = false;

			/// Allows to share the result with skeletons in the same pose.
			/// Only has an effect if updateWorld is true. The game may have changed the world transform, it only depends on the pose alone if it is
			/// computed from the beginning.
			bool shareable = false;
			/// A rough identifier of the pose, for example made from the animation and its time. Only requests with the same one are compared
			/// completely. A bad one only makes it slower.
			uint64_t poseHint = 0;

			/// If this is not null, the content is taken from the cache at cachedTime. The world transform is not computed and everything above about
			/// the pose is not used.
			const CachedAnimation *cached = nullptr;
			float cachedTime = 0;

			DrawResult *result = nullptr;
			/// Set by run: whether the world transform of the skeleton is up to date.
			bool worldReady = false;
		};

		/// Computes world transforms and draw contents of skeletons in a batch on several threads. Those in the same pose are computed once.
		///
		/// Only used on the main thread, which does nothing else before run returns. So skeletons and skeleton data need no locks.
		/// The memory of the results is valid until the next frame.
		class DrawScheduler {
		public:
			struct Statistics {
				/// How many batches were split between threads
				long long parallelBatches = 0;
				/// How many requests were computed, and how many used the result of another
				long long computed = 0, shared = 0;
				/// How many requests came from the cache
				long long cached = 0;
			};

			/// Another thread is only used if there are at least this many microseconds of work for it. Waking a thread takes from a few up to some
			/// dozens of microseconds.
			/// If the system preempts it, the main thread has to wait for it. With too little work, the saved time is not worth that risk.
			/// Tests set it to 0, so that even little work is split.
			static float minMicrosecondsPerThread;

			/// threadCount includes the main thread, 1 means no other threads. They are created when they are needed for the first time.
			explicit DrawScheduler(int threadCount);
			~DrawScheduler();

			int getThreadCount() const { return _threadCount; }
			const Statistics &getStatistics() const { return _statistics; }

			/// Releases all results and internal buffers, the threads stay. Only call this when results that were given out are not used any more.
			void releaseMemory();

			/// Recycles the results of the last frame when frameId changes. Two requests must not have the same skeleton.
			/// samplers are animations that are sampled along with it, one small step each.
			void run(std::vector<DrawRequest> &requests, const std::vector<AnimationSampler *> &samplers, unsigned int frameId);

		private:
			struct Worker;

			/// Splits the requests: _owners are computed directly. _followers may have the same pose as one of the _owners, so they wait for it.
			void groupByPose(std::vector<DrawRequest> &requests);
			/// microseconds is the estimated total time. If it is too short, it is not worth to use other threads.
			void forEach(int count, float microseconds, const std::function<void(int worker, int index)> &job);
			void process(Worker &worker, std::vector<DrawRequest> &requests, int index, unsigned int frameId);
			ThreadPool &getPool();

			int _threadCount;
			std::unique_ptr<ThreadPool> _pool;
			std::vector<std::unique_ptr<Worker>> _workers;
			Statistics _statistics;

			/// These are only meaningful during run and kept to avoid allocating again.
			/// Which request the pose of every request is compared with, -1 means none. After it was processed, 0 or more means that it uses the
			/// result of that one.
			std::vector<int> _sharedWith;
			/// Whether others are compared with it
			std::vector<char> _isCompared;
			std::vector<int> _owners, _followers;
			/// Requests that may be shared: rough identifier, index
			std::vector<std::pair<uint64_t, int>> _candidates;
		};
	}
}

#endif
