/******************************************************************************
 * Spine Runtimes License Agreement
 * Last updated April 5, 2025. Replaces all prior versions.
 *
 * Copyright (c) 2013-2025, Esoteric Software LLC
 *
 * Integration of the Spine Runtimes into software or otherwise creating
 * derivative works of the Spine Runtimes is permitted under the terms and
 * conditions of Section 2 of the Spine Editor License Agreement:
 * http://esotericsoftware.com/spine-editor-license
 *
 * Otherwise, it is permitted to integrate the Spine Runtimes into software
 * or otherwise create derivative works of the Spine Runtimes (collectively,
 * "Products"), provided that each user of the Products must obtain their own
 * Spine Editor license and redistribution of the Products in any form must
 * include this license and copyright notice.
 *
 * THE SPINE RUNTIMES ARE PROVIDED BY ESOTERIC SOFTWARE LLC "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL ESOTERIC SOFTWARE LLC BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES,
 * BUSINESS INTERRUPTION, OR LOSS OF USE, DATA, OR PROFITS) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THE SPINE RUNTIMES, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *****************************************************************************/

#include <algorithm>
#include <spine/Extension.h>
#include <spine/SkeletonAnimation.h>
#include <spine/playback/AnimationTimelines.h>
#include <spine/spine-cocos2dx.h>

USING_NS_CC;
using std::max;
using std::min;
using std::vector;

namespace spine {

	typedef struct _TrackEntryListeners {
		StartListener startListener;
		InterruptListener interruptListener;
		EndListener endListener;
		DisposeListener disposeListener;
		CompleteListener completeListener;
		EventListener eventListener;
	} _TrackEntryListeners;

	namespace {
		/// Listeners often replace or remove themselves. It is copied before the call, so that what it has captured is not destroyed while it runs.
		template<class Listener, class... Arguments>
		void callListener(const Listener &listener, Arguments... arguments) {
			if (!listener) return;
			const Listener copy(listener);
			copy(arguments...);
		}

		/// Listeners often remove the node, for example when an animation is complete. But the AnimationState still uses itself after an event.
		/// So if only the reference here is left, the node is released at the end of the frame.
		class KeepAlive {
		public:
			explicit KeepAlive(SkeletonAnimation &node) : _node(node), _isDestroying(node.getReferenceCount() == 0) {
				if (!_isDestroying) _node.retain();
			}
			~KeepAlive() {
				if (_isDestroying) return;
				if (_node.getReferenceCount() == 1) _node.autorelease();
				else _node.release();
			}

		private:
			SkeletonAnimation &_node;
			/// An event while the node is being destructed, it must not be retained any more.
			const bool _isDestroying;
		};
	}

	void animationCallback(AnimationState *state, EventType type, TrackEntry *entry, Event *event) {
		SkeletonAnimation &node = *(SkeletonAnimation *) state->getRendererObject();
		const KeepAlive keepAlive(node);
		node.onAnimationStateEvent(entry, type, event);
	}

	static void deleteListeners(TrackEntry *entry) {
		delete (spine::_TrackEntryListeners *) entry->getRendererObject();
		entry->setRendererObject(NULL);
	}

	void trackEntryCallback(AnimationState *state, EventType type, TrackEntry *entry, Event *event) {
		SkeletonAnimation &node = *(SkeletonAnimation *) state->getRendererObject();
		const KeepAlive keepAlive(node);
		node.onTrackEntryEvent(entry, type, event);
		if (type == EventType_Dispose) deleteListeners(entry);
	}

	static _TrackEntryListeners *getListeners(TrackEntry *entry) {
		if (!entry->getRendererObject()) {
			entry->setRendererObject(new spine::_TrackEntryListeners());
			entry->setListener(trackEntryCallback);
		}
		return (_TrackEntryListeners *) entry->getRendererObject();
	}

	//

	SkeletonAnimation *SkeletonAnimation::createWithData(SkeletonData *skeletonData, bool ownsSkeletonData) {
		SkeletonAnimation *node = new SkeletonAnimation();
		node->initWithData(skeletonData, ownsSkeletonData);
		node->autorelease();
		return node;
	}

	SkeletonAnimation *SkeletonAnimation::createWithJsonFile(const std::string &skeletonJsonFile, Atlas *atlas, float scale) {
		SkeletonAnimation *node = new SkeletonAnimation();
		node->initWithJsonFile(skeletonJsonFile, atlas, scale);
		node->autorelease();
		return node->_skeleton ? node : nullptr;
	}

