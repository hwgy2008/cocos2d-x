#include <spine/playback/TimelineCursors.h>

#include <spine/playback/AnimationTimelines.h>
#include <spine/playback/PoseProbe.h>
#include <spine/playback/TimelineSegments.h>

#include <limits>

namespace spine {
	namespace playback {

		void TimelineCursors::begin(const AnimationTimelines &timelines) {
			if (_version == timelines.getVersion()) return;
			_version = timelines.getVersion();
			const float FOREVER = std::numeric_limits<float>::infinity();
			_cursors.assign(timelines.getVarying().size(), Cursor{FOREVER, -FOREVER, 0, 0, 0});
		}

		void TimelineCursors::release() {
			std::vector<Cursor>().swap(_cursors);
			_version = 0;
		}

		void TimelineCursors::keepBonesOnly(const AnimationTimelines &timelines) {
			if (_version != timelines.getVersion()) return;
			for (size_t i = 0; i < _cursors.size(); i++)
				if (!timelines.getTargets()[i].bone) _cursors[i].isSettled = false;
		}

		bool TimelineCursors::isSkipped(const AnimationTimelines &timelines, size_t index, float time) const {
			if (!_isTrusted || _version != timelines.getVersion() || timelines.getTargets()[index].kind == SegmentKind::Opaque) return false;
			const Cursor &cursor = _cursors[index];
			return cursor.isSettled && time >= cursor.begin && time < cursor.end;
		}

		void TimelineCursors::apply(AnimationTimelines &timelines, Skeleton &skeleton, float lastTime, float time) {
			begin(timelines);
			const std::vector<Timeline *> &varying = timelines.getVarying();
			const std::vector<SegmentTarget> &targets = timelines.getTargets();
			for (size_t i = 0; i < varying.size(); i++) {
				if (targets[i].kind == SegmentKind::Opaque) api::applyTimeline(*varying[i], skeleton, lastTime, time);
				else step(_cursors[i], *varying[i], targets[i], skeleton, lastTime, time);
			}
			end();
		}

		void TimelineCursors::applyOne(AnimationTimelines &timelines, size_t index, Skeleton &skeleton, float lastTime, float time) {
			Timeline &timeline = *timelines.getVarying()[index];
			const SegmentTarget &target = timelines.getTargets()[index];
			if (target.kind == SegmentKind::Opaque) api::applyTimeline(timeline, skeleton, lastTime, time);
			else step(_cursors[index], timeline, target, skeleton, lastTime, time);
		}

		void TimelineCursors::step(Cursor &cursor, Timeline &timeline, const SegmentTarget &target, Skeleton &skeleton, float lastTime, float time) {
			if (time >= cursor.begin && time < cursor.end) {
				if (cursor.isSettled && _isTrusted) {
					if (target.kind != SegmentKind::Deform) return;
					// If the slot changed its attachment, the deformation was cleared and has to be written again.
					const size_t written = cursor.segment ? static_cast<DeformTimeline &>(timeline).getVertices()[0].size() : 0;
					if (skeleton.getSlots()[target.index]->getDeform().size() == written) return;
				}
			} else {
				float begin, end;
				const size_t segment = findSegment(timeline, target, time, cursor.segment, begin, end);
				cursor.begin = begin;
				cursor.end = end;
				cursor.segment = static_cast<uint32_t>(segment);
				cursor.isFlat = isFlatSegment(timeline, target, segment);
				cursor.isSettled = false;
			}

			// If others change the skeleton in every frame, nothing can be skipped, so it is not worth to check whether it has settled.
			if (!cursor.isFlat || !_isTrusted) {
				cursor.isSettled = false;
				applySegment(timeline, target, skeleton, cursor.segment, lastTime, time);
				return;
			}
			bool isWrittenAtOnce = target.kind == SegmentKind::DrawOrder;
			isWrittenAtOnce = isWrittenAtOnce || target.kind == SegmentKind::Deform;
			if (isWrittenAtOnce) {
				// The value does not depend on the previous one, so writing it once is enough.
				applySegment(timeline, target, skeleton, cursor.segment, lastTime, time);
				cursor.isSettled = true;
				return;
			}
			// All others start from the previous value and may need several runs until the last bits settle, so they are applied until nothing
			// changes.
			PoseProbe probe(timeline, skeleton);
			applySegment(timeline, target, skeleton, cursor.segment, lastTime, time);
			cursor.isSettled = !probe.hasChanged();
		}
	}
}
