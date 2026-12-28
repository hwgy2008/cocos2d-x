#include <spine/playback/TimelineKeys.h>

#include <cmath>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			/// Whether interpolating between two equal values always gives exactly that value. Between two -0 the result is 0, between two infinite
			/// values it is not a number.
			bool staysSame(const float *a, const float *b, size_t count) {
				if (std::memcmp(a, b, count * sizeof(float))) return false;
				for (size_t i = 0; i < count; i++)
					if (!std::isfinite(a[i]) || (a[i] == 0 && std::signbit(a[i]))) return false;
				return true;
			}
		}

		TimelineKeys::TimelineKeys(CurveTimeline &timeline, Checked)
			: _timeline(timeline), _frames(api::getFrames(timeline)), _curves(api::getCurves(timeline)), _entries(api::getFrameEntries(timeline)), _count(timeline.getFrameCount()) {
			const size_t channels = 1;
			_curveSize = channels * CurveFormat::BEZIER_SIZE;
		}

		TimelineKeys::TimelineKeys(CurveTimeline &timeline) : TimelineKeys(timeline, Checked()) {
			const size_t typed = _count - 1;
			size_t expected = CurveFormat::FIRST_TYPE + typed;
			_isUnderstood = _count > 0 && _frames.size() == _count * _entries && _curves.size() >= expected;
			for (size_t key = 0; key < typed && _isUnderstood; key++) {
				if (!hasCurve(key)) continue;
				_isUnderstood = getCurveStart(key) == expected && expected + _curveSize <= _curves.size();
				expected += _curveSize;
			}
			if (_isUnderstood) _unused = _curves.size() - expected;
		}

		bool TimelineKeys::hasSameValues(size_t key) const {
			if (!isDeformTimeline(_timeline)) return staysSame(_frames.buffer() + key * _entries + 1, _frames.buffer() + (key + 1) * _entries + 1, _entries - 1);
			Vector<Vector<float>> &vertices = static_cast<DeformTimeline &>(_timeline).getVertices();
			Vector<float> &a = vertices[key], &b = vertices[key + 1];
			return a.size() == b.size() && staysSame(a.buffer(), b.buffer(), a.size());
		}

		void TimelineKeys::listNeeded(std::vector<NeededKey> &needed) const {
			needed.clear();
			bool endsFlat = false;
			for (size_t i = 0; i < _count; i++) {
				const bool startsFlat = i + 1 == _count || isFlat(i);
				if (!endsFlat || !startsFlat) needed.push_back({i, startsFlat});
				endsFlat = startsFlat;
			}
		}

		bool TimelineKeys::isFlat(size_t key) const {
			if (!hasSameValues(key)) return false;
			// The curve only decides about the progress, which has no effect if both ends are the same.
			return true;
		}
	}
}
