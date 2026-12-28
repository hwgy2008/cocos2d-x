#include <spine/CommandPool.h>
#include <spine/EngineEvents.h>

#include "cocos2d.h"

namespace spine {

	namespace {
		// Never destroyed: the batches are static singletons, which may be destructed later than this list.
		std::vector<FrameResource *> &getInstances() {
			static std::vector<FrameResource *> *instances = new std::vector<FrameResource *>();
			return *instances;
		}
	}

	FrameResource::FrameResource() {
		getInstances().push_back(this);
	}

	FrameResource::~FrameResource() {
		std::vector<FrameResource *> &instances = getInstances();
		instances.erase(std::find(instances.begin(), instances.end(), this));
	}

	unsigned int FrameResource::getCurrentFrame() {
		return cocos2d::Director::getInstance()->getTotalFrames();
	}

	bool FrameResource::isNewFrame() {
		const unsigned int frame = getCurrentFrame();
		if (_isUsed && frame == _frame) return false;
		_isUsed = true;
		_frame = frame;
		EngineEvents::watch();
		return true;
	}

	void FrameResource::releaseAllIdle() {
		for (FrameResource *instance : getInstances()) {
			if (instance->_isUsed && instance->_frame == getCurrentFrame()) continue;
			instance->_isUsed = false;
			instance->releaseIdle();
		}
	}

	void FrameResource::resetAll() {
		for (FrameResource *instance : getInstances()) {
			instance->_isUsed = false;
			instance->onEngineReset();
		}
	}

	void FrameResource::handleContextRecreated() {
		for (FrameResource *instance : getInstances()) instance->onContextRecreated();
	}
}
