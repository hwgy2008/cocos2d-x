#ifndef SPINE_PLAYBACK_DRAWLIST_H_
#define SPINE_PLAYBACK_DRAWLIST_H_

namespace spine {
	namespace playback {

		/// Triangles that can be drawn at once: they have the same texture and blend mode and are adjacent in the draw order.
		struct DrawBatch {
			/// The texture of the atlas page, set by the TextureLoader. Its type does not matter here.
			void *texture;
			/// A value of spine::BlendMode
			int blendMode;
			int firstVertex, vertexCount;
			/// Indices count from the first vertex of this batch.
			int firstIndex, indexCount;
		};

		/// Everything that a skeleton draws in this frame.
		///
		/// Every component of a vertex takes 4 bytes: x, y, z, color, dark color if there are two, u, v.
		/// A color is 4 bytes in the order r, g, b, a.
		///
		/// The vertices are in a FrameArena and valid in this frame. Indices and batches are there too, or belong to a CachedAnimation and live as
		/// long as it does.
		struct DrawList {
			float *vertices = nullptr;
			const unsigned short *indices = nullptr;
			const DrawBatch *batches = nullptr;
			int batchCount = 0;
			int vertexStride = 0;

			/// The last slot in the draw order whose color is not completely transparent, even if nothing is left of it after clipping. The texture is
			/// null if there is none.
			void *lastTexture = nullptr;
			int lastBlendMode = 0;
		};

		struct Bounds {
			float minX, minY, maxX, maxY;
		};

		/// The limits of a batch. They depend on the engine and are given by whoever submits the commands.
		struct BatchLimits {
			int maxVertices, maxIndices;
		};
	}
}

#endif
