#ifndef SPINE_PLAYBACK_WORLDTRANSFORM_H_
#define SPINE_PLAYBACK_WORLDTRANSFORM_H_

#include <spine/SpineInternals.h>

#include <vector>

namespace spine {
	namespace playback {

		/// Computes the world transform of a skeleton, with exactly the same result as Skeleton::updateWorldTransform.
		///
		/// Sine and cosine of a bone only depend on its own rotation and shear. Many bones do not rotate but just follow their parent. So the last
		/// angle and result are remembered and not computed again for the same angle.
		/// What is remembered is "sine and cosine of this angle", which is always true. So it does not have to be told about any change of the
		/// skeleton.
		class WorldTransform {
		public:
			void update(Skeleton &skeleton);
			/// Gives memory back
			void release();

		private:
			/// The directions of the x and y axis of a bone, angles in degrees. The initial value is 0 degrees.
			struct Directions {
				float x = 0, y = 0;
				float cosX = 1, sinX = 0, cosY = 1, sinY = 0;
			};
			void updateBone(Bone &bone, Skeleton &skeleton, Directions &directions, float scaleX, float scaleY);

			/// One for every step in the order of computation. A new skin changes the order, which just means that they do not match and are computed
			/// again once.
			std::vector<Directions> _directions;
		};
	}
}

#endif
