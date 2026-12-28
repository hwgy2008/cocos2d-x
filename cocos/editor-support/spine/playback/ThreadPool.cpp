#include <spine/playback/ThreadPool.h>

#include <algorithm>
#include <exception>

namespace spine {
	namespace playback {

		namespace {
			// Yields this many times before it sleeps at the end. A task usually takes some dozens of microseconds, which is about what it costs a
			// thread to sleep and wake up.
			const int YIELDS_BEFORE_SLEEP = 64;
		}

		ThreadPool::ThreadPool(int threadCount, const CreateThread &createThread) : _nextJob(0), _running(0) {
			// Reserves the space first. If allocating failed after the threads were created, nobody would wait for them and the program would be
			// terminated.
			_threads.reserve(std::max(threadCount - 1, 0));
			for (int worker = 1; worker < threadCount; worker++) {
				try {
					const std::function<void()> body = [this, worker] { workerLoop(worker); };
					_threads.push_back(createThread ? createThread(body) : std::thread(body));
				} catch (const std::exception &) {
					break;
				}
			}
		}

		ThreadPool::~ThreadPool() {
			{
				std::lock_guard<std::mutex> lock(_mutex);
				_stopping = true;
			}
			_wake.notify_all();
			for (std::thread &thread : _threads) thread.join();
		}

		int ThreadPool::getThreadCount() const {
			return static_cast<int>(_threads.size()) + 1;
		}

		void ThreadPool::run(int jobCount, int maxThreads, const Job &job) {
			const int seats = std::min({static_cast<int>(_threads.size()), jobCount - 1, maxThreads - 1});
			if (seats < 1) {
				for (int i = 0; i < jobCount; i++) job(0, i);
				return;
			}
			{
				std::lock_guard<std::mutex> lock(_mutex);
				_job = &job;
				_jobCount = jobCount;
				_nextJob = 0;
				_openSeats = seats;
			}
			if (seats == static_cast<int>(_threads.size())) _wake.notify_all();
			else
				for (int i = 0; i < seats; i++) _wake.notify_one();

			takeJobs(0);

			for (int i = 0; i < YIELDS_BEFORE_SLEEP && _running > 0; i++) std::this_thread::yield();
			std::exception_ptr error;
			{
				std::unique_lock<std::mutex> lock(_mutex);
				_openSeats = 0;
				_finished.wait(lock, [this] { return _running == 0; });
				_job = nullptr;
				std::swap(error, _error);
			}
			if (error) std::rethrow_exception(error);
		}

		void ThreadPool::workerLoop(int worker) {
			std::unique_lock<std::mutex> lock(_mutex);
			for (;;) {
				_wake.wait(lock, [this] { return _stopping || _openSeats > 0; });
				if (_stopping) return;
				_openSeats--;
				_running++;
				lock.unlock();
				takeJobs(worker);
				lock.lock();
				if (--_running == 0) _finished.notify_one();
			}
		}

		void ThreadPool::takeJobs(int worker) {
			for (int i = _nextJob++; i < _jobCount; i = _nextJob++) {
				try {
					(*_job)(worker, i);
				} catch (...) {
					std::lock_guard<std::mutex> lock(_mutex);
					if (!_error) _error = std::current_exception();
				}
			}
		}
	}
}
