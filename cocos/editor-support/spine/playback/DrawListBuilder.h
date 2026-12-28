#ifndef SPINE_PLAYBACK_DRAWLISTBUILDER_H_
#define SPINE_PLAYBACK_DRAWLISTBUILDER_H_

#include <spine/Color.h>
#include <spine/playback/DrawList.h>
#include <spine/playback/DrawListWriter.h>
#include <spine/playback/VertexTransform.h>

#include <vector>

namespace spine {
	class Attachment;
	class Skeleton;
	class SkeletonClipping;
	class Slot;

	namespace playback {
		class FrameArena;

		/// Everything apart from the pose that decides about the draw content
		struct DrawInput {
			Skeleton *skeleton;
			/// Only draws slots whose index in the SlotData is in this range, both ends included.
			int startSlotIndex, endSlotIndex;
			/// The color that every slot is multiplied by
			Color tint;
			bool premultipliedAlpha;
			bool twoColorTint;
		};

		/// Converts it to the 4 bytes of a vertex, in the order r, g, b, a.
		/// When an animation is mixed at less than full alpha, spine-cpp does not limit the dark color, and a curve that overshoots makes it less than
		/// 0 or more than 1. Converting that to a byte would be undefined, so it is limited first.
		void packColor(const Color &color, unsigned char *bytes);

		/// The final light and dark color of a slot in the order r, g, b, a.
		struct PartColors {
			unsigned char light[4], dark[4];
			/// Completely transparent, must not be drawn: the dark color and some blend modes do not depend on alpha, so it would be visible.
			bool transparent;
		};
		PartColors getPartColors(const DrawInput &input, Slot &slot, Attachment &attachment, bool isRegion);
		/// The same without rounding. Returns the light color, dark is the dark color. Must not be drawn if the alpha of the light color is 0.
		Color getPartColor(const DrawInput &input, Slot &slot, Attachment &attachment, bool isRegion, Color &dark);

		/// A region or mesh whose positions were computed but not merged yet, used to sample animations
		struct PosedPart {
			Slot *slot;
			Attachment *attachment;
			bool isRegion;
			int vertexCount;
			/// x and y of every vertex, with stride numbers from one vertex to the next
			const float *positions;
			int stride;
		};

		/// Turns the current pose of a skeleton into a DrawList.
		///
		/// if (!builder.computePositions(input, frames, arena, bounds, &limits)) return;
		/// const DrawList list = builder.build(clipper, limits);
		/// Slots that cannot be clipped are written completely in the first step. Otherwise all positions would be computed first and the same memory
		/// would be visited again for the colors. Those that may be clipped are left for the second step.
		///
		/// Vertices are written directly to the arena, whose space is not taken before build is called.
		/// Other internal buffers only grow, up to the size of the largest skeleton that was drawn. So several skeletons should share an instance.
		///
		/// Skeleton and skeleton data are only read. So threads can each use an instance and handle skeletons with the same data at the same time.
		class DrawListBuilder {
		public:
			/// Computes the positions of all visible slots. Returns false if there is no visible region or mesh, bounds is not changed then.
			/// bounds is the range before clipping. Until build returns, the arena must not change the frame or allocate anything else.
			/// limits must be the same as what is passed to build later. If it is null, only positions are computed. All slots can be taken with
			/// getParts then, and build can be called as well.
			bool computePositions(const DrawInput &input, FrameArena &arena, Bounds &bounds, const BatchLimits *limits = nullptr);
			/// Only computes the bounds, with the same result as computePositions. Used when the skeleton is probably outside of the screen, saves
			/// colors and writing vertices. build must not be called afterwards.
			bool computeBounds(const DrawInput &input, Bounds &bounds);
			/// The slot without a texture that the last computePositions met, it is not drawn. Returns nullptr if there is none.
			const Slot *getSlotWithoutRegion() const { return _slotWithoutRegion; }

			/// Builds the draw content from the result of the last computePositions. The skeleton must not change in between.
			/// What it returns is valid until the arena changes the frame.
			DrawList build(SkeletonClipping &clipper, const BatchLimits &limits);

			/// All slots of the last computePositions, including completely transparent ones. Returns false if there is clipping. The limits of that
			/// call must have been null.
			/// positions is valid until the next computePositions.
			bool getParts(std::vector<PosedPart> &parts);

		private:
			enum class EntryKind {
				Region,
				Mesh,
				ClipStart,
				/// Not drawn, but a clipping area may end with this slot
				ClipEndOnly
			};

			struct Entry {
				Slot *slot;
				/// The texture, texture coordinates and triangles are read from it
				Attachment *attachment;
				EntryKind kind;
				/// The positions are in the final vertices already. Otherwise they are in _detachedPositions from firstPosition on.
				bool inPlace;
				bool transparent;
				int firstPosition;
				int vertexCount;
				unsigned char light[4], dark[4];
			};

			bool collect(const DrawInput &input, Bounds &bounds);
			void extendBounds(const float *positions, int vertexCount, int stride, Bounds &bounds);
			void computeVertices(const DrawInput &input, Slot &slot, Attachment &attachment, const Entry &entry, float *positions, int stride);
			void addGeometry(const DrawInput &input, Slot &slot, Attachment &attachment, EntryKind kind, bool mayBeClipped, Bounds &bounds);

			std::vector<Entry> _entries;
			std::vector<float> _detachedPositions;
			int _detachedCount = 0;
			int _inPlaceVertexCount = 0;
			/// If this is not null, slots that cannot be clipped are written completely after their positions were computed
			const BatchLimits *_limits = nullptr;
			bool _isBoundsOnly = false;
			bool _hasGeometry = false;
			std::vector<float> _packedUVs;
			VertexTransform _transform;
			/// The skeleton of the last computePositions
			Skeleton *_skeleton = nullptr;
			const Slot *_slotWithoutRegion = nullptr;
			DrawListWriter _writer;
		};
	}
}

#endif
