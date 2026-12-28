#include <spine/playback/StateApply.h>

#include <spine/playback/AnimationTimelines.h>

namespace spine {
	namespace playback {

		namespace {
			/// Whether the timeline has an event after lastTime and up to time. Returns true if it is not certain.
			bool mayFireEvents(Animation &events, float lastTime, float time) {
				Vector<Timeline *> &timelines = events.getTimelines();
				if (!timelines.size()) return false;
				if (time < lastTime) return true;
				for (size_t i = 0; i < timelines.size(); i++) {
					Vector<float> &frames = api::getFrames(*timelines[i]);
					for (size_t k = 0; k < frames.size(); k++)
						if (frames[k] > lastTime && frames[k] <= time) return true;
				}
				return false;
			}
		}

		bool StateApply::record(TrackEntry &first, bool isBase, const Source &source) {
			for (TrackEntry *track = &first; track; track = track->getMixingFrom()) {
				if (!api::wasApplied(*track)) return false;
				// TrackEntry::isNextReady depends on the time it was applied last.
				if (track->getNext() && (track->getTrackTime() >= track->getNext()->getDelay()) != (api::getTrackLast(*track) >= track->getNext()->getDelay())) return false;
				const float lastTime = track->getAnimationLast(), time = track->getAnimationTime();
				Animation *events = source.timelines.findEvents(source.data, *track->getAnimation(), source.mayHaveChanged);
				if (!events || api::mayComplete(*track, lastTime, time) || mayFireEvents(*events, lastTime, time)) return false;
				Vector<float> &directions = api::getRotationDirections(*track);
				const bool isWhole = isBase && track == &first && track->getAlpha() == 1 && !track->getMixingFrom();
				const bool usesDirections = !isWhole && (isBase || track->getMixBlend() != MixBlend_Add);
				// Still empty although it is needed, so it is used for the first time. If resetRotationDirections is called while this is put off, it
				// is empty before and after, which cannot be noticed.
				if (usesDirections && !directions.size()) return false;
				_records.push_back({track, api::TrackSettings(*track), _directions.size(), directions.size()});
				_directions.insert(_directions.end(), directions.buffer(), directions.buffer() + directions.size());
			}
			return true;
		}

		bool StateApply::schedule(AnimationState &state, const Source &source) {
			_records.clear();
			_directions.clear();
			Vector<TrackEntry *> &tracks = state.getTracks();
			for (size_t i = 0; i < tracks.size(); i++)
				if (tracks[i] && !(tracks[i]->getDelay() > 0) && !record(*tracks[i], i == 0, source)) return false;
			return true;
		}

		void StateApply::run(AnimationState &state, Skeleton &skeleton) {
			std::vector<std::pair<const Record *, api::TrackSettings>> changed;
			for (const Record &record : _records) {
				const api::TrackSettings current(*record.track);
				if (current == record.settings) continue;
				record.settings.replace(current, *record.track);
				changed.push_back(std::make_pair(&record, current));
			}
			std::vector<TrackEntry *> reset;
			for (const Record &record : _records) {
				Vector<float> &directions = api::getRotationDirections(*record.track);
				if (!record.directionCount || directions.size()) continue;
				for (size_t i = 0; i < record.directionCount; i++) directions.add(_directions[record.firstDirection + i]);
				reset.push_back(record.track);
			}

			api::applySilently(state, skeleton);

			for (const auto &item : changed) item.second.replace(item.first->settings, *item.first->track);
			for (TrackEntry *track : reset) track->resetRotationDirections();
		}

		void StateApply::release() {
			std::vector<Record>().swap(_records);
			std::vector<float>().swap(_directions);
		}
	}
}
