#include <spine/EngineEvents.h>

#include <spine/CommandPool.h>
#include <spine/NodeScheduler.h>
#include <spine/SpinePlayback.h>

#include "cocos2d.h"

USING_NS_CC;

namespace spine {

	namespace {
		int contextGeneration = 0;

		/// A listener that is kept for good. If it was removed, only the reference here is left.
		class Watcher {
		public:
			void ensure(const char *event, void (*handler)()) {
				if (_listener && _listener->getReferenceCount() > 1) return;
				CC_SAFE_RELEASE(_listener);
				_listener = EventListenerCustom::create(event, [handler](EventCustom *) { handler(); });
				_listener->retain();
				Director::getInstance()->getEventDispatcher()->addEventListenerWithFixedPriority(_listener, 1);
			}

		private:
			EventListenerCustom *_listener = nullptr;
		};
	}

	void EngineEvents::watch() {
		static Watcher recreated, reset;
		recreated.ensure(EVENT_RENDERER_RECREATED, handleContextRecreated);
		reset.ensure(Director::EVENT_RESET, handleReset);
	}

	int EngineEvents::getContextGeneration() {
		return contextGeneration;
	}

	void EngineEvents::handleContextRecreated() {
		contextGeneration++;
		FrameResource::handleContextRecreated();
	}

	void EngineEvents::handleReset() {
		contextGeneration++;
		SpinePlayback::unloadAll();
		NodeScheduler::getInstance().releaseAll();
	}
}
