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
			float estimateMicroseconds(const DrawRequest &request) {
				if (request.result && request.result->microseconds > 0) return request.result->microseconds;
				// The cost per bone or slot in microseconds. It varies a lot between skeletons, so it is only used the first time.
				return 0.13f * (request.input.skeleton->getBones().size() + request.input.skeleton->getSlots().size());
			}

			// About how long an animation is sampled in a frame, see AnimationSampler::getCountPerFrame. Only used to decide on the number of threads.
			const float SAMPLER_MICROSECONDS = 500;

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
			/// The state of the inactive bones before and after computing the world transform
			std::vector<float> inactiveBefore, inactiveAfter;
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
			_sharedWith.assign(count, -1);
			_isCompared.assign(count, 0);
			if (count == 1 && samplers.empty()) {
				// With one thread, every skeleton is computed separately. That saves the steps below, which prepare several skeletons.
				(requests[0].cached ? _statistics.cached : _statistics.computed)++;
				process(*_workers[0], requests, 0, frameId);
				return;
			}
			groupByPose(requests);

			float ownersCost = 0, followersCost = 0;
			for (int i : _owners) ownersCost += estimateMicroseconds(requests[i]);
			ownersCost += samplers.size() * SAMPLER_MICROSECONDS;
			for (int i : _followers) followersCost += estimateMicroseconds(requests[i]);

			const int samplerCount = static_cast<int>(samplers.size());
			// The large ones first, so that no thread is left alone with a large one at the end. The order has no effect on the result.
			if (_threadCount > 1) std::sort(_owners.begin(), _owners.end(), [&](int a, int b) { return estimateMicroseconds(requests[a]) > estimateMicroseconds(requests[b]); });
			forEach(samplerCount + static_cast<int>(_owners.size()), ownersCost, [&](int worker, int i) {
				// Sampling takes longer than a skeleton, so it comes first. Otherwise all other threads would wait for it at the end.
				if (i < samplerCount) samplers[i]->run(_workers[worker]->builder, samplers[i]->getCountPerFrame());
				else process(*_workers[worker], requests, _owners[i - samplerCount], frameId);
			});
			// Applying the animation, comparing and then copying or computing is all done in one go. In several passes, every pass would have to
			// read the skeletons into the processor cache again, which is slower than computing all of them.
			forEach(static_cast<int>(_followers.size()), followersCost, [&](int worker, int i) { process(*_workers[worker], requests, _followers[i], frameId); });

			for (int i = 0; i < count; i++) (requests[i].cached ? _statistics.cached : _sharedWith[i] < 0 ? _statistics.computed : _statistics.shared)++;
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
				Skeleton &skeleton = *request.input.skeleton;
				request.pose->apply(skeleton);
				if (_sharedWith[index] >= 0) {
					const DrawRequest &owner = requests[_sharedWith[index]];
					if (_isCompared[_sharedWith[index]] && getInputBits(owner) == getInputBits(request) && hasSamePose(*owner.input.skeleton, skeleton)) {
						copyWorldTransform(*owner.input.skeleton, skeleton);
						request.worldReady = true;
						// Each keeps its own time, copying is faster than computing.
						const float microseconds = request.result->microseconds;
						*request.result = *owner.result;
						request.result->microseconds = microseconds;
						finishTiming();
						return;
					}
					_sharedWith[index] = -1;
				}
				if (_isCompared[index]) getInactiveBones(skeleton, worker.inactiveBefore);
				request.world->update(skeleton);
				request.worldReady = true;
				if (_isCompared[index] && worker.inactiveBefore.size()) {
					getInactiveBones(skeleton, worker.inactiveAfter);
					_isCompared[index] = !std::memcmp(worker.inactiveBefore.data(), worker.inactiveAfter.data(), worker.inactiveBefore.size() * sizeof(float));
				}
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

		void DrawScheduler::groupByPose(std::vector<DrawRequest> &requests) {
			_owners.clear();
			_followers.clear();
			_candidates.clear();
			for (size_t i = 0; i < requests.size(); i++) {
				DrawRequest &request = requests[i];
				if (!request.shareable || !request.updateWorld || !request.draw) {
					_owners.push_back(static_cast<int>(i));
					continue;
				}
				// If the color or other inputs differ, nothing can be shared. Separating them early saves comparing the poses.
				for (uint32_t word : getInputBits(request)) request.poseHint = (request.poseHint ^ word) * 0x9E3779B97F4A7C15ull;
				_candidates.push_back(std::make_pair(request.poseHint, static_cast<int>(i)));
			}
			std::sort(_candidates.begin(), _candidates.end());

			// The first of a group with the same rough identifier is computed first, and the others are only compared with it. The identifier already
			// separates skeleton data, skin, animation and time, so only changes by the game are left. To compare those with all others of the group
			// would take longer than it saves.
			for (size_t i = 0, first = 0; i < _candidates.size(); i++) {
				if (_candidates[i].first != _candidates[first].first) first = i;
				const int index = _candidates[i].second, owner = _candidates[first].second;
				(i == first ? _owners : _followers).push_back(index);
				if (i == first) continue;
				_sharedWith[index] = owner;
				_isCompared[owner] = 1;
			}
		}
	}
}
