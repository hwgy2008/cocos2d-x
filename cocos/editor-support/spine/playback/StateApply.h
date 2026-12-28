#ifndef SPINE_PLAYBACK_STATEAPPLY_H_
#define SPINE_PLAYBACK_STATEAPPLY_H_

#include <spine/SpineInternals.h>

#include <vector>

namespace spine {
	namespace playback {
		class SkeletonTimelines;

		/// An AnimationState::apply that is put off, for cases in which the pose cannot be separated from the playback logic, such as mixing and
		/// several tracks. The result is exactly the same as applying at once.
		///
		/// Meanwhile, the game may change the settings of a track through a TrackEntry. Originally such changes have an effect in the next update.
		/// So the settings are recorded. If they have changed when it is applied, the recorded ones are used and the new ones are restored afterwards.
		class StateApply {
		public:
			/// Used to find out whether the animation has events
			struct Source {
				SkeletonData &data;
				SkeletonTimelines &timelines;
				/// The content of the animation may have been changed by code
				bool mayHaveChanged;
			};

			/// Records it and returns true if this one can be put off. It cannot, and has to be applied at once, in these cases:
			/// there will be an event or a completion, the animation is not one of the skeleton data, or a track is applied for the first time or
			/// changes to the next animation in the next update. In the last case, methods of TrackEntry can tell the difference.
			bool schedule(AnimationState &state, const Source &source);
			void run(AnimationState &state, Skeleton &skeleton);
			/// Gives back the memory of the records
			void release();

		private:
			struct Record {
				TrackEntry *track;
				api::TrackSettings settings;
				/// The position and count of the rotation directions in _directions, see api::getRotationDirections
				size_t firstDirection, directionCount;
			};

			/// Records a track and those it is mixing from if it can be put off.
			bool record(TrackEntry &track, bool isBase, const Source &source);

			std::vector<Record> _records;
			std::vector<float> _directions;
		};
	}
}

#endif