	SkeletonAnimation *SkeletonAnimation::createWithJsonFile(const std::string &skeletonJsonFile, const std::string &atlasFile, float scale) {
		SkeletonAnimation *node = new SkeletonAnimation();
		node->initWithJsonFile(skeletonJsonFile, atlasFile, scale);
		node->autorelease();
		return node->_skeleton ? node : nullptr;
	}

	SkeletonAnimation *SkeletonAnimation::createWithBinaryFile(const std::string &skeletonBinaryFile, Atlas *atlas, float scale) {
		SkeletonAnimation *node = new SkeletonAnimation();
		node->initWithBinaryFile(skeletonBinaryFile, atlas, scale);
		node->autorelease();
		return node->_skeleton ? node : nullptr;
	}

	SkeletonAnimation *SkeletonAnimation::createWithBinaryFile(const std::string &skeletonBinaryFile, const std::string &atlasFile, float scale) {
		SkeletonAnimation *node = new SkeletonAnimation();
		node->initWithBinaryFile(skeletonBinaryFile, atlasFile, scale);
		node->autorelease();
		return node->_skeleton ? node : nullptr;
	}

	void SkeletonAnimation::initialize() {
		super::initialize();

		_ownsAnimationStateData = true;
		_updateOnlyIfVisible = false;
		_state = new (__FILE__, __LINE__) AnimationState(new (__FILE__, __LINE__) AnimationStateData(_skeleton->getData()));
		_state->setRendererObject(this);
		_state->setListener(animationCallback);

		_firstDraw = true;
	}

	SkeletonAnimation::SkeletonAnimation()
		: SkeletonRenderer() {
	}

	SkeletonAnimation::~SkeletonAnimation() {
		deleteState();
	}

	void SkeletonAnimation::deleteState() {
		if (!_state) return;
		// The destructor of AnimationState does not call the dispose listeners. So the listeners of tracks that are played or queued have to be
		// released here.
		Vector<TrackEntry *> &tracks = _state->getTracks();
		for (size_t i = 0; i < tracks.size(); i++) {
			for (TrackEntry *entry = tracks[i]; entry; entry = entry->getNext()) deleteListeners(entry);
			for (TrackEntry *entry = tracks[i] ? tracks[i]->getMixingFrom() : nullptr; entry; entry = entry->getMixingFrom()) deleteListeners(entry);
		}
		if (_ownsAnimationStateData) delete _state->getData();
		delete _state;
		_state = nullptr;
	}

	void SkeletonAnimation::update(float deltaTime) {
		if (!_state || (_updateOnlyIfVisible && !isVisible())) return;

		const KeepAlive keepAlive(*this);
		super::update(deltaTime);

		deltaTime *= _timeScale;
		// With the cache, the last pose and world transform may never have been needed. They are computed when the listener below reads them.
		if (!avoidsWorldTransform()) finishPose();
		// When mixing, the whole apply was put off. It needs the current time of the AnimationState, so it has to be done before the time advances.
		else beginStateEdit();
		callListener(_preUpdateListener, this);
		_state->update(deltaTime);
		applyState(deltaTime);
		updateWorldTransformLater();
		callListener(_postUpdateListener, this);
	}

	void SkeletonAnimation::applyState(float deltaTime) {
		TrackEntry *track = canDeferPose() ? api::getSeparableTrack(*_state) : nullptr;
		const float lastTime = track ? track->getAnimationLast() : 0, time = track ? track->getAnimationTime() : 0;
		playback::AnimationTimelines *timelines = track ? findTimelines(*track->getAnimation(), time < lastTime) : nullptr;
		if (!timelines) {
			beginPoseEdit();
			const bool isStateSafe = !_isStateExposed || getParallelPolicy() == ParallelPolicy::Always;
			if (isStateSafe && deferApply(*_state, deltaTime)) return;
			_state->apply(*_skeleton);
			_skeleton->update(deltaTime);
			return;
		}
		// Time, events and callbacks stay on the main thread. Writing the timelines to the skeleton is put off until drawing, where several threads do
		// it together.
		api::applyLogic(*_state, *track, timelines->getEvents());
		deferPose(*timelines, lastTime, time, deltaTime, [this] { api::dispatchEvents(*_state); });
	}

	void SkeletonAnimation::draw(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags) {
		if (_firstDraw) {
			_firstDraw = false;
			update(0);
		}
		super::draw(renderer, transform, transformFlags);
	}

	void SkeletonAnimation::setAnimationStateData(AnimationStateData *stateData) {
		CCASSERT(stateData, "stateData cannot be null.");
		exposeData();
		finishPoseUpdate();

		deleteState();

		_ownsAnimationStateData = false;
		_state = new (__FILE__, __LINE__) AnimationState(stateData);
		_state->setRendererObject(this);
		_state->setListener(animationCallback);
	}

