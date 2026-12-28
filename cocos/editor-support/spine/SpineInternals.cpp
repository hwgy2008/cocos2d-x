#include <spine/SpineInternals.h>

#include <spine/PrivateMember.h>

#include <cmath>
#include <cstring>

namespace spine {
	namespace api {

		namespace {
			SPINE_DEFINE_EXPOSE;
			SPINE_EXPOSE(Queue, AnimationState, _queue, EventQueue *);

			SPINE_EXPOSE(AnimationsChanged, AnimationState, _animationsChanged, bool);

			SPINE_EXPOSE(DrainDisabled, EventQueue, _drainDisabled, bool);

			struct Drain {
				typedef void (EventQueue::*Type)();
				friend Type get(Drain);
			};
			template struct Expose<Drain, &EventQueue::drain>;

			SPINE_EXPOSE(TrackLast, TrackEntry, _trackLast, float);

			SPINE_EXPOSE(RotationDirections, TrackEntry, _timelinesRotation, Vector<float>);

			SPINE_EXPOSE(NextTrackLast, TrackEntry, _nextTrackLast, float);

			SPINE_EXPOSE(Curves, CurveTimeline, _curves, Vector<float>);

			/// The keyframes are in members of the timelines, most of which are not public.
			template<class T>
			struct FramesOf {
				typedef Vector<float> T::*Type;
				friend Type get(FramesOf);
			};
			template struct Expose<FramesOf<TranslateTimeline>, &TranslateTimeline::_frames>;
			template struct Expose<FramesOf<TwoColorTimeline>, &TwoColorTimeline::_frames>;
			template struct Expose<FramesOf<EventTimeline>, &EventTimeline::_frames>;
			template struct Expose<FramesOf<IkConstraintTimeline>, &IkConstraintTimeline::_frames>;
			template struct Expose<FramesOf<TransformConstraintTimeline>, &TransformConstraintTimeline::_frames>;
			template struct Expose<FramesOf<PathConstraintPositionTimeline>, &PathConstraintPositionTimeline::_frames>;
			template struct Expose<FramesOf<PathConstraintMixTimeline>, &PathConstraintMixTimeline::_frames>;

			template<class T>
			Vector<float> &getHiddenFrames(Timeline &timeline) { return static_cast<T &>(timeline).*get(FramesOf<T>()); }

			struct TimelineKind {
				const RTTI *type;
				/// How many numbers a keyframe has, the first is the time
				size_t entries;
				Vector<float> &(*getFrames)(Timeline &timeline);
				/// The properties it controls, 0 if not used
				int properties[3];
			};
			/// All timeline types.
			const TimelineKind &getKind(Timeline &timeline) {
				static const TimelineKind KINDS[] = {
					{&RotateTimeline::rtti, 2, [](Timeline &t) -> Vector<float> & { return static_cast<RotateTimeline &>(t).getFrames(); }, {Property_Rotate}},
					{&TranslateTimeline::rtti, 3, getHiddenFrames<TranslateTimeline>, {Property_X, Property_Y}},
					{&ScaleTimeline::rtti, 3, getHiddenFrames<TranslateTimeline>, {Property_ScaleX, Property_ScaleY}},
					{&ShearTimeline::rtti, 3, getHiddenFrames<TranslateTimeline>, {Property_ShearX, Property_ShearY}},
					{&ColorTimeline::rtti, 5, [](Timeline &t) -> Vector<float> & { return static_cast<ColorTimeline &>(t).getFrames(); }, {Property_Rgb, Property_Alpha}},
					{&TwoColorTimeline::rtti, 8, getHiddenFrames<TwoColorTimeline>, {Property_Rgb, Property_Alpha, Property_Rgb2}},
					{&AttachmentTimeline::rtti, 1, [](Timeline &t) -> Vector<float> & { return const_cast<Vector<float> &>(static_cast<AttachmentTimeline &>(t).getFrames()); }, {Property_Attachment}},
					{&DeformTimeline::rtti, 1, [](Timeline &t) -> Vector<float> & { return static_cast<DeformTimeline &>(t).getFrames(); }, {Property_Other}},
					{&EventTimeline::rtti, 1, getHiddenFrames<EventTimeline>, {Property_Other}},
					{&DrawOrderTimeline::rtti, 1, [](Timeline &t) -> Vector<float> & { return static_cast<DrawOrderTimeline &>(t).getFrames(); }, {Property_Other}},
					{&IkConstraintTimeline::rtti, 6, getHiddenFrames<IkConstraintTimeline>, {Property_Other}},
					{&TransformConstraintTimeline::rtti, 5, getHiddenFrames<TransformConstraintTimeline>, {Property_Other}},
					{&PathConstraintPositionTimeline::rtti, 2, getHiddenFrames<PathConstraintPositionTimeline>, {Property_Other}},
					{&PathConstraintSpacingTimeline::rtti, 2, getHiddenFrames<PathConstraintPositionTimeline>, {Property_Other}},
					{&PathConstraintMixTimeline::rtti, 3, getHiddenFrames<PathConstraintMixTimeline>, {Property_Other}},
				};
				for (const TimelineKind &kind : KINDS)
					if (kind.type == &timeline.getRTTI()) return kind;
				// A timeline that the game has written, it is not known where its keyframes are.
				static Vector<float> none;
				static const TimelineKind UNKNOWN = {nullptr, 1, [](Timeline &) -> Vector<float> & { return none; }, {Property_Other}};
				return UNKNOWN;
			}

