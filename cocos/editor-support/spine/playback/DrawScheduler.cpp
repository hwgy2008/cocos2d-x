#include <spine/playback/DrawScheduler.h>

#include <spine/playback/AnimationSampler.h>
#include <spine/playback/CachedAnimation.h>
#include <spine/playback/FrameArena.h>
#include <spine/playback/PosePlayer.h>
#include <spine/playback/WorldTransform.h>
#include <spine/playback/SkeletonPose.h>
#include <spine/playback/ThreadPool.h>

#include <spine/Skeleton.h>
#include <spine/SkeletonClipping.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			// If the rough identifier is the same but the poses all differ, a request is compared with this many at most. Otherwise the number of
			// comparisons would grow with the square.
			const int MAX_POSES_PER_HINT = 8;

			float estimateMicroseconds(const DrawRequest &request) {
				if (request.result && request.result->microseconds > 0) return request.result->microseconds;
				// The cost per bone or slot in microseconds. It varies a lot between skeletons, so it is only used the first time.
				return 0.13f * (request.input.skeleton->getBones().size() + request.input.skeleton->getSlots().size());
			}

			// About how long an animation is sampled in a frame, see AnimationSampler::getCountPerFrame. Only used to decide on the number of threads.
			const float SAMPLER_MICROSECONDS = 500;

			// The time of applying pose updates, comparing poses and copying world transforms, relative to the whole computation
			const float POSE_RATIO = 0.4f, COMPARE_RATIO = 0.05f, COPY_WORLD_RATIO = 0.05f;

			/// Everything apart from the pose that decides about the result
			typedef std::array<uint32_t, 7> InputBits;

			InputBits getInputBits(const DrawRequest &request) {
				InputBits words;
				const DrawInput &input = request.input;
				const float tint[] = {input.tint.r, input.tint.g, input.tint.b, input.tint.a};
				std::memcpy(words.data(), tint, sizeof(tint));
				words[4] = static_cast<uint32_t>(input.startSlotIndex);
				words[5] = static_cast<uint32_t>(input.endSlotIndex);
				words[6] = input.premultipliedAlpha | input.twoColorTint << 1 | request.boundsOnly << 2;
				return words;
			}
		}

		float DrawScheduler::minMicrosecondsPerThread = 200;

		struct DrawScheduler::Worker {
			DrawListBuilder builder;
			FrameArena arena;
			SkeletonClipping clipper;
		};

		DrawScheduler::DrawScheduler(int threadCount) : _threadCount(std::max(threadCount, 1)) {
			_workers.emplace_back(new Worker());
		}

		DrawScheduler::~DrawScheduler() {
		}

		void DrawScheduler::releaseMemory() {
			for (std::unique_ptr<Worker> &worker : _workers) worker.reset(new Worker());
		}

		ThreadPool &DrawScheduler::getPool() {
			if (!_pool) {
				_pool.reset(new ThreadPool(_threadCount));
				_threadCount = _pool->getThreadCount();
				while (static_cast<int>(_workers.size()) < _threadCount) _workers.emplace_back(new Worker());
			}
			return *_pool;
		}

		void DrawScheduler::run(std::vector<DrawRequest> &requests, const std::vector<AnimationSampler *> &samplers, unsigned int frameId) {
			const int count = static_cast<int>(requests.size());
			if (count == 1 && samplers.empty()) {
				// With one thread, every skeleton is computed separately. That saves the steps below, which prepare several skeletons.
				(requests[0].cached ? _statistics.cached : _statistics.computed)++;
				process(*_workers[0], requests, 0, frameId);
				return;
			}
			_sharedWith.assign(count, -1);
			if (count > 1) shareEqualPoses(requests);

			_owners.clear();
			_followers.clear();
			for (int i = 0; i < count; i++) (_sharedWith[i] < 0 ? _owners : _followers).push_back(i);
			for (int i : _owners) (requests[i].cached ? _statistics.cached : _statistics.computed)++;
			_statistics.shared += _followers.size();

			float ownersCost = 0, followersCost = 0;
			for (int i : _owners) ownersCost += estimateMicroseconds(requests[i]);
			ownersCost += samplers.size() * SAMPLER_MICROSECONDS;
			for (int i : _followers) followersCost += estimateMicroseconds(requests[i]) * COPY_WORLD_RATIO;

			const int samplerCount = static_cast<int>(samplers.size());
			// The large ones first, so that no thread is left alone with a large one at the end. The order has no effect on the result.
			if (_threadCount > 1) std::sort(_owners.begin(), _owners.end(), [&](int a, int b) { return estimateMicroseconds(requests[a]) > estimateMicroseconds(requests[b]); });
			forEach(samplerCount + static_cast<int>(_owners.size()), ownersCost, [&](int worker, int i) {
				// Sampling takes longer than a skeleton, so it comes first. Otherwise all other threads would wait for it at the end.
				if (i < samplerCount) samplers[i]->run(_workers[worker]->builder, samplers[i]->getCountPerFrame());
				else process(*_workers[worker], requests, _owners[i - samplerCount], frameId);
			});
			forEach(static_cast<int>(_followers.size()), followersCost, [&](int, int i) {
				DrawRequest &follower = requests[_followers[i]];
				const DrawRequest &owner = requests[_sharedWith[_followers[i]]];
				copyWorldTransform(*owner.input.skeleton, *follower.input.skeleton);
				follower.worldReady = true;
				*follower.result = *owner.result;
			});
		}

		void DrawScheduler::forEach(int count, float microseconds, const std::function<void(int worker, int index)> &job) {
			int threads = 1;
			while (threads < _threadCount && microseconds >= minMicrosecondsPerThread * (threads + 1)) threads++;
			if (count > 1 && threads > 1) {
				getPool().run(count, threads, job);
				_statistics.parallelBatches++;
			} else {
				for (int i = 0; i < count; i++) job(0, i);
			}
		}

		void DrawScheduler::process(Worker &worker, std::vector<DrawRequest> &requests, int index, unsigned int frameId) {
			DrawRequest &request = requests[index];
			// The time is only used to decide on the number of threads. So it is not measured with a single thread, and only every few frames with
			// several: computing a small skeleton takes just a few times as long as reading the clock twice.
			const unsigned int FRAMES_PER_TIMING = 16;
			const bool isTimed = _threadCount > 1 && request.result && (request.result->microseconds <= 0 || (frameId + index) % FRAMES_PER_TIMING == 0);
			std::chrono::steady_clock::time_point start;
			if (isTimed) start = std::chrono::steady_clock::now();
			auto finishTiming = [&] {
				// The clock may not have advanced, and 0 means not measured.
				if (isTimed) request.result->microseconds = std::max(std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - start).count(), 0.1f);
			};
			worker.arena.beginFrame(frameId);
			if (request.cached) {
				request.cached->draw(request.cachedTime, request.input, request.boundsOnly, worker.arena, *request.result);
				finishTiming();
				return;
			}
			if (request.updateWorld && !request.worldReady) {
				request.pose->apply(*request.input.skeleton);
				request.world->update(*request.input.skeleton);
				request.worldReady = true;
			}
			if (!request.draw) return;
			DrawResult &result = *request.result;
			result.built = false;
			if (request.boundsOnly) result.hasGeometry = worker.builder.computeBounds(request.input, result.bounds);
			else result.hasGeometry = worker.builder.computePositions(request.input, worker.arena, result.bounds, &request.limits);
			result.slotWithoutRegion = worker.builder.getSlotWithoutRegion();
			if (result.hasGeometry && !request.boundsOnly) {
				result.list = worker.builder.build(worker.clipper, request.limits);
				result.built = true;
			}
			finishTiming();
		}

		void DrawScheduler::shareEqualPoses(std::vector<DrawRequest> &requests) {
			_candidates.clear();
			for (size_t i = 0; i < requests.size(); i++) {
				DrawRequest &request = requests[i];
				if (!request.shareable || !request.updateWorld || !request.draw) continue;
				// If the color or other inputs differ, nothing can be shared. Separating them early saves comparing the poses.
				for (uint32_t word : getInputBits(request)) request.poseHint = (request.poseHint ^ word) * 0x9E3779B97F4A7C15ull;
				_candidates.push_back(std::make_pair(request.poseHint, static_cast<int>(i)));
			}
			std::sort(_candidates.begin(), _candidates.end());

			// If another request has the same identifier, the pose updates have to be applied before comparing. For the others that is done along with
			// the world transform.
			_posing.clear();
			float posingCost = 0;
			for (size_t i = 0; i < _candidates.size(); i++) {
				const uint64_t hint = _candidates[i].first;
				if ((i == 0 || _candidates[i - 1].first != hint) && (i + 1 == _candidates.size() || _candidates[i + 1].first != hint)) continue;
				_posing.push_back(_candidates[i].second);
				posingCost += estimateMicroseconds(requests[_candidates[i].second]) * POSE_RATIO;
			}
			forEach(static_cast<int>(_posing.size()), posingCost, [&](int, int i) {
				const DrawRequest &request = requests[_posing[i]];
				request.pose->apply(*request.input.skeleton);
			});

			// In every round, the first of a group with the same rough identifier represents it and the others are compared with it. Those that do not
			// match are left for the next round.
			for (int round = 0; round < MAX_POSES_PER_HINT; round++) {
				_comparisons.clear();
				float cost = 0;
				const std::pair<uint64_t, int> *owner = nullptr;
				for (const std::pair<uint64_t, int> &current : _candidates) {
					if (!owner || owner->first != current.first) {
						owner = &current;
						continue;
					}
					_comparisons.push_back(std::make_pair(owner->second, current.second));
					cost += estimateMicroseconds(requests[current.second]) * COMPARE_RATIO;
				}
				if (_comparisons.empty()) return;
				forEach(static_cast<int>(_comparisons.size()), cost, [&](int, int i) {
					const DrawRequest &a = requests[_comparisons[i].first], &b = requests[_comparisons[i].second];
					if (getInputBits(a) == getInputBits(b) && hasSamePose(*a.input.skeleton, *b.input.skeleton)) _sharedWith[_comparisons[i].second] = _comparisons[i].first;
				});
				_candidates.clear();
				for (const std::pair<int, int> &comparison : _comparisons)
					if (_sharedWith[comparison.second] < 0) _candidates.push_back(std::make_pair(requests[comparison.second].poseHint, comparison.second));
			}
		}
	}
}
