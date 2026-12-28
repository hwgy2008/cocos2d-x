#ifndef SPINE_PLAYBACK_POSEPROBE_H_
#define SPINE_PLAYBACK_POSEPROBE_H_

#include <spine/SpineInternals.h>

namespace spine {
	namespace playback {

		/// Finds out whether applying a timeline changes the properties it controls. All of them must be readable by api::readProperty.
		class PoseProbe {
		public:
			PoseProbe(Timeline &timeline, Skeleton &skeleton) : _skeleton(skeleton), _count(api::getProperties(timeline, _properties)) {
				for (size_t i = 0; i < _count; i++) _before[i] = api::readProperty(skeleton, _properties[i]);
			}

			bool hasChanged() const {
				for (size_t i = 0; i < _count; i++)
					if (!(_before[i] == api::readProperty(_skeleton, _properties[i]))) return true;
				return false;
			}

		private:
			Skeleton &_skeleton;
			PropertyId _properties[api::MAX_PROPERTIES];
			const size_t _count;
			api::PropertyBits _before[api::MAX_PROPERTIES];
		};
	}
}

#endif
