#include <spine/playback/FrameArena.h>

#include <algorithm>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			const size_t ALIGNMENT = 16;
			const size_t MIN_BLOCK_SIZE = 64 * 1024;
			// After this many frames, the largest amount of this period decides whether memory is given back. That is about 10 seconds at 60 fps:
			// enough to give memory back after a scene has changed, without allocating again and again while the amount varies.
			const unsigned int SHRINK_PERIOD = 600;
		}

		void FrameArena::beginFrame(unsigned int frameId) {
			if (frameId == _frameId) return;
			_frameId = frameId;
			_peakBytes = std::max(_peakBytes, _frameBytes);
			_frameBytes = 0;
			_usedInLastBlock = 0;

			bool rebuild = _blocks.size() > 1;
			if (++_framesInPeriod >= SHRINK_PERIOD) {
				rebuild = rebuild || getCapacity() > std::max(_peakBytes * 2, MIN_BLOCK_SIZE);
				_framesInPeriod = 0;
				if (rebuild) {
					_blocks.clear();
					addBlock(_peakBytes);
				}
				_peakBytes = 0;
			} else if (rebuild) {
				const size_t capacity = getCapacity();
				_blocks.clear();
				addBlock(capacity);
			}
		}

		void *FrameArena::allocate(size_t bytes) {
			void *memory = reserve(bytes, 0);
			commit(bytes);
			return memory;
		}

		void *FrameArena::reserve(size_t bytes, size_t keepBytes) {
			if (_blocks.empty() || getReservedSize() < bytes) {
				const size_t previousStart = _usedInLastBlock;
				addBlock(std::max(bytes, getCapacity()));
				if (keepBytes) std::memcpy(_blocks.back().memory.get(), _blocks[_blocks.size() - 2].memory.get() + previousStart, keepBytes);
			}
			return _blocks.back().memory.get() + _usedInLastBlock;
		}

		void FrameArena::commit(size_t bytes) {
			// All block sizes are multiples of 16, so rounding up does not exceed them.
			bytes = (bytes + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
			_usedInLastBlock += bytes;
			_frameBytes += bytes;
		}

		size_t FrameArena::getReservedSize() const {
			return _blocks.back().size - _usedInLastBlock;
		}

		size_t FrameArena::getCapacity() const {
			size_t capacity = 0;
			for (const Block &block : _blocks) capacity += block.size;
			return capacity;
		}

		void FrameArena::addBlock(size_t size) {
			size = (std::max(size, MIN_BLOCK_SIZE) + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
			Block block = {std::unique_ptr<char[]>(new char[size]), size};
			_blocks.push_back(std::move(block));
			_usedInLastBlock = 0;
		}
	}
}
