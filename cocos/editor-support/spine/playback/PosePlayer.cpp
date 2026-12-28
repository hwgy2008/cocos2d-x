#include <spine/playback/PosePlayer.h>

#include <spine/playback/AnimationTimelines.h>
#include <spine/playback/PoseProbe.h>

#include <algorithm>

namespace spine {
	namespace playback {

		namespace {
			/// Applies a timeline and returns whether the properties it controls have changed.
			bool changesPose(Timeline &timeline, Skeleton &skeleton, float lastTime, float time) {
				const PoseProbe probe(timeline, skeleton);
				api::applyTimeline(timeline, skeleton, lastTime, time);
				return probe.hasChanged();
			}

			const size_t CONSTANT = static_cast<size_t>(-1);
			/// Visits all timelines of the animation in their original order. Tells the index of each among the changing ones, or CONSTANT for those
			/// that never change. Stops when visitor returns false.
			template<class Visitor>
			void visitTimelines(AnimationTimelines &timelines, Visitor visitor) {
				Vector<Timeline *> &all = timelines.getAnimation().getTimelines();
				const std::vector<Timeline *> &varying = timelines.getVarying();
				size_t next = 0;
				for (size_t i = 0; i < all.size(); i++) {
					const bool isVarying = next < varying.size() && varying[next] == all[i];
					if (!visitor(*all[i], isVarying ? next : CONSTANT)) return;
					if (isVarying) next++;
				}
			}
		}

		void PosePlayer::schedule(AnimationTimelines &timelines, float lastTime, float time, float deltaTime) {
			if (_current.isPending) _previous = _current;
			else if (_current.state) _stateApply.release();
			_current.timelines = &timelines;
			_current.state = nullptr;
			_current.lastTime = lastTime;
			_current.time = time;
			_current.deltaTime = deltaTime;
			_current.isPending = true;
		}

		bool PosePlayer::schedule(AnimationState &state, float deltaTime, const StateApply::Source &source) {
			if (!_stateApply.schedule(state, source)) return false;
			_current = Moment();
			_current.state = &state;
			_current.deltaTime = deltaTime;
			_current.isPending = true;
			return true;
		}

		bool PosePlayer::isSettledFor(const Moment &moment) const {
			// Before 0 seconds the setup pose is shown, where timelines that never change have another value.
			return moment.timelines && _settled == moment.timelines && _settledVersion == moment.timelines->getVersion() && moment.time >= 0;
		}

		void PosePlayer::run(Skeleton &skeleton, Moment &moment) {
			if (moment.state) {
				_stateApply.run(*moment.state, skeleton);
				_settled = nullptr;
				_cursors.distrust();
			} else
				runTimelines(skeleton, moment);
			skeleton.update(moment.deltaTime);
			moment.isPending = false;
		}

		void PosePlayer::compareContents(Skeleton &skeleton, const Moment &moment) {
			_mayHaveChanged = false;
			AnimationTimelines &timelines = *moment.timelines;
			if (_settled != &timelines || _settledVersion != timelines.getVersion() || _settledChecksum != timelines.computeChecksum()) {
				distrust();
				return;
			}
			_cursors.keepBonesOnly(timelines);
			for (Timeline *timeline : timelines.getConstantAttachments()) api::applyTimeline(*timeline, skeleton, moment.lastTime, moment.time);
		}

		void PosePlayer::runTimelines(Skeleton &skeleton, const Moment &moment) {
			AnimationTimelines &timelines = *moment.timelines;
			if (_mayHaveChanged) compareContents(skeleton, moment);
			if (!isSettledFor(moment)) {
				// From the beginning: applies all of them once in their original order and records which ones have changed the skeleton.
				_unsettled.clear();
				_cursors.begin(timelines);
				visitTimelines(timelines, [&](Timeline &timeline, size_t index) {
					if (index != CONSTANT) _cursors.applyOne(timelines, index, skeleton, moment.lastTime, moment.time);
					else if (changesPose(timeline, skeleton, moment.lastTime, moment.time)) _unsettled.push_back(&timeline);
					return true;
				});
				_cursors.end();
				_settled = moment.time >= 0 ? &timelines : nullptr;
				_settledVersion = timelines.getVersion();
				_settledChecksum = timelines.computeChecksum();
				return;
			}
			if (_unsettled.size()) {
				const auto end = std::remove_if(_unsettled.begin(), _unsettled.end(), [&](Timeline *timeline) { return !changesPose(*timeline, skeleton, moment.lastTime, moment.time); });
				if (end != _unsettled.end()) {
					_unsettled.erase(end, _unsettled.end());
					if (_unsettled.size() * 4 < _unsettled.capacity()) _unsettled.shrink_to_fit();
					// At the moment it settles, the content must still be what the checksum was computed from. Otherwise comparing the checksum later
					// would mean nothing.
					if (timelines.computeChecksum() != _settledChecksum) distrust();
				}
			}
			_cursors.apply(timelines, skeleton, moment.lastTime, moment.time);
		}

		void PosePlayer::apply(Skeleton &skeleton) {
			if (_current.isPending) run(skeleton, _current);
		}

		void PosePlayer::applyState(Skeleton &skeleton) {
			if (_current.isPending && _current.state) run(skeleton, _current);
		}

		void PosePlayer::applyPrevious(Skeleton &skeleton) {
			if (_previous.isPending) run(skeleton, _previous);
		}

		bool PosePlayer::dropPrevious(Skeleton &skeleton) {
			if (!_previous.isPending) return false;
			AnimationTimelines &timelines = *_previous.timelines;
			if (timelines.getTurning().size()) _cursors.begin(timelines);
			for (uint32_t index : timelines.getTurning()) _cursors.applyOne(timelines, index, skeleton, _previous.lastTime, _previous.time);
			_current.deltaTime += _previous.deltaTime;
			_previous.isPending = false;
			return true;
		}

		bool PosePlayer::getMoment(Animation *&animation, float &time) const {
			if (!_current.timelines) return false;
			animation = &_current.timelines->getAnimation();
			time = _current.time;
			return true;
		}

		void PosePlayer::disturb() {
			_current = _previous = Moment();
			_settled = nullptr;
			_cursors.distrust();
		}

		void PosePlayer::forget() {
			_current = _previous = Moment();
			_settled = nullptr;
			_cursors.release();
			std::vector<Timeline *>().swap(_unsettled);
		}

		Timeline *PosePlayer::findChanged(Skeleton &skeleton) const {
			Timeline *changed = nullptr;
			if (!isSettled()) return changed;
			visitTimelines(*_current.timelines, [&](Timeline &timeline, size_t index) {
				const bool isSkipped = index == CONSTANT ? std::find(_unsettled.begin(), _unsettled.end(), &timeline) == _unsettled.end() : _cursors.isSkipped(*_current.timelines, index, _current.time);
				if (isSkipped && changesPose(timeline, skeleton, _current.lastTime, _current.time)) changed = &timeline;
				return !changed;
			});
			return changed;
		}
	}
}
