#include <spine/playback/TimelineSegments.h>

#include <spine/PrivateMember.h>
#include <spine/playback/TimelineKeys.h>

#include <cstdint>
#include <cstring>
#include <limits>

namespace spine {
	namespace playback {

		namespace {
			bool isSorted(Vector<float> &frames, size_t entries) {
				for (size_t i = entries; i < frames.size(); i += entries)
					if (!(frames[i - entries] <= frames[i])) return false;
				return true;
			}
		}

		// Most members of timelines and bones are not public, or their getters cannot be inlined. They are accessed directly here with the same
		// formulas as in the apply methods of spine-cpp.
		// Just the blend modes that are not needed are missing: when track 0 plays an animation alone, alpha is 1 and the blend mode is
		// MixBlend_First.
		namespace {
			SPINE_DEFINE_EXPOSE;
			SPINE_EXPOSE(BoneRotation, Bone, _rotation, float);
			SPINE_EXPOSE(BoneX, Bone, _x, float);
			SPINE_EXPOSE(BoneY, Bone, _y, float);
			SPINE_EXPOSE(BoneScaleX, Bone, _scaleX, float);
			SPINE_EXPOSE(BoneScaleY, Bone, _scaleY, float);
			SPINE_EXPOSE(BoneShearX, Bone, _shearX, float);
			SPINE_EXPOSE(BoneShearY, Bone, _shearY, float);
			SPINE_EXPOSE(BoneActive, Bone, _active, bool);
			SPINE_EXPOSE(SetupRotation, BoneData, _rotation, float);
			SPINE_EXPOSE(SetupX, BoneData, _x, float);
			SPINE_EXPOSE(SetupY, BoneData, _y, float);
			SPINE_EXPOSE(SetupScaleX, BoneData, _scaleX, float);
			SPINE_EXPOSE(SetupScaleY, BoneData, _scaleY, float);
			SPINE_EXPOSE(SetupShearX, BoneData, _shearX, float);
			SPINE_EXPOSE(SetupShearY, BoneData, _shearY, float);
			SPINE_EXPOSE(RotateFrames, RotateTimeline, _frames, Vector<float>);
			SPINE_EXPOSE(TranslateFrames, TranslateTimeline, _frames, Vector<float>);
			SPINE_EXPOSE(ColorFrames, ColorTimeline, _frames, Vector<float>);
			SPINE_EXPOSE(TwoColorFrames, TwoColorTimeline, _frames, Vector<float>);
			SPINE_EXPOSE(Curves, CurveTimeline, _curves, Vector<float>);

			/// The same as CurveTimeline::getCurvePercent, but here it can be inlined. For the format see CurveTimeline.cpp.
			float getCurvePercent(CurveTimeline &timeline, size_t segment, float percent) {
				percent = percent < 0 ? 0 : percent > 1 ? 1 : percent;
				const float *curves = (timeline.*get(Curves())).buffer();
				const float type = curves[CurveFormat::FIRST_TYPE + segment];
				if (type == 0) return percent;
				if (type == CurveFormat::STEPPED) return 0;
				// A curve is a line from (0, 0) through nine points to (1, 1).
				const float *points = curves + static_cast<size_t>(type);
				float previousX = 0, previousY = 0;
				for (int i = 0; i < CurveFormat::BEZIER_SIZE; i += 2) {
					const float x = points[i], y = points[i + 1];
					if (x >= percent) return previousY + (y - previousY) * (percent - previousX) / (x - previousX);
					previousX = x;
					previousY = y;
				}
				return previousY + (1 - previousY) * (percent - previousX) / (1 - previousX);
			}

			/// Takes the keyframe directly without looking up its type.
			Vector<float> &getSegmentFrames(Timeline &timeline, SegmentKind kind) {
				switch (kind) {
					case SegmentKind::Rotate: return static_cast<RotateTimeline &>(timeline).*get(RotateFrames());
					case SegmentKind::Translate:
					case SegmentKind::Scale:
					case SegmentKind::Shear: return static_cast<TranslateTimeline &>(timeline).*get(TranslateFrames());
					case SegmentKind::Color: return static_cast<ColorTimeline &>(timeline).*get(ColorFrames());
					case SegmentKind::TwoColor: return static_cast<TwoColorTimeline &>(timeline).*get(TwoColorFrames());
					default: return api::getFrames(timeline);
				}
			}

