#ifndef SPINE_PLAYBACK_VERTEXTRANSFORM_H_
#define SPINE_PLAYBACK_VERTEXTRANSFORM_H_

#include <spine/SpineInternals.h>

#include <vector>

namespace spine {
	namespace playback {

		/// Computes the vertices of meshes with weights, with exactly the same result as VertexAttachment::computeWorldVertices.
		///
		/// Every vertex reads the matrices of several bones. Bones are spread over the memory and a matrix is only a small part of one. So all
		/// matrices are copied to one block of memory first.
		class VertexTransform {
		public:
			/// The world transform of the skeleton has changed, so the matrices are copied again the next time.
			void begin() { _isReady = false; }
			/// Whether this way should be used. It is not needed without weights.
			static bool isUsedFor(MeshAttachment &mesh) {
				return mesh.getBones().size() > 0;
			}
			/// Writes two numbers for every vertex, with stride numbers from one vertex to the next.
			void compute(Skeleton &skeleton, Slot &slot, MeshAttachment &mesh, int vertexCount, float *positions, size_t stride);

		private:
			void gather(Skeleton &skeleton);

			/// Six numbers for every bone: a, c, b, d, x, y
			std::vector<float> _matrices;
			bool _isReady = false;
		};
	}
}

#endif
