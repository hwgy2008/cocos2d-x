#ifndef SPINE_PLAYBACK_POSEPLAYER_H_
#define SPINE_PLAYBACK_POSEPLAYER_H_

#include <spine/playback/StateApply.h>
#include <spine/playback/TimelineCursors.h>

namespace spine {
	namespace playback {
		class AnimationTimelines;

		/// The pose updates of a skeleton: the main thread records to which time of the animation it has to be updated, any thread can apply that
		/// later.
		///
		/// The result is exactly the same as that of AnimationState::apply. Timelines that never change are only applied a few times in the beginning:
		/// every property depends on its previous value and on the timeline.
		/// So if one run did not change anything, no later one will either as long as the skeleton is not changed by others, and it can be skipped.
		/// For the timelines that change see TimelineCursors.
		/// This is decided for every timeline: rotations start from the current value, and some alternate between two adjacent floats forever.
		/// These are applied every time without affecting others.
		///
		/// A skeleton can only be used by one thread at a time.
		class PosePlayer {
		public:
			/// Records an update: the animation goes from lastTime to time, and the time of the skeleton advances by deltaTime. If the last one was
			/// not applied yet, it is left for applyPrevious.
			/// timelines must stay valid until the update was applied or forget is called. The last one must not be from an AnimationState, call
			/// applyState before.
			void schedule(AnimationTimelines &timelines, float lastTime, float time, float deltaTime);
			/// Records a complete AnimationState::apply. Returns false if it cannot be put off, see StateApply::schedule. There must be no update that
			/// was not applied yet.
			/// Until it is applied, call applyState before state is changed.
			bool schedule(AnimationState &state, float deltaTime, const StateApply::Source &source);
			bool isPending() const { return _current.isPending; }

			/// Applies the recorded updates. Does nothing if there are none.
			void apply(Skeleton &skeleton);
			/// Applies the recorded update now if it needs the AnimationState.
			void applyState(Skeleton &skeleton);
			/// Applies the earlier one
			void applyPrevious(Skeleton &skeleton);
			/// The earlier one is not needed any more, only what is in AnimationTimelines::getTurning is applied. Returns true if it really had not
			/// been applied.
			bool dropPrevious(Skeleton &skeleton);

			/// Whether the pose of the skeleton, after the recorded updates, is that of an animation at some time.
			bool getMoment(Animation *&animation, float &time) const;
			/// The skeleton was changed by others. Updates that were not applied are dropped.
			void disturb();
			/// The same, and timelines is about to become invalid.
			void forget();
			/// The content of the timelines was changed, so all are applied the next time.
			void distrust() {
				_settled = nullptr;
				_cursors.reset();
			}
			/// The content of the timelines may have been changed. The next run compares the checksum first and goes on skipping if nothing has
			/// changed.
			void recheck() { _mayHaveChanged = true; }

			/// Whether the last recorded update will skip the timelines that never change
			bool isSettled() const { return isSettledFor(_current); }
			/// Verifies the skipped timelines: applies each and returns the first one that changes the skeleton, or null if none does.
			Timeline *findChanged(Skeleton &skeleton) const;

		private:
			/// One of timelines and state is not null
			struct Moment {
				AnimationTimelines *timelines = nullptr;
				AnimationState *state = nullptr;
				float lastTime = 0, time = 0, deltaTime = 0;
				bool isPending = false;
			};

			bool isSettledFor(const Moment &moment) const;
			void run(Skeleton &skeleton, Moment &moment);
			void runTimelines(Skeleton &skeleton, const Moment &moment);
			void compareContents(Skeleton &skeleton, const Moment &moment);

			Moment _current, _previous;
			StateApply _stateApply;
			/// The groups whose timelines that never change were written to the skeleton. Apart from those in _unsettled, applying them again has no
			/// effect.
			const AnimationTimelines *_settled = nullptr;
			unsigned int _settledVersion = 0;
			/// Those that never change but still changed the skeleton when they were applied last
			std::vector<Timeline *> _unsettled;
			/// The checksum of the content when it was written, see AnimationTimelines::computeChecksum
			uint64_t _settledChecksum = 0;
			bool _mayHaveChanged = false;
			TimelineCursors _cursors;
		};
	}
}

#endif