			/// Sends no notifications while it is applied, restores the previous setting afterwards.
			class SilentQueue {
			public:
				explicit SilentQueue(AnimationState &state) : _isDisabled((state.*get(Queue()))->*get(DrainDisabled())), _wasDisabled(_isDisabled) { _isDisabled = true; }
				~SilentQueue() { _isDisabled = _wasDisabled; }

			private:
				bool &_isDisabled;
				const bool _wasDisabled;
			};

			struct NumberField {
				float (TrackEntry::*read)();
				void (TrackEntry::*write)(float);
			};
			const NumberField NUMBERS[] = {
				{&TrackEntry::getDelay, &TrackEntry::setDelay},
				{&TrackEntry::getTrackTime, &TrackEntry::setTrackTime},
				{&TrackEntry::getTrackEnd, &TrackEntry::setTrackEnd},
				{&TrackEntry::getAnimationStart, &TrackEntry::setAnimationStart},
				{&TrackEntry::getAnimationEnd, &TrackEntry::setAnimationEnd},
				{&TrackEntry::getAnimationLast, &TrackEntry::setAnimationLast},
				{&TrackEntry::getAlpha, &TrackEntry::setAlpha},
				{&TrackEntry::getMixTime, &TrackEntry::setMixTime},
				{&TrackEntry::getMixDuration, &TrackEntry::setMixDuration},
				{&TrackEntry::getEventThreshold, &TrackEntry::setEventThreshold},
				{&TrackEntry::getAttachmentThreshold, &TrackEntry::setAttachmentThreshold},
				{&TrackEntry::getDrawOrderThreshold, &TrackEntry::setDrawOrderThreshold},
			};
			const size_t NUMBER_COUNT = sizeof(NUMBERS) / sizeof(NUMBERS[0]);
			static_assert(NUMBER_COUNT == sizeof(TrackSettings::numbers) / sizeof(float), "the size of TrackSettings must match the number of its fields");

			struct FlagField {
				bool (TrackEntry::*read)();
				void (TrackEntry::*write)(bool);
			};
			const FlagField FLAGS[] = {
				{&TrackEntry::getLoop, &TrackEntry::setLoop},
				{&TrackEntry::getHoldPrevious, &TrackEntry::setHoldPrevious},
			};
			const size_t FLAG_COUNT = sizeof(FLAGS) / sizeof(FLAGS[0]);
			static_assert(FLAG_COUNT == sizeof(TrackSettings::flags) / sizeof(bool), "the size of TrackSettings must match the number of its fields");

			SPINE_EXPOSE(TrackAnimation, TrackEntry, _animation, Animation *);

			void setAnimation(TrackEntry &track, Animation &animation) { track.*get(TrackAnimation()) = &animation; }

			/// A skeleton without bones and slots.
			Skeleton &getEmptySkeleton() {
				// Never destroyed: static nodes may still be updated when the program exits.
				static Skeleton *skeleton = new (__FILE__, __LINE__) Skeleton(new (__FILE__, __LINE__) SkeletonData());
				return *skeleton;
			}

			Property getKind(PropertyId property) { return static_cast<Property>(property >> 32); }

			PropertyBits toBits(float a, float b = 0, float c = 0) {
				PropertyBits bits;
				const float values[] = {a, b, c};
				std::memcpy(bits.words, values, sizeof(values));
				return bits;
			}
		}

