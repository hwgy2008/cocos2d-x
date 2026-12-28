#include <spine/playback/AnimationTimelines.h>
#include <spine/playback/SkeletonPose.h>

#include <spine/playback/TimelineKeys.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			bool isAttachmentTimeline(Timeline &timeline) { return &timeline.getRTTI() == &AttachmentTimeline::rtti; }

			/// Whether the setup pose of the bone is still exactly the same after this value was added.
			bool keepsSetup(BoneData &bone, PropertyId property, float value) {
				auto &setup = bone;
				float base;
				switch (static_cast<Property>(property >> 32)) {
					// Scale is multiplied.
					case Property_ScaleX:
					case Property_ScaleY: return value == 1;
					case Property_Rotate: base = setup.getRotation(); break;
					case Property_X: base = setup.getX(); break;
					case Property_Y: base = setup.getY(); break;
					case Property_ShearX: base = setup.getShearX(); break;
					case Property_ShearY: base = setup.getShearY(); break;
					default: return false;
				}
				// -0 plus 0 is 0.
				return value == 0 && !(base == 0 && std::signbit(base));
			}

			/// The value of the first keyframe is the setup pose.
			bool startsAtSetup(Timeline &timeline, SkeletonData &data) {
				if (isAttachmentTimeline(timeline)) {
					AttachmentTimeline &attachments = static_cast<AttachmentTimeline &>(timeline);
					const Vector<String> &names = attachments.getAttachmentNames();
					return const_cast<Vector<String> &>(names)[0] == data.getSlots()[attachments.getSlotIndex()]->getAttachmentName();
				}
				PropertyId properties[api::MAX_PROPERTIES];
				const size_t count = api::getProperties(timeline, properties);
				for (size_t i = 0; i < count; i++) {
					const size_t index = static_cast<size_t>(properties[i] & 0xffffffff);
					// The color of a slot is not checked here, index is the index of the slot.
					if (properties[i] >> 32 >= Property_Rgb || index >= data.getBones().size() || !keepsSetup(*data.getBones()[index], properties[i], api::getFrames(timeline)[i + 1])) return false;
				}
				return count > 0;
			}

			/// The value is the same at any time from 0 seconds on. Only for timelines whose properties can all be read by api::readProperty.
			bool isConstant(Timeline &timeline, SkeletonData &data) {
				Vector<float> &frames = api::getFrames(timeline);
				// Before the first keyframe the setup pose is shown.
				if (!frames.size() || (!(frames[0] <= 0) && !startsAtSetup(timeline, data))) return false;
				if (isAttachmentTimeline(timeline)) {
					Vector<String> &names = const_cast<Vector<String> &>(static_cast<AttachmentTimeline &>(timeline).getAttachmentNames());
					for (size_t i = 1; i < names.size(); i++)
						if (!(names[i] == names[0])) return false;
					return true;
				}
				const TimelineKeys keys(static_cast<CurveTimeline &>(timeline));
				if (!keys.isUnderstood()) return false;
				for (size_t i = 0; i + 1 < keys.getCount(); i++)
					if (!keys.isFlat(i)) return false;
				return true;
			}

			/// All properties of the timeline can be read and no other timeline controls them.
			bool controlsAlone(Timeline &timeline, const std::vector<PropertyId> &properties) {
				PropertyId own[api::MAX_PROPERTIES];
				const size_t count = api::getProperties(timeline, own);
				for (size_t i = 0; i < count; i++) {
					if (!api::isReadable(own[i])) return false;
					const auto range = std::equal_range(properties.begin(), properties.end(), own[i]);
					if (range.second - range.first != 1) return false;
				}
				return count > 0;
			}

			/// Draw order and deformed meshes cannot be read as properties, so this looks for another timeline of the same type that controls the
			/// same. Returns false for all others.
			bool controlsAloneByType(Timeline &timeline, Vector<Timeline *> &timelines) {
				const RTTI *type = &timeline.getRTTI();
				if (type != &DrawOrderTimeline::rtti && type != &DeformTimeline::rtti) return false;
				for (size_t i = 0; i < timelines.size(); i++) {
					if (timelines[i] == &timeline || &timelines[i]->getRTTI() != type) continue;
					if (type == &DrawOrderTimeline::rtti) return false;
					DeformTimeline &a = static_cast<DeformTimeline &>(timeline), &b = static_cast<DeformTimeline &>(*timelines[i]);
					if (a.getSlotIndex() == b.getSlotIndex() && a.getAttachment() == b.getAttachment()) return false;
				}
				return true;
			}

			/// A 32 bit checksum in four lanes, because one run of the loop reads more than 100 KB of keyframes.
			class Checksum {
			public:
				void add(const float *values, size_t count) {
					size_t i = 0;
					for (; i + 4 <= count; i += 4) {
						uint32_t words[4];
						std::memcpy(words, values + i, sizeof(words));
						for (int k = 0; k < 4; k++) addWord(_lanes[k], words[k]);
					}
					for (; i < count; i++) {
						uint32_t word;
						std::memcpy(&word, values + i, sizeof(word));
						addWord(_lanes[i & 3], word);
					}
					// The count is included, or data that moved from one timeline to the next would not be noticed.
					addWord(_lanes[0], static_cast<uint32_t>(count));
				}

				uint64_t get() const {
					uint64_t result = 0;
					for (uint32_t lane : _lanes) result = (result ^ lane) * 0x9E3779B97F4A7C15ull;
					return result ^ result >> 32;
				}

			private:
				static void addWord(uint32_t &lane, uint32_t word) {
					lane += word * 2246822519u;
					lane = (lane << 13 | lane >> 19) * 2654435761u;
				}
				uint32_t _lanes[4] = {1, 2, 3, 4};
			};

			uint64_t mix(uint64_t identity, const void *pointer) {
				identity = (identity ^ reinterpret_cast<uintptr_t>(pointer)) * 0x9E3779B97F4A7C15ull;
				return identity ^ identity >> 32;
			}
		}

		AnimationTimelines::AnimationTimelines(SkeletonData &data, Animation &animation) : _data(data), _animation(animation) {
			classify();
		}

		AnimationTimelines::~AnimationTimelines() {
			api::destroyEventsOnly(_events);
		}

		void AnimationTimelines::refresh() {
			if (!isCurrent()) classify();
		}

		bool AnimationTimelines::isCurrent() {
			if (_events->getDuration() != _animation.getDuration()) return false;
			Vector<Timeline *> &timelines = _animation.getTimelines();
			uint64_t identity = 0;
			for (size_t i = 0; i < timelines.size(); i++) identity = mix(identity, timelines[i]);
			if (identity != _identity) return false;
			size_t next = 0;
			for (size_t i = 0; i < timelines.size(); i++) {
				// If one that changed does not change any more, it can still be applied as usual.
				if (next < _varying.size() && _varying[next] == timelines[i]) next++;
				else if (!isConstant(*timelines[i], _data)) return false;
			}
			return true;
		}

		uint64_t AnimationTimelines::computeChecksum() const {
			Checksum checksum;
			Vector<BoneData *> &bones = _data.getBones();
			for (size_t i = 0; i < bones.size(); i++) {
				auto &setup = *bones[i];
				const float values[] = {setup.getX(), setup.getY(), setup.getRotation(), setup.getScaleX(), setup.getScaleY(), setup.getShearX(), setup.getShearY()};
				checksum.add(values, sizeof(values) / sizeof(values[0]));
			}
			Vector<Timeline *> &timelines = _animation.getTimelines();
			for (size_t i = 0; i < timelines.size(); i++) {
				Timeline &timeline = *timelines[i];
				if (!timeline.getRTTI().instanceOf(CurveTimeline::rtti) || isDeformTimeline(timeline)) continue;
				Vector<float> &frames = api::getFrames(timeline), &curves = api::getCurves(static_cast<CurveTimeline &>(timeline));
				checksum.add(frames.buffer(), frames.size());
				checksum.add(curves.buffer(), curves.size());
			}
			return checksum.get();
		}

		void AnimationTimelines::classify() {
			static unsigned int lastVersion = 0;
			_version = ++lastVersion;
			_varying.clear();
			_targets.clear();
			_identity = 0;
			api::destroyEventsOnly(_events);
			_events = nullptr;
			_events = api::createEventsOnly(_animation);

			Vector<Timeline *> &timelines = _animation.getTimelines();
			std::vector<PropertyId> properties;
			for (size_t i = 0; i < timelines.size(); i++) {
				_identity = mix(_identity, timelines[i]);
				PropertyId own[api::MAX_PROPERTIES];
				const size_t count = api::getProperties(*timelines[i], own);
				properties.insert(properties.end(), own, own + count);
			}
			std::sort(properties.begin(), properties.end());
			for (size_t i = 0; i < timelines.size(); i++) {
				Timeline &timeline = *timelines[i];
				const bool isKnownType = isAttachmentTimeline(timeline) || timeline.getRTTI().instanceOf(CurveTimeline::rtti);
				const bool isAlone = controlsAlone(timeline, properties);
				if (isKnownType && isAlone && isConstant(timeline, _data)) continue;
				_varying.push_back(&timeline);
				_targets.push_back(getSegmentTarget(timeline, _data, isAlone || controlsAloneByType(timeline, timelines)));
			}
			_turning.clear();
			_constantAttachments.clear();
			for (size_t i = 0, next = 0; i < timelines.size(); i++) {
				if (next < _varying.size() && _varying[next] == timelines[i]) next++;
				else if (isAttachmentTimeline(*timelines[i])) _constantAttachments.push_back(timelines[i]);
			}
			const std::vector<int> bones = findBonesReadAsTurns(_data, nullptr);
			for (size_t i = 0; i < _varying.size() && bones.size(); i++) {
				PropertyId own[api::MAX_PROPERTIES];
				if (&_varying[i]->getRTTI() != &RotateTimeline::rtti || !api::getProperties(*_varying[i], own)) continue;
				if (std::binary_search(bones.begin(), bones.end(), static_cast<int>(own[0] & 0xffffffff))) _turning.push_back(static_cast<uint32_t>(i));
			}
			_varying.shrink_to_fit();
			_targets.shrink_to_fit();
		}

		AnimationTimelines *SkeletonTimelines::find(SkeletonData &data, Animation &animation, bool mayHaveChanged) {
			const auto found = _animations.find(&animation);
			if (found != _animations.end()) {
				if (mayHaveChanged) found->second->refresh();
				return found->second.get();
			}
			if (!api::contains(data.getAnimations(), &animation)) return nullptr;
			std::unique_ptr<AnimationTimelines> &timelines = _animations[&animation];
			timelines.reset(new AnimationTimelines(data, animation));
			return timelines.get();
		}

		Animation *SkeletonTimelines::findEvents(SkeletonData &data, Animation &animation, bool mayHaveChanged) {
			// Mixing to "nothing is played" uses an empty animation, which does not belong to the skeleton data. It has no timelines and so no events.
			if (!animation.getTimelines().size()) return &animation;
			AnimationTimelines *timelines = find(data, animation, mayHaveChanged);
			return timelines ? &timelines->getEvents() : nullptr;
		}
	}
}
