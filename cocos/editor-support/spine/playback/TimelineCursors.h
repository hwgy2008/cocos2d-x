#ifndef SPINE_PLAYBACK_TIMELINECURSORS_H_
#define SPINE_PLAYBACK_TIMELINECURSORS_H_

#include <spine/SpineInternals.h>

#include <cstdint>
#include <vector>

namespace spine {
	namespace playback {
		class AnimationTimelines;
		struct SegmentTarget;

		/// The two keyframes between which every timeline is when a skeleton plays an animation.
		///
		/// Timeline::apply searches the keyframes from the beginning for every timeline and frame. While an animation plays, almost all of them are
		/// still in the same segment, so it is remembered.
		/// If the value does not change within the segment, it is written to the skeleton once and then skipped until the segment ends. All of this is
		/// in one block of memory, so keyframes are not read when skipping.
		///
		/// The result is exactly the same as calling apply for each. Call distrust when others have changed the skeleton, and reset when the content
		/// of the timelines may have changed.
		class TimelineCursors {
		public:
			/// Applies all timelines of timelines.getVarying().
			void apply(AnimationTimelines &timelines, Skeleton &skeleton, float lastTime, float time);
			/// Applies all as well, but the caller does it one by one and can do other things in between. None may be left out.
			void begin(const AnimationTimelines &timelines);
			void applyOne(AnimationTimelines &timelines, size_t index, Skeleton &skeleton, float lastTime, float time);
			void end() { _isTrusted = true; }

			/// The skeleton may not have the values any more that were written before, so all are applied the next time. The segments are still
			/// remembered.
			void distrust() { _isTrusted = false; }
			void reset() { _version = 0; }
			/// Keyframes and the setup pose of the bones are unchanged, but attachments, deformation, draw order and colors may have changed. What
			/// belongs to bones stays, the others are written again.
			void keepBonesOnly(const AnimationTimelines &timelines);
			/// Gives memory back
			void release();

			/// Whether the item at index is being skipped now
			bool isSkipped(const AnimationTimelines &timelines, size_t index, float time) const;

		private:
			struct Cursor {
				/// The time range of this segment without end. The initial value contains no time.
				float begin, end;
				uint32_t segment : 30;
				/// The value does not change within this segment
				uint32_t isFlat : 1;
				/// The skeleton already has this value, applying it again has no effect
				uint32_t isSettled : 1;
			};

			void step(Cursor &cursor, Timeline &timeline, const SegmentTarget &target, Skeleton &skeleton, float lastTime, float time);

			std::vector<Cursor> _cursors;
			/// The version of the groups that _cursors belongs to, 0 if none
			unsigned int _version = 0;
			/// Whether isSettled is valid
			bool _isTrusted = true;
		};
	}
}

#endif