			/// The values of both keyframes are exactly the same and stay so after interpolation, see TimelineKeys. The curve only decides about the
			/// progress, which has no effect if both ends are the same.
			bool hasSameValues(const float *a, const float *b, size_t count) {
				for (size_t i = 0; i < count; i++) {
					uint32_t x, y;
					std::memcpy(&x, a + i, sizeof(x));
					std::memcpy(&y, b + i, sizeof(y));
					// 0x7F800000 is the exponent of infinite values and nan, 0x80000000 is -0.
					if (x != y || (x & 0x7F800000) == 0x7F800000 || x == 0x80000000) return false;
				}
				return true;
			}

			/// How much of the way between two keyframes is done. frame points to the later one.
			float getPercent(CurveTimeline &timeline, const float *frame, size_t entries, size_t segment, float time) {
				const float frameTime = frame[0];
				return getCurvePercent(timeline, segment - 1, 1 - (time - frameTime) / (frame[-static_cast<ptrdiff_t>(entries)] - frameTime));
			}

			void applyRotate(RotateTimeline &timeline, const BoneData &setup, Bone &bone, size_t segment, float time) {
				Vector<float> &frames = timeline.*get(RotateFrames());
				const float base = setup.*get(SetupRotation());
				float &rotation = bone.*get(BoneRotation());
				if (segment == 0) {
					float r = base - rotation;
					rotation += (r - (16384 - (int) (16384.499999999996 - r / 360)) * 360);
					return;
				}
				if (segment * 2 == frames.size()) {
					float r = frames[frames.size() - 1];
					r += base - rotation;
					r -= (16384 - (int) (16384.499999999996 - r / 360)) * 360;
					rotation += r;
					return;
				}
				const float *frame = frames.buffer() + segment * 2;
				const float previous = frame[-1];
				const float percent = getPercent(timeline, frame, 2, segment, time);
				float r = frame[1] - previous;
				r = previous + (r - (16384 - (int) (16384.499999999996 - r / 360)) * 360) * percent;
				r += base - rotation;
				rotation += (r - (16384 - (int) (16384.499999999996 - r / 360)) * 360);
			}

			/// Gets both values of a translation, scale or shear. segment must not be 0.
			void readPair(TranslateTimeline &timeline, size_t segment, float time, float &x, float &y) {
				Vector<float> &frames = timeline.*get(TranslateFrames());
				const float *frame = frames.buffer() + segment * 3;
				x = frame[-2];
				y = frame[-1];
				if (segment * 3 == frames.size()) return;
				const float percent = getPercent(timeline, frame, 3, segment, time);
				x += (frame[1] - x) * percent;
				y += (frame[2] - y) * percent;
			}

			/// Translation and shear: the value is added to the setup pose.
			void applyOffset(TranslateTimeline &timeline, float setupX, float setupY, float &x, float &y, size_t segment, float time) {
				if (segment == 0) {
					x += (setupX - x);
					y += (setupY - y);
					return;
				}
				float offsetX, offsetY;
				readPair(timeline, segment, time, offsetX, offsetY);
				x += (setupX + offsetX - x);
				y += (setupY + offsetY - y);
			}

			void applyScale(TranslateTimeline &timeline, const BoneData &setup, Bone &bone, size_t segment, float time) {
				const float setupX = setup.*get(SetupScaleX()), setupY = setup.*get(SetupScaleY());
				float &scaleX = bone.*get(BoneScaleX()), &scaleY = bone.*get(BoneScaleY());
				if (segment == 0) {
					scaleX += (setupX - scaleX);
					scaleY += (setupY - scaleY);
					return;
				}
				Vector<float> &frames = timeline.*get(TranslateFrames());
				const float *frame = frames.buffer() + segment * 3;
				const float x = frame[-2], y = frame[-1];
				if (segment * 3 == frames.size()) {
					scaleX = x * setupX;
					scaleY = y * setupY;
					return;
				}
				const float percent = getPercent(timeline, frame, 3, segment, time);
				scaleX = (x + (frame[1] - x) * percent) * setupX;
				scaleY = (y + (frame[2] - y) * percent) * setupY;
			}

