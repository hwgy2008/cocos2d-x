#ifndef SPINE_PLAYBACK_THREADPOOL_H_
#define SPINE_PLAYBACK_THREADPOOL_H_

#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace spine {
	namespace playback {

		/// Splits a batch of independent tasks between threads, including the one that calls run, and returns when all are done.
		///
		/// Tasks are taken one by one, so faster threads do more. Slow cores do not hold up the others.
		/// Threads that have not woken up are not waited for: when the caller has nothing left to do, it takes back the free places and only waits for
		/// those that are executing a task.
		/// Threads sleep when there are no tasks and do not use the processor.
		class ThreadPool {
		public:
			/// worker starts with 0, which is the thread that calls run. Each worker executes one task at a time.
			typedef std::function<void(int worker, int job)> Job;
			typedef std::function<std::thread(const std::function<void()> &body)> CreateThread;

			/// threadCount includes the thread that calls run. If the system cannot provide enough threads or memory, those that it can are used.
			/// createThread lets tests simulate a failure. If it is empty, threads are created directly.
			explicit ThreadPool(int threadCount, const CreateThread &createThread = CreateThread());
			~ThreadPool();

			int getThreadCount() const;

			/// Uses maxThreads threads at most, including the caller.
			/// If tasks throw, the caller throws the first exception after all tasks have ended. A task must not call run.
			void run(int jobCount, int maxThreads, const Job &job);

		private:
			ThreadPool(const ThreadPool &);
			ThreadPool &operator=(const ThreadPool &);

			void workerLoop(int worker);
			void takeJobs(int worker);

			std::vector<std::thread> _threads;
			std::mutex _mutex;
			std::condition_variable _wake, _finished;
			const Job *_job = nullptr;
			int _jobCount = 0;
			std::atomic<int> _nextJob;
			/// How many more threads can join this batch
			int _openSeats = 0;
			/// How many threads have joined and are not done. Only changed while the lock is held. Without the lock, it is only read to decide whether
			/// to go on spinning.
			std::atomic<int> _running;
			bool _stopping = false;
			std::exception_ptr _error;
		};
	}
}

#endif
