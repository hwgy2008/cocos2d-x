#ifndef SPINE_PLAYBACK_SKINNINGLAYOUT_H_
#define SPINE_PLAYBACK_SKINNINGLAYOUT_H_

#include <spine/playback/DrawList.h>
#include <spine/playback/DrawListBuilder.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace spine {
	class Attachment;
	class Skeleton;
	class SlotData;

	namespace playback {

		/// A slot in draw order
		struct SkinnedPart {
			SlotData *slot;
			Attachment *attachment;
			bool isRegion;
			/// Changing skins destroys attachments, and a new one may get the same address, so comparing addresses is not enough. Meshes have an id.
			/// Regions have none, so a digest of the content is used.
			uint32_t identity;

			bool operator==(const SkinnedPart &other) const { return slot == other.slot && attachment == other.attachment && identity == other.identity; }
		};

		/// The static data for computing vertices on the GPU: which bones affect every vertex, and how it is split into draw calls.
		/// It depends on a group of slots and can be used as long as they do not change. Only bone matrices and slot colors are needed in every frame.
		class SkinningLayout {
		public:
			/// A vertex can be affected by this many bones at most, more are not supported.
			static const int MAX_INFLUENCES = 4;
			/// A draw call uses this many bones and slots at most, or it is split.
			/// OpenGL ES 2.0 only guarantees 128 constants in the vertex shader: a bone takes 2, a slot 1 or 2 with two colors, and the projection
			/// matrix 4.
			static const int MAX_BONES = 40, MAX_PARTS = 20;

			enum class Blocker {
				None,
				HasClipping,
				/// A mesh is being deformed, so the vertices are not fixed
				Deformed,
				/// A vertex is affected by too many bones, or a slot uses more bones than a draw call can
				TooManyBones,
				/// There are more vertices than 16 bit indices can address
				TooManyVertices
			};

			struct Vertex {
				/// Of every bone: x and y in its space, the weight, and its index in this draw call
				float influences[MAX_INFLUENCES][4];
				/// Texture coordinates, and the index of the slot in this draw call
				float u, v, part;
			};

			struct Draw {
				void *texture;
				int blendMode;
				int firstIndex, indexCount;
				/// Which bone of the skeleton and which item of parts the indices of this draw call stand for
				std::vector<int> bones, parts;
			};

			/// The slots that the skeleton draws now, including those with an alpha of 0.
			static Blocker collectParts(const DrawInput &input, std::vector<SkinnedPart> &parts);

			/// skeleton is only used to read attachments. Its pose has no effect on the result and is not changed.
			Blocker build(Skeleton &skeleton, const std::vector<SkinnedPart> &skinnedParts);

			/// Bounds that contain all vertices, may be a little larger than necessary.
			Bounds getBounds(Skeleton &skeleton) const;

			std::vector<SkinnedPart> parts;
			std::vector<Vertex> vertices;
			std::vector<unsigned short> indices;
			std::vector<Draw> draws;

		private:
			struct BoneBounds {
				int bone;
				Bounds local;
			};
			void extendBounds(int bone, float x, float y);

			std::vector<BoneBounds> _boneBounds;
		};
	}
}

#endif