	void SkeletonAnimation::setMix(const std::string &fromAnimation, const std::string &toAnimation, float duration) {
		_state->getData()->setMix(fromAnimation.c_str(), toAnimation.c_str(), duration);
	}

	TrackEntry *SkeletonAnimation::setAnimation(int trackIndex, const std::string &name, bool loop) {
		Animation *animation = _skeleton->getData()->findAnimation(name.c_str());
		if (!animation) {
			log("Spine: Animation not found: %s", name.c_str());
			return 0;
		}
		beginStateEdit();
		return _state->setAnimation(trackIndex, animation, loop);
	}

	TrackEntry *SkeletonAnimation::addAnimation(int trackIndex, const std::string &name, bool loop, float delay) {
		Animation *animation = _skeleton->getData()->findAnimation(name.c_str());
		if (!animation) {
			log("Spine: Animation not found: %s", name.c_str());
			return 0;
		}
		beginStateEdit();
		return _state->addAnimation(trackIndex, animation, loop, delay);
	}

	TrackEntry *SkeletonAnimation::setEmptyAnimation(int trackIndex, float mixDuration) {
		beginStateEdit();
		return _state->setEmptyAnimation(trackIndex, mixDuration);
	}

	void SkeletonAnimation::setEmptyAnimations(float mixDuration) {
		beginStateEdit();
		_state->setEmptyAnimations(mixDuration);
	}

	TrackEntry *SkeletonAnimation::addEmptyAnimation(int trackIndex, float mixDuration, float delay) {
		beginStateEdit();
		return _state->addEmptyAnimation(trackIndex, mixDuration, delay);
	}

	Animation *SkeletonAnimation::findAnimation(const std::string &name) const {
		return _skeleton->getData()->findAnimation(name.c_str());
	}

	TrackEntry *SkeletonAnimation::getCurrent(int trackIndex) {
		return _state->getCurrent(trackIndex);
	}

	void SkeletonAnimation::clearTracks() {
		finishPoseUpdate();
		_state->clearTracks();
	}

	void SkeletonAnimation::clearTrack(int trackIndex) {
		finishPoseUpdate();
		_state->clearTrack(trackIndex);
	}

	void SkeletonAnimation::onAnimationStateEvent(TrackEntry *entry, EventType type, Event *event) {
		switch (type) {
			case EventType_Start:
				callListener(_startListener, entry);
				break;
			case EventType_Interrupt:
				callListener(_interruptListener, entry);
				break;
			case EventType_End:
				callListener(_endListener, entry);
				break;
			case EventType_Dispose:
				callListener(_disposeListener, entry);
				break;
			case EventType_Complete:
				callListener(_completeListener, entry);
				break;
			case EventType_Event:
				callListener(_eventListener, entry, event);
				break;
		}
	}

	void SkeletonAnimation::onTrackEntryEvent(TrackEntry *entry, EventType type, Event *event) {
		if (!entry->getRendererObject()) return;
		_TrackEntryListeners *listeners = (_TrackEntryListeners *) entry->getRendererObject();
		switch (type) {
			case EventType_Start:
				callListener(listeners->startListener, entry);
				break;
			case EventType_Interrupt:
				callListener(listeners->interruptListener, entry);
				break;
			case EventType_End:
				callListener(listeners->endListener, entry);
				break;
			case EventType_Dispose:
				callListener(listeners->disposeListener, entry);
				break;
			case EventType_Complete:
				callListener(listeners->completeListener, entry);
				break;
			case EventType_Event:
				callListener(listeners->eventListener, entry, event);
				break;
		}
	}

	void SkeletonAnimation::setStartListener(const StartListener &listener) {
		_startListener = listener;
	}

	void SkeletonAnimation::setInterruptListener(const InterruptListener &listener) {
		_interruptListener = listener;
	}

	void SkeletonAnimation::setEndListener(const EndListener &listener) {
		_endListener = listener;
	}

	void SkeletonAnimation::setDisposeListener(const DisposeListener &listener) {
		_disposeListener = listener;
	}

	void SkeletonAnimation::setCompleteListener(const CompleteListener &listener) {
		_completeListener = listener;
	}

	void SkeletonAnimation::setEventListener(const EventListener &listener) {
		_eventListener = listener;
	}

	void SkeletonAnimation::setPreUpdateWorldTransformsListener(const UpdateWorldTransformsListener &listener) {
		_preUpdateListener = listener;
	}

	void SkeletonAnimation::setPostUpdateWorldTransformsListener(const UpdateWorldTransformsListener &listener) {
		_postUpdateListener = listener;
	}

