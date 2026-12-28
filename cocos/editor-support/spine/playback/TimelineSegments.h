#ifndef SPINE_PLAYBACK_TIMELINESEGMENTS_H_
#define SPINE_PLAYBACK_TIMELINESEGMENTS_H_

#include <spine/SpineInternals.h>

#include <cstdint>

namespace spine {
	namespace playback {

		/// What can be saved when a timeline advances.
		enum class SegmentKind : uint8_t {
			/// Nothing is known, its own apply is called every time
			Opaque,
			/// Can be skipped while it is in a segment that does not change, otherwise apply is called
			Skippable,
			/// Draw order: never changes within a segment, so writing it once is enough
			DrawOrder,
			// Apart from skipping, these can be computed directly if the segment is known, without searching and without virtual functions.
			Rotate,
			Translate,
			Scale,
			Shear,
			Color,
			TwoColor,
			Deform
		};

		/// The kind of a timeline and what it controls
		struct SegmentTarget {
			SegmentKind kind = SegmentKind::Opaque;
			/// How many numbers a keyframe has, the first is the time
			uint8_t entries = 1;
			/// The index of the bone or slot
			uint16_t index = 0;
			/// The setup pose of the bone, null if it does not control a bone
			BoneData *bone = nullptr;
		};

		/// The keyframes divide a timeline into segments: segment 0 is before the first keyframe, segment k is from keyframe k to the next one, and
		/// the last is after the last keyframe.
		///
		/// isAlone: no other timeline controls the same properties. If there is one, skipping this timeline would leave what the other has written, so
		/// it can only be Opaque.
		SegmentTarget getSegmentTarget(Timeline &timeline, SkeletonData &data, bool isAlone);

		/// The segment of a time. hint is the previous result, most likely it is the same or the next one. [begin, end) is the time range of the
		/// segment.
		size_t findSegment(Timeline &timeline, const SegmentTarget &target, float time, size_t hint, float &begin, float &end);

		/// Whether the same value is written to the skeleton at any time within this segment.
		bool isFlatSegment(Timeline &timeline, const SegmentTarget &target, size_t segment);

		/// Writes the value at time, with exactly the same result as api::applyTimeline. time must be in segment, and kind must not be Opaque.
		void applySegment(Timeline &timeline, const SegmentTarget &target, Skeleton &skeleton, size_t segment, float lastTime, float time);
	}
}

#endif
