#ifndef SPINE_PLAYBACK_DRAWLISTWRITER_H_
#define SPINE_PLAYBACK_DRAWLISTWRITER_H_

#include <spine/SpineInternals.h>
#include <spine/playback/DrawList.h>

#include <cstddef>
#include <vector>

namespace spine {
	class Attachment;
	class SlotData;

	namespace playback {
		class FrameArena;

		/// The triangles of a slot. The pointers refer to data of the attachment or of the clipper
		struct PartGeometry {
			void *texture;
			int blendMode;
			/// The texture coordinates of vertex i are uvs[i * uvStride] and the next one.
			const float *uvs;
			int uvStride;
			const unsigned short *triangles;
			int vertexCount, indexCount;
		};

		/// The texture, texture coordinates and triangles of a region or mesh
		PartGeometry getPartGeometry(SlotData &slot, Attachment &attachment, bool isRegion, int vertexCount);

		/// Writes slots one by one in draw order and merges adjacent ones with the same material into a DrawList.
		///
		/// Vertices are written directly to the arena, whose space is not taken before finish. Until then the arena must not change the frame or
		/// allocate anything else.
		/// Other internal buffers only grow, up to the size of the largest skeleton that was written. So several skeletons should share an instance.
		class DrawListWriter {
		public:
			void begin(FrameArena &arena, bool twoColorTint);
			int getStride() const { return _list.vertexStride; }

			/// Makes sure that vertexCount vertices fit and keeps the first usedCount, which were written already. Returns the address of the first
			/// vertex, valid until the next call.
			float *reserveVertices(int vertexCount, int usedCount);
			/// How many vertices the slots that were written so far have in total
			int getVertexCount() const { return _vertexCount; }

			/// positions are packed x and y. If it is null, the positions were written already, starting at vertex getVertexCount().
			void addPart(const PartGeometry &geometry, const float *positions, const unsigned char (&light)[4], const unsigned char (&dark)[4], const BatchLimits &limits);
			/// A slot of which nothing is left after clipping counts as the last slot that was drawn too.
			void setLastMaterial(void *texture, int blendMode);

			DrawList finish();

		private:
			FrameArena *_arena = nullptr;
			DrawList _list;
			int _vertexCapacity = 0;
			int _vertexCount = 0, _indexCount = 0;
			std::vector<unsigned short> _indices;
			std::vector<DrawBatch> _batches;
		};
	}
}

#endif