		TrackEntry *getSeparableTrack(AnimationState &state) {
			// Right after the tracks have changed, AnimationState has to arrange how the timelines are mixed. That needs the real animations, not
			// those that only have the events.
			if (haveTracksChanged(state)) return nullptr;
			Vector<TrackEntry *> &tracks = state.getTracks();
			if (!tracks.size() || !tracks[0]) return nullptr;
			for (size_t i = 1; i < tracks.size(); i++)
				if (tracks[i] && !(tracks[i]->getDelay() > 0)) return nullptr;
			TrackEntry &track = *tracks[0];
			// At TrackEntry::trackEnd it is applied with an alpha of 0 for the last time, which means the setup pose.
			const bool isEnding = track.getTrackTime() >= track.getTrackEnd() && !track.getNext();
			return !(track.getDelay() > 0) && !track.getMixingFrom() && track.getAlpha() == 1 && !isEnding ? &track : nullptr;
		}

		void applyLogic(AnimationState &state, TrackEntry &track, Animation &events) {
			Animation &animation = *track.getAnimation();
			// Notifications are sent after the real animation was put back, because listeners may ask for it.
			const SilentQueue silent(state);
			setAnimation(track, events);
			state.apply(getEmptySkeleton());
			setAnimation(track, animation);
		}

		void applySilently(AnimationState &state, Skeleton &skeleton) {
			const SilentQueue silent(state);
			state.apply(skeleton);
		}

		bool haveTracksChanged(AnimationState &state) { return state.*get(AnimationsChanged()); }

		float getTrackLast(TrackEntry &track) { return track.*get(TrackLast()); }

		Vector<float> &getRotationDirections(TrackEntry &track) { return track.*get(RotationDirections()); }

		bool wasApplied(TrackEntry &track) { return track.*get(NextTrackLast()) != -1; }
		bool mayComplete(TrackEntry &track, float lastTime, float time) {
			const float end = track.getAnimationEnd(), duration = end - track.getAnimationStart();
			if (!track.getLoop()) return time >= end && lastTime < end;
			if (!(duration > 0)) return true;
			// Near the end of a loop, rounding can make a difference between this condition and the next one, so either is enough.
			if (MathUtil::fmod(getTrackLast(track), duration) > MathUtil::fmod(track.getTrackTime(), duration)) return true;
			return static_cast<int>(track.getTrackTime() / duration) > static_cast<int>(getTrackLast(track) / duration);
		}

		namespace {
			// There is no public index, it is in the lower 24 bits of the property id.
			int getConstraintIndex(Timeline &timeline) { return timeline.getPropertyId() & 0xffffff; }
		}

		bool usesPartialTurns(SkeletonData &data, Animation *animation, const RTTI &timeline, int index, float mix) {
			const auto isPartial = [](float value) { return value != std::floor(value); };
			bool isKeyed = false;
			for (size_t i = 0; i < data.getAnimations().size(); i++) {
				if (animation && data.getAnimations()[i] != animation) continue;
				Vector<Timeline *> &timelines = data.getAnimations()[i]->getTimelines();
				for (size_t k = 0; k < timelines.size(); k++) {
					if (&timelines[k]->getRTTI() != &timeline || getConstraintIndex(*timelines[k]) != index) continue;
					isKeyed = true;
					// In both timelines the weight of the rotation comes right after the time.
					Vector<float> &frames = getFrames(*timelines[k]);
					const size_t entries = getFrameEntries(*timelines[k]);
					// Between two keyframes with different values it passes the weights in between. When mixing, that also happens between a keyframe
					// and the weight of the setup pose.
					const float start = animation && frames.size() > 1 ? frames[1] : mix;
					for (size_t f = 1; f < frames.size(); f += entries)
						if (isPartial(frames[f]) || frames[f] != start) return true;
				}
			}
			return isPartial(mix) && !(animation && isKeyed);
		}

		TrackSettings::TrackSettings(TrackEntry &track) {
			for (size_t i = 0; i < NUMBER_COUNT; i++) numbers[i] = (track.*NUMBERS[i].read)();
			for (size_t i = 0; i < FLAG_COUNT; i++) flags[i] = (track.*FLAGS[i].read)();
			blend = track.getMixBlend();
		}

		bool TrackSettings::operator==(const TrackSettings &other) const {
			const bool isSame = blend == other.blend;
			return isSame && !std::memcmp(numbers, other.numbers, sizeof(numbers)) && !std::memcmp(flags, other.flags, sizeof(flags));
		}

