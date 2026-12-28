#ifndef SPINE_PLAYBACK_ANIMATIONTIMELINES_H_
#define SPINE_PLAYBACK_ANIMATIONTIMELINES_H_

#include <spine/SpineInternals.h>
#include <spine/playback/SharedPerData.h>
#include <spine/playback/TimelineSegments.h>

#include <memory>
#include <unordered_map>
#include <vector>

namespace spine {
	namespace playback {

		/// The timelines of an animation in two groups: those that have to be applied for every pose and those that do not.
		///
		/// Editors often set keyframes for every property of every bone, and many of them keep the same value throughout. Such a timeline always
		/// writes the same value to the skeleton,
		/// so it does not have to be applied again once the skeleton has it, see PosePlayer.
		///
		/// The groups only change on the main thread while no task runs. All other methods only read and can be called from several threads.
		class AnimationTimelines {
		public:
			AnimationTimelines(SkeletonData &data, Animation &animation);
			~AnimationTimelines();
			AnimationTimelines(const AnimationTimelines &) = delete;
			AnimationTimelines &operator=(const AnimationTimelines &) = delete;

			/// Called when the content of the animation may have been changed by code. If the groups change, they are built again with a new version.
			void refresh();
			/// Every time the groups are built, the version is different, also between animations.
			unsigned int getVersion() const { return _version; }

			Animation &getAnimation() const { return _animation; }
			/// An animation of the same name that only has the event timelines
			Animation &getEvents() const { return *_events; }
			/// The timelines that have to be applied every time, in the order of the animation. All others never change.
			const std::vector<Timeline *> &getVarying() const { return _varying; }
			/// The kind of every item of getVarying, see TimelineCursors
			const std::vector<SegmentTarget> &getTargets() const { return _targets; }
			/// Which items of getVarying have to be applied in every step, even if nobody looks at the poses in between.
			/// When spine plays a rotation, it turns from the current angle in the nearest direction. If steps are skipped, the number of turns can be
			/// different, and some constraints read it, see findBonesReadAsTurns.
			const std::vector<uint32_t> &getTurning() const { return _turning; }
			/// Those that never change and set attachments. Which attachment is shown also depends on the skin, and the game may have added something
			/// to it.
			const std::vector<Timeline *> &getConstantAttachments() const { return _constantAttachments; }

			/// A checksum of keyframes, curves and the setup pose of the bones, which changes with the content. Attachments, deformation and draw
			/// order are not included.
			uint64_t computeChecksum() const;

		private:
			/// Whether the current groups still apply.
			bool isCurrent();
			void classify();

			SkeletonData &_data;
			Animation &_animation;
			Animation *_events = nullptr;
			std::vector<Timeline *> _varying;
			std::vector<SegmentTarget> _targets;
			std::vector<uint32_t> _turning;
			std::vector<Timeline *> _constantAttachments;
			/// An identifier made from the addresses of all timelines, to find out if any was added, removed or replaced
			uint64_t _identity = 0;
			unsigned int _version = 0;
		};

		/// The groups for all animations of a skeleton data that were played, shared by the nodes that use it.
		class SkeletonTimelines {
		public:
			/// Only animations that belong to data have groups, they live as long as the data. Returns null for those that the game created, because
			/// they may be destroyed at any time.
			/// mayHaveChanged: the content of the animation may have been changed by code and has to be checked.
			AnimationTimelines *find(SkeletonData &data, Animation &animation, bool mayHaveChanged);
			/// An animation of the same name that only has the event timelines. Returns null if there are no groups and it is not an empty animation.
			Animation *findEvents(SkeletonData &data, Animation &animation, bool mayHaveChanged);

		private:
			friend class SharedPerData<SkeletonTimelines>;
			SkeletonTimelines() {}

			std::unordered_map<const Animation *, std::unique_ptr<AnimationTimelines>> _animations;
		};
	}
}

#endif