			/// Gets the values of a color. segment must not be 0.
			template<size_t COUNT>
			void readColors(CurveTimeline &timeline, Vector<float> &frames, size_t segment, float time, float (&values)[COUNT]) {
				const size_t entries = COUNT + 1;
				const float *frame = frames.buffer() + segment * entries;
				for (size_t i = 0; i < COUNT; i++) values[i] = frame[static_cast<ptrdiff_t>(i) - static_cast<ptrdiff_t>(COUNT)];
				if (segment * entries == frames.size()) return;
				const float percent = getPercent(timeline, frame, entries, segment, time);
				for (size_t i = 0; i < COUNT; i++) values[i] += (frame[i + 1] - values[i]) * percent;
			}

			void applyDeform(DeformTimeline &timeline, Slot &slot, size_t segment, float time) {
				Attachment *shown = slot.getAttachment();
				if (!shown || !shown->getRTTI().instanceOf(VertexAttachment::rtti) || static_cast<VertexAttachment *>(shown)->getDeformAttachment() != timeline.getAttachment()) return;
				Vector<float> &deform = slot.getDeform();
				if (segment == 0) {
					deform.clear();
					return;
				}
				Vector<Vector<float>> &vertices = timeline.getVertices();
				const size_t count = vertices[0].size();
				deform.setSize(count, 0);
				float *values = deform.buffer();
				const float *previous = vertices[segment - 1].buffer();
				if (segment == vertices.size()) {
					std::memcpy(values, previous, count * sizeof(float));
					return;
				}
				const float percent = getPercent(timeline, timeline.getFrames().buffer() + segment, 1, segment, time);
				const float *next = vertices[segment].buffer();
				for (size_t i = 0; i < count; i++) {
					const float from = previous[i];
					values[i] = from + (next[i] - from) * percent;
				}
			}

			SegmentKind getKind(const RTTI *type) {
				if (type == &RotateTimeline::rtti) return SegmentKind::Rotate;
				if (type == &TranslateTimeline::rtti) return SegmentKind::Translate;
				if (type == &ScaleTimeline::rtti) return SegmentKind::Scale;
				if (type == &ShearTimeline::rtti) return SegmentKind::Shear;
				if (type == &ColorTimeline::rtti) return SegmentKind::Color;
				if (type == &TwoColorTimeline::rtti) return SegmentKind::TwoColor;
				if (type == &DeformTimeline::rtti) return SegmentKind::Deform;
				if (type == &DrawOrderTimeline::rtti) return SegmentKind::DrawOrder;
				if (type == &AttachmentTimeline::rtti) return SegmentKind::Skippable;
				return SegmentKind::Opaque;
			}
		}

		SegmentTarget getSegmentTarget(Timeline &timeline, SkeletonData &data, bool isAlone) {
			SegmentTarget target;
			const SegmentKind kind = getKind(&timeline.getRTTI());
			if (kind == SegmentKind::Opaque) return target;
			Vector<float> &frames = api::getFrames(timeline);
			const size_t entries = api::getFrameEntries(timeline);
			if (!frames.size() || entries > 255 || frames.size() % entries || !isSorted(frames, entries)) return target;
			if (!isAlone) return target;
			if (kind != SegmentKind::DrawOrder) {
				PropertyId properties[api::MAX_PROPERTIES];
				if (!api::getProperties(timeline, properties)) return target;
				if (timeline.getRTTI().instanceOf(CurveTimeline::rtti)) {
					if (!TimelineKeys(static_cast<CurveTimeline &>(timeline)).isUnderstood()) return target;
				} else if (&timeline.getRTTI() != &AttachmentTimeline::rtti)
					return target;
				size_t index = static_cast<size_t>(properties[0] & 0xffffffff);
				if (kind == SegmentKind::Deform) index = static_cast<DeformTimeline &>(timeline).getSlotIndex();
				if (index > 0xffff) return target;
				target.index = static_cast<uint16_t>(index);
				if (properties[0] >> 32 < Property_Rgb && index < data.getBones().size()) target.bone = data.getBones()[index];
			}
			target.entries = static_cast<uint8_t>(entries);
			target.kind = kind;
			return target;
		}