	void SkeletonAnimation::setTrackStartListener(TrackEntry *entry, const StartListener &listener) {
		getListeners(entry)->startListener = listener;
	}

	void SkeletonAnimation::setTrackInterruptListener(TrackEntry *entry, const InterruptListener &listener) {
		getListeners(entry)->interruptListener = listener;
	}

	void SkeletonAnimation::setTrackEndListener(TrackEntry *entry, const EndListener &listener) {
		getListeners(entry)->endListener = listener;
	}

	void SkeletonAnimation::setTrackDisposeListener(TrackEntry *entry, const DisposeListener &listener) {
		getListeners(entry)->disposeListener = listener;
	}

	void SkeletonAnimation::setTrackCompleteListener(TrackEntry *entry, const CompleteListener &listener) {
		getListeners(entry)->completeListener = listener;
	}

	void SkeletonAnimation::setTrackEventListener(TrackEntry *entry, const EventListener &listener) {
		getListeners(entry)->eventListener = listener;
	}

	uint64_t SkeletonAnimation::getPoseHint() const {
		uint64_t hash = 0;
		auto add = [&hash](uint64_t value) {
			// Multiplies by a large odd number and folds the high bits, which spreads addresses and times that are close to each other.
			hash = (hash ^ value) * 0x9E3779B97F4A7C15ull;
			hash ^= hash >> 32;
		};
		auto addTime = [&add](float value) {
			uint32_t bits;
			memcpy(&bits, &value, sizeof(bits));
			add(bits);
		};
		add(reinterpret_cast<uintptr_t>(_skeleton->getData()));
		add(reinterpret_cast<uintptr_t>(_skeleton->getSkin()));
		Animation *animation = nullptr;
		float time = 0;
		if (getMoment(animation, time)) {
			add(reinterpret_cast<uintptr_t>(animation));
			addTime(time);
			return hash;
		}
		Vector<TrackEntry *> &tracks = _state->getTracks();
		for (size_t i = 0; i < tracks.size(); i++) {
			add(i);
			for (TrackEntry *entry = tracks[i]; entry; entry = entry->getMixingFrom()) {
				add(reinterpret_cast<uintptr_t>(entry->getAnimation()));
				addTime(entry->getAnimationTime());
				addTime(entry->getMixTime());
				addTime(entry->getAlpha());
			}
		}
		return hash;
	}

	bool SkeletonAnimation::hasPostUpdateListener() const {
		return static_cast<bool>(_postUpdateListener);
	}

	PlayReason SkeletonAnimation::getSingleAnimation(Animation *&animation, float &time) const {
		if (getMoment(animation, time)) return PlayReason::None;
		TrackEntry *current = nullptr;
		Vector<TrackEntry *> &tracks = _state->getTracks();
		for (size_t i = 0; i < tracks.size(); i++) {
			if (!tracks[i]) continue;
			if (i > 0) return PlayReason::MultipleTracks;
			current = tracks[i];
		}
		// AnimationState does not apply a track before its delay is over.
		if (!current || current->getDelay() > 0) return PlayReason::NoAnimation;
		if (current->getMixingFrom()) return PlayReason::Mixing;
		if (current->getAlpha() != 1 || current->getMixBlend() == MixBlend_Add) return PlayReason::PartialTrack;
		// At trackEnd it is applied with an alpha of 0 for the last time.
		if (current->getTrackTime() >= current->getTrackEnd() && !current->getNext()) return PlayReason::PartialTrack;
		animation = current->getAnimation();
		time = current->getAnimationTime();
		return PlayReason::None;
	}

	std::string SkeletonAnimation::describePlayback() const {
		std::string text;
		Vector<TrackEntry *> &tracks = _state->getTracks();
		for (size_t i = 0; i < tracks.size(); i++)
			for (TrackEntry *entry = tracks[i]; entry; entry = entry->getMixingFrom())
				text += StringUtils::format("%strack %d%s %s at %.6f seconds", text.empty() ? "" : ", ", static_cast<int>(i), entry == tracks[i] ? "" : " mixing out", entry->getAnimation()->getName().buffer(), entry->getAnimationTime());
		return text.empty() ? "no animation is played" : text;
	}

	bool SkeletonAnimation::willUpdateInDraw() const {
		return _firstDraw;
	}

	AnimationState *SkeletonAnimation::getState() const {
		// The skeleton data can be reached from it.
		exposeData();
		beginStateEdit();
		_isStateExposed = true;
		return _state;
	}

	void SkeletonAnimation::setUpdateOnlyIfVisible(bool status) {
		_updateOnlyIfVisible = status;
	}

}// namespace spine
