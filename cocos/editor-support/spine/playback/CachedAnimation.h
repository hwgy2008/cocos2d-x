#ifndef SPINE_PLAYBACK_CACHEDANIMATION_H_
#define SPINE_PLAYBACK_CACHEDANIMATION_H_

#include <spine/SpineInternals.h>
#include <spine/playback/DrawList.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace spine {
	class Attachment;
	class SlotData;

	namespace playback {
		class FrameArena;
		struct DrawInput;
		struct DrawResult;

		/// The draw content of an animation, computed in advance: positions and slot colors at a number of times, with linear interpolation between
		/// them.
		///
		/// It is only read after it was built, so several threads can use it. It must be released before the skeleton data.
		class CachedAnimation {
		public:
			struct Part {
				SlotData *slot;
				Attachment *attachment;
				bool isRegion;
				/// Whether a slot has a dark color. If so, every time stores 4 numbers more.
				bool hasDark;
				int vertexCount;
			};

			/// The slots of a time in draw order. Shared by times that have the same ones.
			struct PartList {
				std::vector<Part> parts;
				int vertexCount = 0;
				/// How many numbers the colors of a time take
				int colorCount = 0;

				/// These are read from the attachments by merge and used directly for playing.
				std::vector<float> uvs;
				std::vector<unsigned short> indices;
				std::vector<DrawBatch> batches;

				/// Merges adjacent slots with the same material.
				void merge();

				/// GPU data that the renderer attaches, released with this object. Only used on the main thread.
				mutable std::shared_ptr<void> gpuData;
			};

			struct Frame {
				float time;
				int partList;
				/// This one is shown until the next time, without interpolation. Used for jumps, where this is very short.
				bool isHeld;
				/// The start in positions and colors. If the content is exactly the same as at the previous time, both point to the same place.
				uint32_t firstPosition, firstColor;
				/// The bounds of all slots, which is also the range of the quantized positions
				Bounds bounds;
			};

			/// In ascending order of time, at least one.
			/// Times with different slots are not interpolated either, the previous one is shown. Where a keyframe jumps, there are two adjacent times
			/// with no other float between them.
			std::vector<Frame> frames;
			std::vector<PartList> partLists;
			/// x and y of every vertex, 0 to 65535 corresponds to the ends of Frame::bounds
			std::vector<uint16_t> positions;
			/// r, g, b and a of every slot, followed by 4 more for the dark color if there is one. 0 to 65535 corresponds to 0 to 1, without the color
			/// of the node and without premultiplied alpha.
			/// 16 bits are used because it is still multiplied by the color of the node and then rounded. With 8 bits it would be rounded twice and
			/// differ by a level.
			std::vector<uint16_t> colors;
			/// How much interpolated positions differ at most from those computed directly, in units of the skeleton. Measured between the times when
			/// sampling.
			/// Periods with isHeld are not included: a real pose is shown there, just up to AnimationSampler::MIN_INTERVAL_SECONDS too early.
			float maxError = 0;

			/// GPU data that the renderer attaches, released with this object. Only used on the main thread.
			mutable std::shared_ptr<void> gpuData;

			size_t getSize() const;

			/// Interpolates between a and b by ratio. Without interpolation b is a.
			struct Moment {
				const Frame *a, *b;
				float ratio;

				Bounds getBounds() const;

				/// Turns the integers in positions into a position: x = baseX + x of a * scaleXA + x of b * scaleXB, the same for y.
				/// GPU instancing uses these numbers in the same order, only then do the positions of both modes just differ in the last bit.
				struct Scale {
					float baseX, baseY, scaleXA, scaleYA, scaleXB, scaleYB;
				};
				Scale getScale() const;
			};
			Moment locate(float time) const;

			/// The integers in colors multiplied by this have the unit of the bytes of a vertex color: 65535 is 257 times 255.
			static float getColorUnit() { return 1.f / 257; }

			/// Builds the draw content at time and writes it to result. If boundsOnly is true, only the bounds are given.
			/// Only the color, premultiplied alpha and two colors are used from input, not the skeleton.
			void draw(float time, const DrawInput &input, bool boundsOnly, FrameArena &arena, DrawResult &result) const;
		};
	}
}

#endif