		size_t findSegment(Timeline &timeline, const SegmentTarget &target, float time, size_t hint, float &begin, float &end) {
			Vector<float> &frames = getSegmentFrames(timeline, target.kind);
			const size_t entries = target.entries;
			const float *times = frames.buffer();
			const size_t count = frames.size() / entries;
			const float FOREVER = std::numeric_limits<float>::infinity();
			if (time < times[0]) {
				begin = -FOREVER;
				end = times[0];
				return 0;
			}
			if (time >= times[(count - 1) * entries]) {
				begin = times[(count - 1) * entries];
				end = FOREVER;
				return count;
			}
			// Keyframe low is not later than time, keyframe high is later.
			size_t low = 0, high = count - 1;
			if (hint > 0 && hint + 1 < count && times[hint * entries] <= time) {
				low = hint;
				if (time < times[(hint + 1) * entries]) high = hint + 1;
			}
			while (high - low > 1) {
				const size_t middle = (low + high) / 2;
				if (times[middle * entries] <= time) low = middle;
				else high = middle;
			}
			begin = times[low * entries];
			end = times[high * entries];
			return high;
		}

		bool isFlatSegment(Timeline &timeline, const SegmentTarget &target, size_t segment) {
			if (target.kind >= SegmentKind::Rotate && target.kind <= SegmentKind::TwoColor) {
				Vector<float> &frames = getSegmentFrames(timeline, target.kind);
				const size_t entries = target.entries;
				if (segment == 0 || segment * entries == frames.size()) return true;
				const float *next = frames.buffer() + segment * entries;
				return hasSameValues(next - entries + 1, next + 1, entries - 1);
			}
			if (target.kind == SegmentKind::DrawOrder || segment == 0 || segment * target.entries == api::getFrames(timeline).size()) return true;
			if (!timeline.getRTTI().instanceOf(CurveTimeline::rtti)) return true;
			return TimelineKeys(static_cast<CurveTimeline &>(timeline), TimelineKeys::Checked()).isFlat(segment - 1);
		}

		void applySegment(Timeline &timeline, const SegmentTarget &target, Skeleton &skeleton, size_t segment, float lastTime, float time) {
			if (target.bone) {
				Bone &bone = *skeleton.getBones()[target.index];
				if (!(bone.*get(BoneActive()))) return;
				const BoneData &setup = *target.bone;
				switch (target.kind) {
					case SegmentKind::Rotate:
						applyRotate(static_cast<RotateTimeline &>(timeline), setup, bone, segment, time);
						return;
					case SegmentKind::Translate:
						applyOffset(static_cast<TranslateTimeline &>(timeline), setup.*get(SetupX()), setup.*get(SetupY()), bone.*get(BoneX()), bone.*get(BoneY()), segment, time);
						return;
					case SegmentKind::Scale:
						applyScale(static_cast<TranslateTimeline &>(timeline), setup, bone, segment, time);
						return;
					case SegmentKind::Shear:
						applyOffset(static_cast<TranslateTimeline &>(timeline), setup.*get(SetupShearX()), setup.*get(SetupShearY()), bone.*get(BoneShearX()), bone.*get(BoneShearY()), segment, time);
						return;
					default:
						break;
				}
			} else if (segment > 0 || target.kind == SegmentKind::Deform) {
				Slot *slot = target.kind == SegmentKind::DrawOrder ? nullptr : skeleton.getSlots()[target.index];
				if (slot && !slot->getBone().isActive()) return;
				switch (target.kind) {
					case SegmentKind::Color: {
						ColorTimeline &colors = static_cast<ColorTimeline &>(timeline);
						float values[4];
						readColors(colors, colors.*get(ColorFrames()), segment, time, values);
						slot->getColor().set(values[0], values[1], values[2], values[3]);
						return;
					}
					case SegmentKind::TwoColor: {
						TwoColorTimeline &colors = static_cast<TwoColorTimeline &>(timeline);
						float values[7];
						readColors(colors, colors.*get(TwoColorFrames()), segment, time, values);
						slot->getColor().set(values[0], values[1], values[2], values[3]);
						slot->getDarkColor().set(values[4], values[5], values[6], 1);
						return;
					}
					case SegmentKind::Deform:
						applyDeform(static_cast<DeformTimeline &>(timeline), *slot, segment, time);
						return;
					default:
						break;
				}
			}
			api::applyTimeline(timeline, skeleton, lastTime, time);
		}
	}
}
