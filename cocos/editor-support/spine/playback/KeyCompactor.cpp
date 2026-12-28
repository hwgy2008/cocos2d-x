#include <spine/playback/KeyCompactor.h>

#include <spine/playback/TimelineKeys.h>

#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			/// Swaps the content of two arrays without copying elements. Vector can neither move nor swap, so the bytes are exchanged. It moves its
			/// elements like that itself when it grows.
			template<class T>
			void swapContents(Vector<T> &a, Vector<T> &b) {
				char bytes[sizeof(Vector<T>)];
				std::memcpy(bytes, static_cast<void *>(&a), sizeof(bytes));
				std::memcpy(static_cast<void *>(&a), static_cast<void *>(&b), sizeof(bytes));
				std::memcpy(static_cast<void *>(&b), bytes, sizeof(bytes));
			}

			size_t countBytes(CurveTimeline &timeline) {
				size_t bytes = (api::getFrames(timeline).getCapacity() + api::getCurves(timeline).getCapacity()) * sizeof(float);
				if (!isDeformTimeline(timeline)) return bytes;
				Vector<Vector<float>> &vertices = static_cast<DeformTimeline &>(timeline).getVertices();
				bytes += vertices.getCapacity() * sizeof(Vector<float>);
				for (size_t i = 0; i < vertices.size(); i++) bytes += vertices[i].getCapacity() * sizeof(float);
				return bytes;
			}

			/// kept is only passed to use its memory again, a skeleton data can have tens of thousands of timelines.
			void compact(CurveTimeline &timeline, std::vector<TimelineKeys::NeededKey> &kept, CompactionResult &result) {
				const TimelineKeys keys(timeline);
				if (!keys.isUnderstood()) return;
				result.bytesUnused += keys.countUnused() * sizeof(float);
				const size_t count = keys.getCount(), entries = api::getFrameEntries(timeline), curveSize = keys.getCurveSize();
				Vector<float> &frames = api::getFrames(timeline), &curves = api::getCurves(timeline);

				keys.listNeeded(kept);
				size_t curved = 0;
				for (const TimelineKeys::NeededKey &key : kept) curved += !key.isFlat && keys.hasCurve(key.index);
				// The last keyframe has no type, but there is an additional number for the count at the start. So it is still one per keyframe.
				const size_t size = kept.size() + curved * curveSize;
				if (kept.size() == count && size == curves.size()) return;

				// The capacity is exactly what is needed. Vector does not give memory back when it shrinks, so this is not done in place.
				Vector<float> newFrames, newCurves;
				newFrames.ensureCapacity(kept.size() * entries);
				newCurves.ensureCapacity(size);
				newCurves.add(static_cast<float>(kept.size() - 1));
				size_t curveStart = kept.size();
				for (const TimelineKeys::NeededKey &key : kept) {
					for (size_t k = 0; k < entries; k++) newFrames.add(frames[key.index * entries + k]);
					if (&key == &kept.back()) continue;
					if (key.isFlat) newCurves.add(static_cast<float>(CurveFormat::STEPPED));
					else if (keys.hasCurve(key.index)) {
						newCurves.add(TimelineKeys::makeCurveType(curveStart));
						curveStart += curveSize;
					} else
						newCurves.add(curves[CurveFormat::FIRST_TYPE + key.index]);
				}
				for (const TimelineKeys::NeededKey &key : kept) {
					if (key.isFlat || !keys.hasCurve(key.index)) continue;
					for (size_t k = 0; k < curveSize; k++) newCurves.add(curves[keys.getCurveStart(key.index) + k]);
				}

				if (isDeformTimeline(timeline) && kept.size() < count) {
					Vector<Vector<float>> &vertices = static_cast<DeformTimeline &>(timeline).getVertices();
					Vector<Vector<float>> newVertices;
					newVertices.ensureCapacity(kept.size());
					newVertices.setSize(kept.size(), Vector<float>());
					for (size_t i = 0; i < kept.size(); i++) swapContents(newVertices[i], vertices[kept[i].index]);
					swapContents(vertices, newVertices);
				}
				// The previous content is in these local variables now and released with them.
				swapContents(frames, newFrames);
				swapContents(curves, newCurves);
			}
		}

		CompactionResult compactKeys(SkeletonData &data) {
			CompactionResult result;
			std::vector<TimelineKeys::NeededKey> kept;
			Vector<Animation *> &animations = data.getAnimations();
			for (size_t i = 0; i < animations.size(); i++) {
				Vector<Timeline *> &timelines = animations[i]->getTimelines();
				for (size_t k = 0; k < timelines.size(); k++) {
					if (!timelines[k]->getRTTI().instanceOf(CurveTimeline::rtti)) continue;
					CurveTimeline &timeline = static_cast<CurveTimeline &>(*timelines[k]);
					result.bytesBefore += countBytes(timeline);
					result.keysBefore += timeline.getFrameCount();
					compact(timeline, kept, result);
					result.bytesAfter += countBytes(timeline);
					result.keysAfter += timeline.getFrameCount();
				}
			}
			return result;
		}
	}
}
