#include <spine/playback/AnimationSampler.h>

#include <spine/playback/SkeletonPose.h>
#include <spine/playback/TimelineKeys.h>

#include <spine/Animation.h>
#include <spine/Skeleton.h>
#include <spine/SkeletonData.h>
#include <spine/Slot.h>
#include <spine/SlotData.h>
#include <spine/Timeline.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace spine {
	namespace playback {

		namespace {
			// The longest time between keyframes without a check, so that jumps that only depend on the pose are not missed, for example those of
			// inverse kinematics.
			const float GRID_SECONDS = 1.f / 15;
			// The error is only measured at the points that divide the interval into three parts. There, a parabola has 8/9 of its largest error.
			const float ERROR_MARGIN = 9.f / 8;
			// The real error between the checked points is at most the estimate multiplied by this.
			const float UNMEASURED_RATIO = 1.25f;
			// Color and alpha may each differ by 0.45 of a level at most, one level is 1/255. With premultiplied alpha the errors add up but stay
			// below one level. After cutting off the fraction, the drawn color differs by one level at most.
			const float COLOR_TOLERANCE = 0.45f * 65535 / 255;
			// Arranging this many computed times is not more work than computing one.
			const int ENCODED_PER_EVALUATION = 16;
			// The work for a frame. A bone counts as 3 parts, a timeline as 2 and a vertex as 1.
			const size_t WORK_PER_FRAME = 30000;
			const int MIN_COUNT_PER_FRAME = 2, MAX_COUNT_PER_FRAME = 8;

			void appendColor(std::vector<uint16_t> &colors, const Color &color) {
				// A vertex color is the value multiplied by 255 with the fraction cut off. The same is done here, or the results would differ:
				// 0.4 multiplied by 255 is 101.99999, which rounding would turn into 102.
				for (float value : {color.r, color.g, color.b, color.a}) colors.push_back(static_cast<uint16_t>(std::max(0.f, std::min(value, 1.f)) * 255.f * 257.f));
			}

			/// The color of the slot, followed by the dark color if there is one.
			void appendPartColor(std::vector<uint16_t> &colors, const DrawInput &input, Slot &slot, Attachment &attachment, bool isRegion, bool hasDark) {
				Color dark;
				const Color light = getPartColor(input, slot, attachment, isRegion, dark);
				appendColor(colors, light);
				// Not drawn if it is completely transparent, so the dark color has no effect either. It is stored as 0, or the moment in which it
				// becomes transparent would be found as a jump.
				if (light.a == 0) dark.set(0, 0, 0, 0);
				if (hasDark) appendColor(colors, dark);
			}

			/// Neither nan nor infinite. Looks at the exponent bits directly: if the game is compiled with -ffast-math, the compiler assumes that
			/// there is no nan and removes std::isfinite.
			bool isFinite(float value) {
				uint32_t bits;
				std::memcpy(&bits, &value, sizeof(bits));
				return (bits & 0x7F800000) != 0x7F800000;
			}

			float mix(float a, float b, float ratio) {
				return a + (b - a) * ratio;
			}

			/// colors does not differ much from the interpolation of a and b.
			bool isCloseToMix(const std::vector<uint16_t> &colors, const uint16_t *a, const uint16_t *b, float ratio) {
				for (size_t i = 0; i < colors.size(); i++)
					if (std::abs(colors[i] - mix(a[i], b[i], ratio)) > COLOR_TOLERANCE) return false;
				return true;
			}
		}

		const float AnimationSampler::MIN_INTERVAL_SECONDS = 1.f / 2000;

		AnimationSampler::AnimationSampler(SkeletonData &data, Skin *skin, Animation &animation, float targetError, size_t maxBytes)
			: _data(data), _skin(skin), _animation(animation), _targetError(targetError), _maxBytes(maxBytes), _result(new CachedAnimation()) {
		}

		void AnimationSampler::start() {
			_skeleton.reset(new (__FILE__, __LINE__) Skeleton(&_data));
			if (_skin) _skeleton->setSkin(_skin);
			for (size_t i = 0; i < _skeleton->getBones().size(); i++) _hasInactiveBones = _hasInactiveBones || !_skeleton->getBones()[i]->isActive();
			collectTurnRanges();
			_input.skeleton = _skeleton.get();
			_input.startSlotIndex = 0;
			_input.endSlotIndex = std::numeric_limits<int>::max();
			// Stored before it is multiplied by the color of the node. The dark color is taken as well.
			_input.tint.set(1, 1, 1, 1);
			_input.premultipliedAlpha = false;
			_input.twoColorTint = true;
			collectAnchors();
			// If constraints decide the color, it is not known where its slope changes, so only the points that divide the interval are checked.
			collectColorTracks();
		}

		AnimationSampler::~AnimationSampler() {
		}

		void AnimationSampler::collectAnchors() {
			const float duration = _animation.getDuration();
			std::vector<float> keys;
			Vector<Timeline *> &timelines = _animation.getTimelines();
			for (size_t i = 0; i < timelines.size(); i++) {
				Vector<float> &frames = api::getFrames(*timelines[i]);
				const size_t stride = std::max<size_t>(api::getFrameEntries(*timelines[i]), 1);
				for (size_t frame = 0; frame < frames.size(); frame += stride)
					if (frames[frame] > 0 && frames[frame] <= duration) keys.push_back(frames[frame]);
			}
			std::sort(keys.begin(), keys.end());
			keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

			_anchors.push_back({0, false});
			for (float key : keys) {
				_anchors.push_back({std::nextafter(key, 0.f), true});
				_anchors.push_back({key, false});
			}
			for (int i = 1; i * GRID_SECONDS < duration; i++) _anchors.push_back({i * GRID_SECONDS, false});
			if (duration > 0) _anchors.push_back({duration, false});
			std::sort(_anchors.begin(), _anchors.end(), [](const Anchor &a, const Anchor &b) { return a.time < b.time; });
			_anchors.erase(std::unique(_anchors.begin(), _anchors.end(), [](const Anchor &a, const Anchor &b) { return a.time == b.time; }), _anchors.end());
		}

		void AnimationSampler::collectColorTracks() {
			const float duration = _animation.getDuration();
			Vector<Timeline *> &timelines = _animation.getTimelines();
			for (size_t i = 0; i < timelines.size(); i++) {
				if (!api::isColorTimeline(*timelines[i])) continue;
				CurveTimeline &timeline = static_cast<CurveTimeline &>(*timelines[i]);
				PropertyId properties[api::MAX_PROPERTIES];
				api::getProperties(timeline, properties);
				ColorTrack &track = _colorTracks[static_cast<int>(properties[0] & 0xffffffff)];
				track.timelines.push_back(&timeline);
				const TimelineKeys keys(timeline);
				if (!keys.isUnderstood()) continue;
				Vector<float> &frames = api::getFrames(timeline);
				const size_t entries = api::getFrameEntries(timeline);
				auto addKnot = [&](float time) {
					if (time > 0 && time < duration) track.knots.push_back(time);
				};
				for (size_t key = 0; key + 1 < keys.getCount(); key++) {
					for (size_t channel = 0; channel + 1 < entries; channel++) {
						float time = frames[key * entries], value = frames[key * entries + 1 + channel];
						keys.visitPoints(key, channel, [&](float nextTime, float nextValue) {
							// Values outside of 0 to 1 are cut off when drawing. The moment in which that starts is a change of slope as well.
							for (float limit : {0.f, 1.f})
								if ((value < limit) != (nextValue < limit)) addKnot(time + (limit - value) / (nextValue - value) * (nextTime - time));
							addKnot(nextTime);
							time = nextTime;
							value = nextValue;
						});
					}
				}
			}
			for (auto &item : _colorTracks) {
				std::vector<float> &knots = item.second.knots;
				std::sort(knots.begin(), knots.end());
				knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
			}
		}

		void AnimationSampler::collectTurnRanges() {
			// When spine plays a rotation, it turns from the current angle of the bone in the nearest direction. So it adds up beyond 180 degrees, and
			// the value can be a full turn more or less than one that was computed from the setup pose.
			const float UNLIMITED = std::numeric_limits<float>::infinity();
			for (int bone : findBonesReadAsTurns(_data, &_animation)) _turnRanges.push_back({bone, UNLIMITED, -UNLIMITED});
		}

		bool AnimationSampler::dependsOnHistory() {
			// Which attachments are used changes with the time, so every time is checked. Most skeletons have no inactive bones.
			if (_hasInactiveBones && dependsOnInactiveBones(*_skeleton)) return true;
			// If all angles of the animation are within half a turn, the nearest direction from any time to any other never exceeds a turn. Then the
			// number of turns stays the same as when the cache was entered,
			// and so it is the same as what is sampled here.
			// The angle may be slightly outside between the samples, so some room is left.
			const float LIMIT = 170;
			for (TurnRange &range : _turnRanges) {
				const float rotation = _skeleton->getBones()[range.bone]->getRotation();
				range.lowest = std::min(range.lowest, rotation);
				range.highest = std::max(range.highest, rotation);
				if (range.highest - range.lowest > LIMIT) return true;
			}
			return false;
		}

		bool AnimationSampler::hasAccurateColors(const Interval &interval) {
			const Sample &a = *interval.begin, &b = *interval.end;
			size_t first = 0;
			for (const CachedAnimation::Part &part : _result->partLists[a.partList].parts) {
				const size_t begin = first;
				first += part.hasDark ? 8 : 4;
				const auto found = _colorTracks.find(part.slot->getIndex());
				if (found == _colorTracks.end()) continue;
				const ColorTrack &track = found->second;
				Slot &slot = *_skeleton->getSlots()[found->first];
				for (auto knot = std::upper_bound(track.knots.begin(), track.knots.end(), a.time); knot != track.knots.end() && *knot < b.time; ++knot) {
					// Only the colors are needed, so not the whole pose is computed. The next evaluate resets the skeleton to the setup pose.
					for (Timeline *timeline : track.timelines) api::applyTimeline(*timeline, *_skeleton, *knot, *knot);
					_knotColors.clear();
					appendPartColor(_knotColors, _input, slot, *part.attachment, part.isRegion, part.hasDark);
					if (!isCloseToMix(_knotColors, a.colors.data() + begin, b.colors.data() + begin, (*knot - a.time) / (b.time - a.time))) return false;
				}
			}
			return true;
		}

		int AnimationSampler::getCountPerFrame() const {
			const size_t work = _data.getBones().size() * 3 + _animation.getTimelines().size() * 2 + _vertexCount;
			return std::max(MIN_COUNT_PER_FRAME, static_cast<int>(std::min<size_t>(WORK_PER_FRAME / std::max<size_t>(work, 1), MAX_COUNT_PER_FRAME)));
		}

		AnimationSampler::Sample *AnimationSampler::evaluate(DrawListBuilder &builder, float time) {
			_skeleton->setToSetupPose();
			api::applyToSetupPose(_animation, *_skeleton, time);
			_skeleton->updateWorldTransform();
			if (dependsOnHistory()) {
				_state = State::DependsOnHistory;
				return nullptr;
			}
			std::unique_ptr<Sample> sample(new Sample());
			sample->time = time;
			sample->isHeld = false;
			sample->bounds = Bounds();
			_arena.beginFrame(++_evaluations);
			builder.computePositions(_input, _arena, sample->bounds);
			if (!builder.getParts(_parts)) {
				_state = State::HasClipping;
				return nullptr;
			}
			sample->partList = findPartList(_parts);
			const CachedAnimation::PartList &list = _result->partLists[sample->partList];
			_vertexCount = list.vertexCount;
			sample->positions.reserve(list.vertexCount * 2);
			bool isDefined = true;
			for (size_t i = 0; i < _parts.size(); i++) {
				const PosedPart &part = _parts[i];
				for (int v = 0; v < part.vertexCount; v++) {
					const float x = part.positions[v * part.stride], y = part.positions[v * part.stride + 1];
					sample->positions.push_back(x);
					sample->positions.push_back(y);
					isDefined = isDefined && isFinite(x) && isFinite(y);
				}
				appendPartColor(sample->colors, _input, *part.slot, *part.attachment, part.isRegion, list.parts[i].hasDark);
			}
			if (!isDefined) {
				_state = State::Undefined;
				return nullptr;
			}
			_bytes += getEncodedSize(*sample);
			if (_bytes > _maxBytes) {
				_state = State::TooLarge;
				return nullptr;
			}
			_samples.push_back(std::move(sample));
			return _samples.back().get();
		}

		size_t AnimationSampler::getEncodedSize(const Sample &sample) {
			return sizeof(CachedAnimation::Frame) + (sample.positions.size() + sample.colors.size()) * sizeof(uint16_t);
		}

		int AnimationSampler::findPartList(const std::vector<PosedPart> &parts) {
			std::vector<CachedAnimation::PartList> &lists = _result->partLists;
			for (size_t i = lists.size(); i-- > 0;) {
				const std::vector<CachedAnimation::Part> &known = lists[i].parts;
				if (known.size() != parts.size()) continue;
				size_t same = 0;
				while (same < parts.size() && known[same].slot == &parts[same].slot->getData() && known[same].attachment == parts[same].attachment) same++;
				if (same == parts.size()) return static_cast<int>(i);
			}
			CachedAnimation::PartList list;
			for (const PosedPart &posed : parts) {
				CachedAnimation::Part part;
				part.slot = &posed.slot->getData();
				part.attachment = posed.attachment;
				part.isRegion = posed.isRegion;
				part.hasDark = posed.slot->getData().hasDarkColor();
				part.vertexCount = posed.vertexCount;
				list.vertexCount += part.vertexCount;
				list.colorCount += part.hasDark ? 8 : 4;
				list.parts.push_back(part);
			}
			list.merge();
			lists.push_back(std::move(list));
			return static_cast<int>(lists.size()) - 1;
		}

		float AnimationSampler::measureError(const Sample &sample, const Sample &a, const Sample &b) const {
			// The same rule as in CachedAnimation::draw: if the slots differ, nothing is interpolated and the previous one is shown.
			const Sample &end = a.partList == b.partList ? b : a;
			if (sample.partList != a.partList) return std::numeric_limits<float>::infinity();
			const float ratio = &end == &a ? 0 : (sample.time - a.time) / (b.time - a.time);
			if (!isCloseToMix(sample.colors, a.colors.data(), end.colors.data(), ratio)) return std::numeric_limits<float>::infinity();
			float worst = 0;
			for (size_t i = 0; i < sample.positions.size(); i += 2) {
				const float x = sample.positions[i] - mix(a.positions[i], end.positions[i], ratio), y = sample.positions[i + 1] - mix(a.positions[i + 1], end.positions[i + 1], ratio);
				worst = std::max(worst, x * x + y * y);
			}
			return std::sqrt(worst) * ERROR_MARGIN;
		}

		float AnimationSampler::measureInterval(const Interval &interval, const Sample &first, const Sample &second) const {
			const Sample &a = *interval.begin, &b = *interval.end;
			const float error = std::max(measureError(first, a, b), measureError(second, a, b));
			if (error > _targetError || a.partList != b.partList) return error;
			// The movement turns suddenly when inverse kinematics straightens the bones. If that is very close to an end, only a part of it is visible
			// at the two inner points, and it may cancel out with the curvature.
			// A turn near one end moves that end by h, which changes the errors of the two inner points by h/3 and 2h/3. So their difference
			// multiplied by 3 is the largest error it can cause.
			float worst = 0;
			for (size_t i = 0; i < first.positions.size(); i += 2) {
				const float x = first.positions[i] - second.positions[i] + (b.positions[i] - a.positions[i]) / 3, y = first.positions[i + 1] - second.positions[i + 1] + (b.positions[i + 1] - a.positions[i + 1]) / 3;
				worst = std::max(worst, x * x + y * y);
			}
			return std::max(error, std::sqrt(worst) * 3);
		}

		void AnimationSampler::addAnchor(Sample *sample, bool isLeftLimit) {
			if (_isLeftLimitPending) {
				_isLeftLimitPending = false;
				Sample *left = _samples[_samples.size() - 2].get();
				// If there is little difference before and after the keyframe, it is not a jump and only the keyframe is kept.
				if (measureError(*left, *sample, *sample) <= _targetError * 0.1f) {
					_intervals.back().end = sample;
					_bytes -= getEncodedSize(*left);
					_samples.erase(_samples.end() - 2);
				}
				return;
			}
			if (_samples.size() > 1) _intervals.push_back({_samples[_samples.size() - 2].get(), sample});
			_isLeftLimitPending = isLeftLimit;
		}

		void AnimationSampler::refine(const Interval &interval, Sample *first, Sample *second) {
			const float error = measureInterval(interval, *first, *second);
			// If the slots of both ends differ, it is divided until the time of the change is known. Otherwise the new slot would appear late.
			const bool isAccurate = error <= _targetError && interval.begin->partList == interval.end->partList && hasAccurateColors(interval);
			if (isAccurate || interval.end->time - interval.begin->time <= MIN_INTERVAL_SECONDS) {
				if (isAccurate) _result->maxError = std::max(_result->maxError, error);
				else interval.begin->isHeld = true;
				_bytes -= getEncodedSize(*first) + getEncodedSize(*second);
				_samples.resize(_samples.size() - 2);
				return;
			}
			_intervals.push_back({interval.begin, first});
			_intervals.push_back({first, second});
			_intervals.push_back({second, interval.end});
		}

		AnimationSampler::State AnimationSampler::run(DrawListBuilder &builder, int count) {
			if (_state != State::Running) return _state;
			if (!hasStarted()) start();
			const unsigned int limit = _evaluations + count;
			while (_evaluations < limit) {
				if (_nextAnchor < _anchors.size()) {
					const Anchor &anchor = _anchors[_nextAnchor];
					Sample *sample = evaluate(builder, anchor.time);
					if (!sample) return _state;
					addAnchor(sample, anchor.isLeftLimit);
					_nextAnchor++;
					continue;
				}
				if (_intervals.empty()) {
					if (encode(static_cast<int>(limit - _evaluations) * ENCODED_PER_EVALUATION)) _state = State::Finished;
					return _state;
				}
				const Interval interval = _intervals.back();
				const float seconds = interval.end->time - interval.begin->time;
				if (!_firstThird) {
					_firstThird = evaluate(builder, interval.begin->time + seconds / 3);
					if (!_firstThird) return _state;
				}
				Sample *second = evaluate(builder, interval.begin->time + seconds * 2 / 3);
				if (!second) return _state;
				_intervals.pop_back();
				refine(interval, _firstThird, second);
				_firstThird = nullptr;
			}
			return _state;
		}

		bool AnimationSampler::encode(int count) {
			CachedAnimation &result = *_result;
			if (!_comparedCount) std::sort(_samples.begin(), _samples.end(), [](const std::unique_ptr<Sample> &a, const std::unique_ptr<Sample> &b) { return a->time < b->time; });
			for (; count > 0 && _comparedCount < _samples.size(); count--) {
				compareWithPrevious(_comparedCount++);
				if (_comparedCount < _samples.size()) continue;
				result.frames.reserve(_samples.size());
				result.positions.reserve(_positionCount);
				result.colors.reserve(_colorCount);
				_encodedBytes = _samples.size() * sizeof(CachedAnimation::Frame) + (_positionCount + _colorCount) * sizeof(uint16_t);
			}
			for (; count > 0 && _writtenCount < _samples.size(); count--) {
				std::unique_ptr<Sample> &sample = _samples[_writtenCount++];
				write(*sample);
				_bytes -= getEncodedSize(*sample);
				sample.reset();
			}
			if (_writtenCount < _samples.size()) return false;
			result.maxError = result.maxError * UNMEASURED_RATIO + _rounding;
			result.partLists.shrink_to_fit();
			_samples.clear();
			return true;
		}

		void AnimationSampler::compareWithPrevious(size_t index) {
			Sample &sample = *_samples[index];
			const Sample *previous = index ? _samples[index - 1].get() : nullptr;
			sample.sharesPositions = previous && previous->partList == sample.partList && previous->positions == sample.positions;
			sample.sharesColors = previous && previous->colors == sample.colors;
			if (!sample.sharesPositions) _positionCount += sample.positions.size();
			if (!sample.sharesColors) _colorCount += sample.colors.size();
		}

		void AnimationSampler::write(Sample &sample) {
			CachedAnimation &result = *_result;
			CachedAnimation::Frame frame;
			frame.time = sample.time;
			frame.partList = sample.partList;
			frame.isHeld = sample.isHeld;
			frame.bounds = sample.bounds;
			if (sample.sharesPositions) frame.firstPosition = result.frames.back().firstPosition;
			else {
				frame.firstPosition = static_cast<uint32_t>(result.positions.size());
				const float width = sample.bounds.maxX - sample.bounds.minX, height = sample.bounds.maxY - sample.bounds.minY;
				_rounding = std::max(_rounding, std::max(width, height) / 65535);
				const float scaleX = width > 0 ? 65535 / width : 0, scaleY = height > 0 ? 65535 / height : 0;
				for (size_t i = 0; i < sample.positions.size(); i += 2) {
					result.positions.push_back(static_cast<uint16_t>(std::min((sample.positions[i] - sample.bounds.minX) * scaleX + 0.5f, 65535.f)));
					result.positions.push_back(static_cast<uint16_t>(std::min((sample.positions[i + 1] - sample.bounds.minY) * scaleY + 0.5f, 65535.f)));
				}
			}
			if (sample.sharesColors) frame.firstColor = result.frames.back().firstColor;
			else {
				frame.firstColor = static_cast<uint32_t>(result.colors.size());
				result.colors.insert(result.colors.end(), sample.colors.begin(), sample.colors.end());
			}
			result.frames.push_back(frame);
		}

		std::unique_ptr<CachedAnimation> AnimationSampler::takeResult() {
			return std::move(_result);
		}
	}
}
