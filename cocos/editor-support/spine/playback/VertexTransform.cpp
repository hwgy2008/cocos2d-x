#include <spine/playback/VertexTransform.h>

#include <spine/PrivateMember.h>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define SPINE_PLAYBACK_SSE2
#include <emmintrin.h>
#endif

namespace spine {
	namespace playback {

		namespace {
			const size_t VALUES_PER_BONE = 6;

			// No getter of spine-cpp is inlined. Six calls for every bone would take longer than copying, so the members are read directly.
			SPINE_DEFINE_EXPOSE;
			SPINE_EXPOSE(A, Bone, _a, float);
			SPINE_EXPOSE(B, Bone, _b, float);
			SPINE_EXPOSE(C, Bone, _c, float);
			SPINE_EXPOSE(D, Bone, _d, float);
			SPINE_EXPOSE(WorldX, Bone, _worldX, float);
			SPINE_EXPOSE(WorldY, Bone, _worldY, float);

			// The formulas of these two functions are those of spine-cpp: first vx * a + vy * b + x, then multiplied by the weight and added up in
			// order.
#ifdef SPINE_PLAYBACK_SSE2
			/// Computes x and y of a vertex together. Every step is in the same order as one by one, so the results are exactly equal.
			struct Accumulator {
				__m128 sum = _mm_setzero_ps();

				void add(const float *matrix, float vx, float vy, float weight) {
					// a*vx, c*vx, b*vy, d*vy
					const __m128 products = _mm_mul_ps(_mm_loadu_ps(matrix), _mm_setr_ps(vx, vx, vy, vy));
					const __m128 rotated = _mm_add_ps(products, _mm_movehl_ps(products, products));
					const __m128 moved = _mm_add_ps(rotated, _mm_loadl_pi(_mm_setzero_ps(), reinterpret_cast<const __m64 *>(matrix + 4)));
					sum = _mm_add_ps(sum, _mm_mul_ps(moved, _mm_set1_ps(weight)));
				}
				void store(float *position) const { _mm_storel_pi(reinterpret_cast<__m64 *>(position), sum); }
			};
#else
			struct Accumulator {
				float wx = 0, wy = 0;

				void add(const float *matrix, float vx, float vy, float weight) {
					wx += (vx * matrix[0] + vy * matrix[2] + matrix[4]) * weight;
					wy += (vx * matrix[1] + vy * matrix[3] + matrix[5]) * weight;
				}
				void store(float *position) const {
					position[0] = wx;
					position[1] = wy;
				}
			};
#endif

			template<class Index>
			void computeWeighted(const float *matrices, const Index *bones, const float *vertices, const float *deform, int vertexCount, float *positions, size_t stride) {
				for (int i = 0; i < vertexCount; i++, positions += stride) {
					Accumulator accumulator;
					for (Index count = *bones++; count > 0; count--, vertices += 3) {
						const float *matrix = matrices + static_cast<size_t>(*bones++) * VALUES_PER_BONE;
						if (deform) {
							accumulator.add(matrix, vertices[0] + deform[0], vertices[1] + deform[1], vertices[2]);
							deform += 2;
						} else
							accumulator.add(matrix, vertices[0], vertices[1], vertices[2]);
					}
					accumulator.store(positions);
				}
			}
		}

		void VertexTransform::gather(Skeleton &skeleton) {
			Vector<Bone *> &bones = skeleton.getBones();
			if (_matrices.size() < bones.size() * VALUES_PER_BONE) _matrices.resize(bones.size() * VALUES_PER_BONE);
			float *matrix = _matrices.data();
			for (size_t i = 0; i < bones.size(); i++, matrix += VALUES_PER_BONE) {
				const Bone &bone = *bones[i];
				matrix[0] = bone.*get(A());
				matrix[1] = bone.*get(C());
				matrix[2] = bone.*get(B());
				matrix[3] = bone.*get(D());
				matrix[4] = bone.*get(WorldX());
				matrix[5] = bone.*get(WorldY());
			}
			_isReady = true;
		}

		void VertexTransform::compute(Skeleton &skeleton, Slot &slot, MeshAttachment &mesh, int vertexCount, float *positions, size_t stride) {
			if (!_isReady) gather(skeleton);
			Vector<float> &deform = slot.getDeform();
			computeWeighted(_matrices.data(), mesh.getBones().buffer(), mesh.getVertices().buffer(), deform.size() ? deform.buffer() : nullptr, vertexCount, positions, stride);
		}
	}
}
