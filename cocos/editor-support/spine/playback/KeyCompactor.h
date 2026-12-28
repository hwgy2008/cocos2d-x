#ifndef SPINE_PLAYBACK_KEYCOMPACTOR_H_
#define SPINE_PLAYBACK_KEYCOMPACTOR_H_

#include <cstddef>

namespace spine {
	class SkeletonData;

	namespace playback {

		struct CompactionResult {
			/// How many bytes the keyframes and curves of the animations take before and after
			size_t bytesBefore = 0, bytesAfter = 0;
			/// The part of bytesBefore that was reserved without content. SkeletonJson reserves a curve for every keyframe, SkeletonBinary does not.
			size_t bytesUnused = 0;
			size_t keysBefore = 0, keysAfter = 0;
		};

		/// Removes keyframes and curves that are not needed from skeleton data. That saves memory, and searching is faster when an animation advances.
		///
		/// The value of every timeline stays exactly the same at any time and with any blend mode:
		/// if the values at both ends of a segment are the same and the curve is flat, it becomes a segment without a curve. Keyframes between two
		/// such segments are removed.
		/// Timelines keep their objects and the properties they control, they just have fewer keyframes. So code that changes keyframes by index
		/// cannot use such data.
		///
		/// Only called on the main thread while no node uses the data.
		CompactionResult compactKeys(SkeletonData &data);
	}
}

#endif
