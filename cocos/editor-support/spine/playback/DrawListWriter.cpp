#include <spine/playback/DrawListWriter.h>

#include <spine/playback/FrameArena.h>

#include <spine/Atlas.h>
#include <spine/MeshAttachment.h>
#include <spine/RegionAttachment.h>
#include <spine/SlotData.h>

#include <algorithm>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define SPINE_PLAYBACK_SSE2
#include <emmintrin.h>
#endif

namespace spine {
	namespace playback {

		namespace {
			const int SINGLE_TINT_STRIDE = 6, TWO_COLOR_STRIDE = 7;
			const int COLOR_OFFSET = 3;

			template<class T>
			void ensureSize(std::vector<T> &buffer, size_t size) {
				if (buffer.size() < size) buffer.resize(std::max(size, buffer.size() * 2));
			}

			template<class T>
			T *copyToArena(FrameArena &arena, const std::vector<T> &source, size_t count) {
				T *copy = static_cast<T *>(arena.allocate(count * sizeof(T)));
				if (count) std::memcpy(copy, source.data(), count * sizeof(T));
				return copy;
			}

			/// Adds the index of the first vertex of the slot in this batch to every index.
			void offsetIndices(unsigned short *indices, const unsigned short *triangles, int count, int base) {
				int i = 0;
#ifdef SPINE_PLAYBACK_SSE2
				const __m128i offset = _mm_set1_epi16(static_cast<short>(base));
				for (; i + 8 <= count; i += 8) _mm_storeu_si128(reinterpret_cast<__m128i *>(indices + i), _mm_add_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i *>(triangles + i)), offset));
#endif
				for (; i < count; i++) indices[i] = static_cast<unsigned short>(base + triangles[i]);
			}

			/// Writes the four numbers of a vertex with one color other than x and y: z, color, texture coordinates.
			void fillVertices(float *vertex, const float *uv, int uvStride, int count, const unsigned char (&light)[4]) {
#ifdef SPINE_PLAYBACK_SSE2
				int color;
				std::memcpy(&color, light, sizeof(color));
				const __m128 start = _mm_castsi128_ps(_mm_setr_epi32(0, color, 0, 0));
				for (int i = 0; i < count; i++, vertex += SINGLE_TINT_STRIDE, uv += uvStride) _mm_storeu_ps(vertex + 2, _mm_loadh_pi(start, reinterpret_cast<const __m64 *>(uv)));
#else
				for (int i = 0; i < count; i++, vertex += SINGLE_TINT_STRIDE, uv += uvStride) {
					vertex[2] = 0;
					std::memcpy(vertex + COLOR_OFFSET, light, sizeof(light));
					vertex[4] = uv[0];
					vertex[5] = uv[1];
				}
#endif
			}
		}

		PartGeometry getPartGeometry(SlotData &slot, Attachment &attachment, bool isRegion, int vertexCount) {
			static const unsigned short QUAD[] = {0, 1, 2, 2, 3, 0};
			PartGeometry geometry;
			const api::ImageUVs uvs = api::getUVs(attachment);
			geometry.uvs = uvs.values;
			geometry.uvStride = uvs.stride;
			if (isRegion) {
				geometry.triangles = QUAD;
				geometry.indexCount = 6;
			} else {
				MeshAttachment &mesh = static_cast<MeshAttachment &>(attachment);
				geometry.triangles = mesh.getTriangles().buffer();
				geometry.indexCount = static_cast<int>(mesh.getTriangles().size());
			}
			geometry.texture = api::getTexture(attachment);
			geometry.blendMode = slot.getBlendMode();
			geometry.vertexCount = vertexCount;
			return geometry;
		}

		void DrawListWriter::begin(FrameArena &arena, bool twoColorTint) {
			_arena = &arena;
			_list = DrawList();
			_list.vertexStride = twoColorTint ? TWO_COLOR_STRIDE : SINGLE_TINT_STRIDE;
			_vertexCapacity = 0;
			_vertexCount = 0;
			_indexCount = 0;
			_batches.clear();
		}

		float *DrawListWriter::reserveVertices(int vertexCount, int usedCount) {
			if (vertexCount > _vertexCapacity) {
				const size_t vertexSize = _list.vertexStride * sizeof(float);
				_list.vertices = static_cast<float *>(_arena->reserve(vertexCount * vertexSize, usedCount * vertexSize));
				_vertexCapacity = static_cast<int>(_arena->getReservedSize() / vertexSize);
			}
			return _list.vertices;
		}

		void DrawListWriter::setLastMaterial(void *texture, int blendMode) {
			_list.lastTexture = texture;
			_list.lastBlendMode = blendMode;
		}

		void DrawListWriter::addPart(const PartGeometry &geometry, const float *positions, const unsigned char (&light)[4], const unsigned char (&dark)[4], const BatchLimits &limits) {
			setLastMaterial(geometry.texture, geometry.blendMode);
			if (_batches.empty() || _batches.back().texture != geometry.texture || _batches.back().blendMode != geometry.blendMode ||
				_batches.back().vertexCount + geometry.vertexCount > limits.maxVertices || _batches.back().indexCount + geometry.indexCount > limits.maxIndices) {
				DrawBatch batch = {geometry.texture, geometry.blendMode, _vertexCount, 0, _indexCount, 0};
				_batches.push_back(batch);
			}
			DrawBatch &batch = _batches.back();

			const int stride = _list.vertexStride;
			float *vertex = reserveVertices(_vertexCount + geometry.vertexCount, _vertexCount) + static_cast<size_t>(_vertexCount) * stride;
			const float *uv = geometry.uvs;
			for (int i = 0; positions && i < geometry.vertexCount; i++) std::memcpy(vertex + static_cast<size_t>(i) * stride, positions + i * 2, 2 * sizeof(float));
			if (stride == SINGLE_TINT_STRIDE) fillVertices(vertex, uv, geometry.uvStride, geometry.vertexCount, light);
			else
				for (int i = 0; i < geometry.vertexCount; i++, vertex += stride, uv += geometry.uvStride) {
					vertex[2] = 0;
					std::memcpy(vertex + COLOR_OFFSET, light, sizeof(light));
					std::memcpy(vertex + COLOR_OFFSET + 1, dark, sizeof(dark));
					vertex[stride - 2] = uv[0];
					vertex[stride - 1] = uv[1];
				}

			ensureSize(_indices, static_cast<size_t>(_indexCount) + geometry.indexCount);
			offsetIndices(_indices.data() + _indexCount, geometry.triangles, geometry.indexCount, batch.vertexCount);

			batch.vertexCount += geometry.vertexCount;
			batch.indexCount += geometry.indexCount;
			_vertexCount += geometry.vertexCount;
			_indexCount += geometry.indexCount;
		}

		DrawList DrawListWriter::finish() {
			_arena->commit(static_cast<size_t>(_vertexCount) * _list.vertexStride * sizeof(float));
			_list.indices = copyToArena(*_arena, _indices, _indexCount);
			_list.batches = copyToArena(*_arena, _batches, _batches.size());
			_list.batchCount = static_cast<int>(_batches.size());
			return _list;
		}
	}
}