		void TrackSettings::replace(const TrackSettings &from, TrackEntry &track) const {
			for (size_t i = 0; i < NUMBER_COUNT; i++)
				if (std::memcmp(&numbers[i], &from.numbers[i], sizeof(float))) (track.*NUMBERS[i].write)(numbers[i]);
			for (size_t i = 0; i < FLAG_COUNT; i++)
				if (flags[i] != from.flags[i]) (track.*FLAGS[i].write)(flags[i]);
			if (blend != from.blend) track.setMixBlend(blend);
		}

		void dispatchEvents(AnimationState &state) {
			((state.*get(Queue()))->*get(Drain()))();
		}

		Animation *createEventsOnly(Animation &animation) {
			Vector<Timeline *> none;
			Animation *events = new (__FILE__, __LINE__) Animation(animation.getName(), none, animation.getDuration());
			Vector<Timeline *> &timelines = animation.getTimelines();
			for (size_t i = 0; i < timelines.size(); i++)
				if (timelines[i]->getRTTI().isExactly(EventTimeline::rtti)) events->getTimelines().add(timelines[i]);
			return events;
		}

		void destroyEventsOnly(Animation *events) {
			if (!events) return;
			// The destructor of an animation destroys its timelines, but these belong to the original animation.
			events->getTimelines().clear();
			delete events;
		}

		Vector<float> &getFrames(Timeline &timeline) { return getKind(timeline).getFrames(timeline); }
		size_t getFrameEntries(Timeline &timeline) { return getKind(timeline).entries; }
		Vector<float> &getCurves(CurveTimeline &timeline) { return timeline.*get(Curves()); }

		size_t getProperties(Timeline &timeline, PropertyId (&properties)[MAX_PROPERTIES]) {
			const TimelineKind &kind = getKind(timeline);
			// In the property id, the lower 24 bits are the index of the bone, slot or constraint.
			const PropertyId index = kind.type == &DeformTimeline::rtti ? 0 : timeline.getPropertyId() & 0xffffff;
			size_t count = 0;
			for (int property : kind.properties)
				if (property) properties[count++] = static_cast<PropertyId>(property) << 32 | index;
			return count;
		}

		bool isColorTimeline(Timeline &timeline) {
			const RTTI *type = &timeline.getRTTI();
			return type == &ColorTimeline::rtti || type == &TwoColorTimeline::rtti;
		}

		bool isReadable(PropertyId property) {
			switch (getKind(property)) {
				case Property_Rotate:
				case Property_X:
				case Property_Y:
				case Property_ScaleX:
				case Property_ScaleY:
				case Property_ShearX:
				case Property_ShearY:
				case Property_Rgb:
				case Property_Alpha:
				case Property_Rgb2:
				case Property_Attachment: return true;
				default: return false;
			}
		}

		PropertyBits readProperty(Skeleton &skeleton, PropertyId property) {
			const size_t index = static_cast<size_t>(property & 0xffffffff);
			switch (getKind(property)) {
				case Property_Rotate: return toBits(skeleton.getBones()[index]->getRotation());
				case Property_X: return toBits(skeleton.getBones()[index]->getX());
				case Property_Y: return toBits(skeleton.getBones()[index]->getY());
				case Property_ScaleX: return toBits(skeleton.getBones()[index]->getScaleX());
				case Property_ScaleY: return toBits(skeleton.getBones()[index]->getScaleY());
				case Property_ShearX: return toBits(skeleton.getBones()[index]->getShearX());
				case Property_ShearY: return toBits(skeleton.getBones()[index]->getShearY());
				case Property_Rgb: {
					const Color &color = skeleton.getSlots()[index]->getColor();
					return toBits(color.r, color.g, color.b);
				}
				case Property_Alpha: return toBits(skeleton.getSlots()[index]->getColor().a);
				case Property_Rgb2: {
					const Color &color = skeleton.getSlots()[index]->getDarkColor();
					return toBits(color.r, color.g, color.b);
				}
				case Property_Attachment: {
					PropertyBits bits;
					const Attachment *attachment = skeleton.getSlots()[index]->getAttachment();
					static_assert(sizeof(attachment) <= sizeof(bits.words), "the pointer does not fit");
					std::memcpy(bits.words, &attachment, sizeof(attachment));
					return bits;
				}
				default: return PropertyBits();
			}
		}
	}
}
