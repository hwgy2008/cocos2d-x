#include <spine/NodeScheduler.h>

#include <spine/CommandPool.h>
#include <spine/EngineEvents.h>
#include <spine/SkeletonRenderer.h>
#include <spine/playback/AnimationCache.h>

#include <algorithm>
#include <thread>

USING_NS_CC;

namespace spine {

	namespace {
		// Playback logic and submitting commands stay on the main thread, so more than 4 threads hardly shorten the total time.
		// But it gets more likely that one is preempted while the main thread waits for it, and on phones the slow cores would be used.
		const int MAX_DEFAULT_THREADS = 4;

		// How many animations are sampled further in a frame, and how many nodes are checked for whether they can use the cache. The others are drawn
		// in the exact mode until a later frame.
		const int MAX_SAMPLERS_PER_FRAME = 4, MAX_VERIFICATIONS_PER_FRAME = 16;

		/// The most threads that can be used: as many as the processor has cores. The computation keeps the cores busy, so more threads only cost
		/// stacks and temporary memory.
		/// A large number set by mistake would even create thousands of threads and use up the address space.
		int getMaxThreadCount() {
			// 0 if the number of cores is not known.
			static const int cores = static_cast<int>(std::thread::hardware_concurrency());
			return cores > 0 ? cores : MAX_DEFAULT_THREADS;
		}
	}

	NodeScheduler::NodeScheduler() : _threadCount(std::min(getMaxThreadCount(), MAX_DEFAULT_THREADS)) {
	}

	NodeScheduler &NodeScheduler::getInstance() {
		// Never destroyed: static nodes may be destructed when the program exits. If the engine is a dynamic library, waiting for threads while it is
		// unloaded would be a deadlock.
		static NodeScheduler *instance = new NodeScheduler();
		return *instance;
	}

	void NodeScheduler::setThreadCount(int count) {
		if (count < 1) CCLOGERROR("[spine] Error(BadThreadCount): the number of threads is %d, which is less than 1, so 1 is used", count);
		_threadCount = std::min(std::max(count, 1), getMaxThreadCount());
	}

	playback::DrawScheduler::Statistics NodeScheduler::getStatistics() const {
		return _scheduler ? _scheduler->getStatistics() : playback::DrawScheduler::Statistics();
	}

	void NodeScheduler::add(SkeletonRenderer &node) {
		if (node._schedulerIndex >= 0) return;
		node._schedulerIndex = static_cast<int>(_nodes.size());
		_nodes.push_back(&node);
	}

	void NodeScheduler::remove(SkeletonRenderer &node) {
		if (node._schedulerIndex < 0) return;
		_nodes[node._schedulerIndex] = _nodes.back();
		_nodes[node._schedulerIndex]->_schedulerIndex = node._schedulerIndex;
		_nodes.pop_back();
		node._schedulerIndex = -1;
		if (node._staleIndex >= 0) {
			_stale[node._staleIndex] = _stale.back();
			_stale[node._staleIndex]->_staleIndex = node._staleIndex;
			_stale.pop_back();
			node._staleIndex = -1;
		}
		if (!_nodes.empty()) return;
		// The commands of this frame may not be drawn yet, and a new scene may bring new nodes at once. So this is checked one or two frames later. It
		// is not scheduled twice.
		Director::getInstance()->getScheduler()->schedule([this](float) {
			if (_nodes.empty()) releaseIdle();
		}, this, 0, 0, 0, false, "spine-release");
	}

	void NodeScheduler::markStale(SkeletonRenderer &node) {
		if (node._schedulerIndex < 0 || node._staleIndex >= 0) return;
		node._staleIndex = static_cast<int>(_stale.size());
		_stale.push_back(&node);
	}

	unsigned int NodeScheduler::beginDraw() {
		const unsigned int frame = Director::getInstance()->getTotalFrames();
		if (_hasDrawn && _drawnFrame == frame) return frame;
		_hasDrawn = true;
		_drawnFrame = frame;
		_verifications = 0;
		_retired.clear();
		EngineEvents::watch();
		return frame;
	}

	void NodeScheduler::releaseLater(std::shared_ptr<const void> resource) {
		if (resource) _retired.push_back(std::move(resource));
	}

	bool NodeScheduler::takeVerification() {
		if (_verifications >= MAX_VERIFICATIONS_PER_FRAME) return false;
		_verifications++;
		return true;
	}

	void NodeScheduler::releaseIdle() {
		if (_hasDrawn && _drawnFrame == Director::getInstance()->getTotalFrames()) return;
		_retired.clear();
		if (_scheduler) _scheduler->releaseMemory();
		FrameResource::releaseAllIdle();
	}

	void NodeScheduler::releaseAll() {
		_hasDrawn = _hasGathered = _hasRun = false;
		_retired.clear();
		if (_scheduler) _scheduler->releaseMemory();
		FrameResource::resetAll();
	}

	void NodeScheduler::append(SkeletonRenderer &node, Demand demand, bool isCurrent, unsigned int frame) {
		playback::DrawRequest request;
		if (!node.describeRequest(request, demand, isCurrent, frame)) return;
		_requests.push_back(request);
		_requestNodes.push_back(&node);
	}

	void NodeScheduler::compute(SkeletonRenderer &node, Demand demand, unsigned int frame) {
		_requests.clear();
		_requestNodes.clear();
		append(node, demand, true, frame);
		// The first computation in a frame includes all other nodes that will be drawn. After that, only what became invalid again is computed.
		const bool isFirst = !_hasGathered || _gatheredFrame != frame;
		_hasGathered = true;
		_gatheredFrame = frame;
		for (SkeletonRenderer *other : isFirst ? _nodes : _stale)
			if (other != &node) append(*other, Demand::Content, false, frame);
		for (SkeletonRenderer *other : _stale) other->_staleIndex = -1;
		_stale.clear();
		run(frame);
	}

	void NodeScheduler::computeAlone(SkeletonRenderer &node, Demand demand, unsigned int frame) {
		_requests.clear();
		_requestNodes.clear();
		append(node, demand, true, frame);
		run(frame);
	}

	void NodeScheduler::run(unsigned int frame) {
		// Changing the number of threads drops existing results, so it waits until those of the last frame are not used any more.
		const bool isNewFrame = !_hasRun || _lastRunFrame != frame;
		if (!_scheduler || (isNewFrame && _scheduler->getThreadCount() != _threadCount)) {
			_scheduler.reset();
			_scheduler.reset(new playback::DrawScheduler(_threadCount));
		}
		_hasRun = true;
		_lastRunFrame = frame;
		playback::AnimationCache &cache = playback::AnimationCache::getInstance();
		_samplers.clear();
		if (isNewFrame) cache.getPendingSamplers(std::min(_threadCount, MAX_SAMPLERS_PER_FRAME), _samplers);
		try {
			_scheduler->run(_requests, _samplers, frame);
		} catch (...) {
			// A world transform must not be computed twice, see dependsOnInactiveBones.
			for (size_t i = 0; i < _requests.size(); i++)
				if (_requests[i].worldReady) _requestNodes[i]->_worldPending = false;
			throw;
		}
		if (!_samplers.empty()) cache.collectFinished(frame);
		// The system may not be able to provide that many threads.
		if (isNewFrame) _threadCount = _scheduler->getThreadCount();
		for (size_t i = 0; i < _requests.size(); i++) _requestNodes[i]->acceptResult(_requests[i], frame);
	}
}
