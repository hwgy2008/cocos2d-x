#include <spine/playback/WorldTransform.h>

#include <spine/PrivateMember.h>

#include <cstdint>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			SPINE_DEFINE_EXPOSE;
			SPINE_EXPOSE(UpdateCache, Skeleton, _updateCache, Vector<Updatable *>);
			SPINE_EXPOSE(UpdateCacheReset, Skeleton, _updateCacheReset, Vector<Bone *>);
			SPINE_EXPOSE(Parent, Bone, _parent, Bone *);
			SPINE_EXPOSE(X, Bone, _x, float);
			SPINE_EXPOSE(Y, Bone, _y, float);
			SPINE_EXPOSE(Rotation, Bone, _rotation, float);
			SPINE_EXPOSE(ScaleX, Bone, _scaleX, float);
			SPINE_EXPOSE(ScaleY, Bone, _scaleY, float);
			SPINE_EXPOSE(ShearX, Bone, _shearX, float);
			SPINE_EXPOSE(ShearY, Bone, _shearY, float);
			SPINE_EXPOSE(AppliedX, Bone, _ax, float);
			SPINE_EXPOSE(AppliedY, Bone, _ay, float);
			SPINE_EXPOSE(AppliedRotation, Bone, _arotation, float);
			SPINE_EXPOSE(AppliedScaleX, Bone, _ascaleX, float);
			SPINE_EXPOSE(AppliedScaleY, Bone, _ascaleY, float);
			SPINE_EXPOSE(AppliedShearX, Bone, _ashearX, float);
			SPINE_EXPOSE(AppliedShearY, Bone, _ashearY, float);
			SPINE_EXPOSE(AppliedValid, Bone, _appliedValid, bool);
			SPINE_EXPOSE(A, Bone, _a, float);
			SPINE_EXPOSE(B, Bone, _b, float);
			SPINE_EXPOSE(C, Bone, _c, float);
			SPINE_EXPOSE(D, Bone, _d, float);
			SPINE_EXPOSE(WorldX, Bone, _worldX, float);
			SPINE_EXPOSE(WorldY, Bone, _worldY, float);
			SPINE_EXPOSE(Mode, BoneData, _transformMode, TransformMode);

			/// Compares bits: the sine of -0 degrees is -0.
			bool isSameBits(float a, float b) {
				uint32_t x, y;
				std::memcpy(&x, &a, sizeof(x));
				std::memcpy(&y, &b, sizeof(y));
				return x == y;
			}

			void resetApplied(Bone &bone) {
				bone.*get(AppliedX()) = bone.*get(X());
				bone.*get(AppliedY()) = bone.*get(Y());
				bone.*get(AppliedRotation()) = bone.*get(Rotation());
				bone.*get(AppliedScaleX()) = bone.*get(ScaleX());
				bone.*get(AppliedScaleY()) = bone.*get(ScaleY());
				bone.*get(AppliedShearX()) = bone.*get(ShearX());
				bone.*get(AppliedShearY()) = bone.*get(ShearY());
				bone.*get(AppliedValid()) = true;
			}
		}

		// The same steps as in Skeleton::updateWorldTransform and Bone::updateWorldTransform.
		void WorldTransform::update(Skeleton &skeleton) {
			Vector<Bone *> &reset = skeleton.*get(UpdateCacheReset());
			for (size_t i = 0; i < reset.size(); i++) resetApplied(*reset[i]);

			Vector<Updatable *> &steps = skeleton.*get(UpdateCache());
			if (_directions.size() != steps.size()) _directions.assign(steps.size(), Directions());
			const float scaleX = skeleton.getScaleX(), scaleY = skeleton.getScaleY();
			for (size_t i = 0; i < steps.size(); i++) {
				Updatable &step = *steps[i];
				if (&step.getRTTI() == &Bone::rtti) updateBone(static_cast<Bone &>(step), skeleton, _directions[i], scaleX, scaleY);
				else step.update();
			}
		}

		void WorldTransform::updateBone(Bone &bone, Skeleton &skeleton, Directions &directions, float skeletonScaleX, float skeletonScaleY) {
			const Bone *parent = bone.*get(Parent());
			const TransformMode mode = bone.getData().*get(Mode());
			const float x = bone.*get(X()), y = bone.*get(Y()), rotation = bone.*get(Rotation());
			const float scaleX = bone.*get(ScaleX()), scaleY = bone.*get(ScaleY()), shearX = bone.*get(ShearX()), shearY = bone.*get(ShearY());
			if (!parent || (mode != TransformMode_Normal && mode != TransformMode_OnlyTranslation)) {
				// In other modes the angle also depends on the parent. For the root bone, the cosine is multiplied by two scales in a row, and on 32
				// bit Windows the intermediate result is in double precision.
				// Starting from the remembered cosine would change the last bits. There is only one root bone in a skeleton, which is not worth a
				// distinction between platforms.
				bone.updateWorldTransform(x, y, rotation, scaleX, scaleY, shearX, shearY);
				return;
			}
			resetApplied(bone);

			const float directionX = rotation + shearX, directionY = rotation + 90 + shearY;
			if (!isSameBits(directionX, directions.x)) {
				directions.x = directionX;
				directions.cosX = MathUtil::cosDeg(directionX);
				directions.sinX = MathUtil::sinDeg(directionX);
			}
			if (!isSameBits(directionY, directions.y)) {
				directions.y = directionY;
				directions.cosY = MathUtil::cosDeg(directionY);
				directions.sinY = MathUtil::sinDeg(directionY);
			}
			const float la = directions.cosX * scaleX, lb = directions.cosY * scaleY, lc = directions.sinX * scaleX, ld = directions.sinY * scaleY;

			const float pa = parent->*get(A()), pb = parent->*get(B()), pc = parent->*get(C()), pd = parent->*get(D());
			bone.*get(WorldX()) = pa * x + pb * y + parent->*get(WorldX());
			bone.*get(WorldY()) = pc * x + pd * y + parent->*get(WorldY());
			if (mode == TransformMode_OnlyTranslation) {
				bone.*get(A()) = la * skeletonScaleX;
				bone.*get(B()) = lb * skeletonScaleX;
				bone.*get(C()) = lc * skeletonScaleY;
				bone.*get(D()) = ld * skeletonScaleY;
				return;
			}
			bone.*get(A()) = pa * la + pb * lc;
			bone.*get(B()) = pa * lb + pb * ld;
			bone.*get(C()) = pc * la + pd * lc;
			bone.*get(D()) = pc * lb + pd * ld;
		}

		void WorldTransform::release() { std::vector<Directions>().swap(_directions); }
	}
}
