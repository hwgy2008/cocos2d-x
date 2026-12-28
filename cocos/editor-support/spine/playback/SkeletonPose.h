#ifndef SPINE_PLAYBACK_SKELETONPOSE_H_
#define SPINE_PLAYBACK_SKELETONPOSE_H_

#include <spine/SpineInternals.h>

#include <vector>

namespace spine {
	namespace playback {

		/// Whether two skeletons look exactly the same after their world transforms were computed from the beginning. Compares the bits of all state
		/// that decides about the result.
		/// If spine-cpp adds a field to skeletons, bones, slots or constraints that affects the picture, it has to be added here.
		bool hasSamePose(Skeleton &a, Skeleton &b);

		/// Compares the same as hasSamePose but allows differences from rounding: applying an animation in other steps changes the last bits.
		/// The picture is not guaranteed to be exactly the same, but the difference is not visible. Rotations that differ by full turns are the same
		/// here, use hasSameTurns to find out whether that affects the picture.
		bool hasNearlySamePose(Skeleton &a, Skeleton &b);

		/// If a constraint multiplies the local rotation by its weight, the number of full turns affects the picture. Returns the indices of the bones
		/// that are read like that, in ascending order.
		/// If animation is not null, only what happens when it is played alone. If it is null, all animations and the mixes between them.
		std::vector<int> findBonesReadAsTurns(SkeletonData &data, Animation *animation);
		/// Whether these bones have made the same number of turns in both. Both skeletons must meet hasNearlySamePose already.
		bool hasSameTurns(Skeleton &a, Skeleton &b, const std::vector<int> &bones);

		/// Whether inactive bones affect the picture. Bones that the skin does not contain are inactive. They do not follow the animation and stay
		/// where they were, or constraints go on computing from their last state.
		/// If active bones below them, constraints or attachments with weights still use them, the picture depends on what was played before the skin
		/// was changed and how often it was updated. The world transform must be computed exactly once for every update then, and it cannot be sampled
		/// in advance.
		bool dependsOnInactiveBones(Skeleton &skeleton);

		/// The state that all inactive bones keep, empty if there are none. Of everything that hasSamePose compares, only this can be changed by
		/// computing the world transform, because a constraint may affect an inactive bone. If it is the same before and after, a skeleton whose
		/// world transform was computed can still be compared with one where it was not.
		void getInactiveBones(Skeleton &skeleton, std::vector<float> &state);

		/// The deformed shape is exactly the one without deformation. After an animation with deformation was mixed out, spine-cpp does not clear it
		/// but leaves the values of the original shape.
		bool isUndeformed(Attachment *attachment, Vector<float> &deform);

		/// Copies the world transform of from to to, with the same effect as computing it. Both skeletons must meet hasSamePose.
		void copyWorldTransform(Skeleton &from, Skeleton &to);
	}
}

#endif
