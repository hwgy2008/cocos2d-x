#ifndef SPINE_PLAYBACK_TIMELINEKEYS_H_
#define SPINE_PLAYBACK_TIMELINEKEYS_H_

#include <spine/SpineInternals.h>

#include <vector>

namespace spine {
	namespace playback {

		/// The format of the curves in CurveTimeline, see CurveTimeline.cpp.
		/// A segment has one curve for all values. Its points are relative to the segment instead of times and values.
		struct CurveFormat {
			/// Where the types of the segments start
			static const int FIRST_TYPE = 1;
			static const int STEPPED = 1;
			static const int BEZIER_SIZE = 18;
		};

		inline bool isDeformTimeline(Timeline &timeline) { return &timeline.getRTTI() == &DeformTimeline::rtti; }

		/// Understands the keyframes of a curve timeline: in which segments the value never changes. Only reads.
		class TimelineKeys {
		public:
			explicit TimelineKeys(CurveTimeline &timeline);
			/// For timelines that are known to meet isUnderstood, without checking every segment.
			struct Checked {};
			TimelineKeys(CurveTimeline &timeline, Checked);

			/// Whether the data has the expected layout. If false, the functions below cannot be used.
			bool isUnderstood() const { return _isUnderstood; }
			size_t getCount() const { return _count; }
			/// Whether there is a bezier curve between the keyframe and the next one
			bool hasCurve(size_t key) const { return getType(key) > CurveFormat::STEPPED; }
			/// Where a curve starts in api::getCurves, and how many numbers it takes
			size_t getCurveStart(size_t key) const { return static_cast<size_t>(getType(key) - getStartOffset()); }
			/// How the type of a segment is stored if its curve starts at number start
			static float makeCurveType(size_t start) { return static_cast<float>(start + getStartOffset()); }
			size_t getCurveSize() const { return _curveSize; }
			/// How many numbers at the end of the curves are not used
			size_t countUnused() const { return _unused; }
			/// Passes every point of a value from the keyframe to the next one to visit(time, value), without the start and with the end.
			/// The value changes linearly between two points. A stepped segment is treated as linear too.
			template<class Visitor>
			void visitPoints(size_t key, size_t channel, const Visitor &visit) const {
				const float *from = _frames.buffer() + key * _entries, *to = from + _entries;
				if (hasCurve(key)) {
					const float *points = _curves.buffer() + getCurveStart(key);
					for (int i = 0; i < CurveFormat::BEZIER_SIZE; i += 2) visit(from[0] + points[i] * (to[0] - from[0]), from[1 + channel] + points[i + 1] * (to[1 + channel] - from[1 + channel]));
				}
				visit(to[0], to[1 + channel]);
			}
			/// From the keyframe to the next one, the value is exactly that of the keyframe at any time.
			bool isFlat(size_t key) const;
			struct NeededKey {
				size_t index;
				/// The value does not change between this keyframe and the next one. True for the last one as well.
				bool isFlat;
			};
			/// Lists the keyframes that cannot be removed in needed, whose previous content is cleared.
			/// Those between two segments that do not change, or at the end with the previous value again, can be removed without changing the result.
			void listNeeded(std::vector<NeededKey> &needed) const;

		private:
			static int getStartOffset() { return 0; }
			int getType(size_t key) const { return static_cast<int>(_curves[CurveFormat::FIRST_TYPE + key]); }
			bool hasSameValues(size_t key) const;

			CurveTimeline &_timeline;
			Vector<float> &_frames, &_curves;
			size_t _entries, _count, _curveSize, _unused = 0;
			bool _isUnderstood = true;
		};
	}
}

#endif
