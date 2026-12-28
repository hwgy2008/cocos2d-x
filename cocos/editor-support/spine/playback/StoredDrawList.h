#ifndef SPINE_PLAYBACK_STOREDDRAWLIST_H_
#define SPINE_PLAYBACK_STOREDDRAWLIST_H_

#include <spine/playback/DrawList.h>

#include <cstring>
#include <memory>

namespace spine {
	namespace playback {

		/// A DrawList that owns its memory, to keep it for more than a frame.
		class StoredDrawList {
		public:
			explicit StoredDrawList(const DrawList &source) : _list(source) {
				int vertexCount = 0, indexCount = 0;
				for (int i = 0; i < source.batchCount; i++) {
					vertexCount += source.batches[i].vertexCount;
					indexCount += source.batches[i].indexCount;
				}
				const size_t batchBytes = source.batchCount * sizeof(DrawBatch), vertexBytes = static_cast<size_t>(vertexCount) * source.vertexStride * sizeof(float), indexBytes = indexCount * sizeof(unsigned short);
				_size = batchBytes + vertexBytes + indexBytes;
				_memory.reset(new char[_size]);
				// In descending order of alignment, so no padding is needed.
				char *memory = _memory.get();
				_list.batches = reinterpret_cast<const DrawBatch *>(memory);
				_list.vertices = reinterpret_cast<float *>(memory + batchBytes);
				_list.indices = reinterpret_cast<const unsigned short *>(memory + batchBytes + vertexBytes);
				if (batchBytes) std::memcpy(memory, source.batches, batchBytes);
				if (vertexBytes) std::memcpy(memory + batchBytes, source.vertices, vertexBytes);
				if (indexBytes) std::memcpy(memory + batchBytes + vertexBytes, source.indices, indexBytes);
			}

			const DrawList &getList() const { return _list; }
			size_t getSize() const { return _size; }

		private:
			std::unique_ptr<char[]> _memory;
			size_t _size;
			DrawList _list;
		};
	}
}

#endif
