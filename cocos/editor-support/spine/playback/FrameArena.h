#ifndef SPINE_PLAYBACK_FRAMEARENA_H_
#define SPINE_PLAYBACK_FRAMEARENA_H_

#include <cstddef>
#include <memory>
#include <vector>

namespace spine {
	namespace playback {

		/// Memory that is valid for one frame. Draw commands only store the pointer and the engine reads it later in the frame, so the content has to
		/// stay until the next one.
		///
		/// Allocating does not move memory that was given out. When the frame changes, several blocks are merged into one, so no frame allocates once
		/// it has settled.
		/// If less is used for a long time, the rest is given back.
		class FrameArena {
		public:
			/// Recycles all memory of the last frame if frameId differs from the last call.
			void beginFrame(unsigned int frameId);
			void *allocate(size_t bytes);

			/// For content of unknown size: reserve gives at least bytes without taking them, commit takes the actual size after writing.
			/// If it is not enough, call reserve again. The first keepBytes are kept, but the address may change. allocate must not be called in
			/// between.
			void *reserve(size_t bytes, size_t keepBytes);
			void commit(size_t bytes);
			/// The actual size of what the last reserve gave
			size_t getReservedSize() const;

			size_t getCapacity() const;

		private:
			struct Block {
				std::unique_ptr<char[]> memory;
				size_t size;
			};

			void addBlock(size_t size);

			std::vector<Block> _blocks;
			/// How many bytes of the last block were given out
			size_t _usedInLastBlock = 0;
			size_t _frameBytes = 0;
			size_t _peakBytes = 0;
			unsigned int _framesInPeriod = 0;
			unsigned int _frameId = 0;
		};
	}
}

#endif
