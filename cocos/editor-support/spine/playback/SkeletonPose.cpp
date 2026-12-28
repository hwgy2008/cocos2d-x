#include <spine/playback/SkeletonPose.h>

#include <spine/SpineInternals.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			/// Compares bits: 0 and -0 are equal as numbers, but the vertices computed from them may differ in the sign.
			struct ExactRule {
				static const bool IS_EXACT = true;

				static uint32_t compare(float a, float b) {
					uint32_t x, y;
					std::memcpy(&x, &a, sizeof(x));
					std::memcpy(&y, &b, sizeof(y));
					return x ^ y;
				}
				static uint32_t compareAngle(float a, float b) { return compare(a, b); }
			};

			/// Equal as numbers, so 0 and -0 are the same.
			struct EqualRule {
				static const bool IS_EXACT = false;

				static uint32_t compare(float a, float b) { return !(a == b); }
				static uint32_t compareAngle(float a, float b) { return compare(a, b); }
			};

			/// Allows differences from rounding.
			struct NearRule {
				static const bool IS_EXACT = false;

				static uint32_t compare(float a, float b) { return !(std::abs(a - b) <= 1e-4f * std::max(1.f, std::abs(a))); }
				/// Angles that differ by full turns are the same.
				static uint32_t compareAngle(float a, float b) {
					const float turns = (a - b) / 360;
					return !(std::abs(turns - std::round(turns)) <= 1e-5f);
				}
			};

			/// Collects whether there is any difference between two groups of values.
			template<class Rule>
			class Difference {
			public:
				void add(float a, float b) {
					_bits |= Rule::compare(a, b);
				}

				void addAngle(float a, float b) {
					_bits |= Rule::compareAngle(a, b);
				}

				void add(int a, int b) {
					_bits |= static_cast<uint32_t>(a) ^ static_cast<uint32_t>(b);
				}

				void add(const void *a, const void *b) {
					_bits |= a != b;
				}

				void add(const Color &a, const Color &b) {
					add(a.r, b.r);
					add(a.g, b.g);
					add(a.b, b.b);
					add(a.a, b.a);
				}

				bool isEmpty() const { return _bits == 0; }

			private:
				uint32_t _bits = 0;
			};

			/// Whether the deformation is the original shape of the attachment. Meshes with weights store offsets, those without store new positions.
			template<class Rule>
			bool isSetupShape(Attachment *attachment, Vector<float> &deform) {
				if (!attachment || !attachment->getRTTI().instanceOf(VertexAttachment::rtti)) return false;
				VertexAttachment &shape = static_cast<VertexAttachment &>(*attachment);
				Vector<float> &setup = shape.getVertices();
				const bool isWeighted = shape.getBones().size() > 0;
				if (deform.size() != (isWeighted ? setup.size() / 3 * 2 : setup.size())) return false;
				Difference<Rule> difference;
				for (size_t i = 0; i < deform.size() && difference.isEmpty(); i++) difference.add(deform[i], isWeighted ? 0 : setup[i]);
				return difference.isEmpty();
			}

			typedef std::array<float, 14> InactiveState;

			/// The state that an inactive bone keeps and that still has an effect. Inactive bones are not computed any more and stay where they were,
			/// but active bones below them still depend on that position. spine-cpp does not reset them before computing, so constraints go on from
			/// the last local state.
			InactiveState getInactiveState(Bone &bone) {
				return {{bone.getA(), bone.getB(), bone.getC(), bone.getD(), bone.getWorldX(), bone.getWorldY(), bone.getAX(), bone.getAY(), bone.getAppliedRotation(), bone.getAScaleX(), bone.getAScaleY(), bone.getAShearX(), bone.getAShearY(), bone.isAppliedValid() ? 1.f : 0.f}};
			}

			template<class Rule>
			bool hasSameBones(Vector<Bone *> &a, Vector<Bone *> &b) {
				for (size_t i = 0; i < a.size(); i++) {
					Bone &boneX = *a[i], &boneY = *b[i];
					auto &x = boneX, &y = boneY;
					Difference<Rule> difference;
					difference.add(x.getX(), y.getX());
					difference.add(x.getY(), y.getY());
					difference.addAngle(x.getRotation(), y.getRotation());
					difference.add(x.getScaleX(), y.getScaleX());
					difference.add(x.getScaleY(), y.getScaleY());
					difference.add(x.getShearX(), y.getShearX());
					difference.add(x.getShearY(), y.getShearY());
					difference.add(boneX.getData().getTransformMode(), boneY.getData().getTransformMode());
					difference.add(boneX.isActive(), boneY.isActive());
					if (Rule::IS_EXACT && !boneX.isActive()) {
						const InactiveState p = getInactiveState(boneX), q = getInactiveState(boneY);
						for (size_t k = 0; k < p.size(); k++) difference.add(p[k], q[k]);
					}
					if (!difference.isEmpty()) return false;
				}
				return true;
			}

			/// Both arguments are in draw order, so the order itself is compared as well.
			template<class Rule>
			bool hasSameSlots(Vector<Slot *> &a, Vector<Slot *> &b) {
				for (size_t i = 0; i < a.size(); i++) {
					auto &x = *a[i], &y = *b[i];
					Difference<Rule> difference;
					difference.add(&a[i]->getData(), &b[i]->getData());
					difference.add(x.getAttachment(), y.getAttachment());
					difference.add(x.getColor(), y.getColor());
					if (x.hasDarkColor()) difference.add(x.getDarkColor(), y.getDarkColor());
					if (!difference.isEmpty()) return false;
					Vector<float> &deformX = x.getDeform(), &deformY = y.getDeform();
					if (!Rule::IS_EXACT && deformX.size() != deformY.size()) {
						// If one has no deformation and that of the other is the original shape, both look the same.
						if (deformX.size() && deformY.size()) return false;
						if (!isSetupShape<Rule>(x.getAttachment(), deformX.size() ? deformX : deformY)) return false;
						continue;
					}
					if (deformX.size() != deformY.size()) return false;
					if (Rule::IS_EXACT) {
						if (deformX.size() && std::memcmp(deformX.buffer(), deformY.buffer(), deformX.size() * sizeof(float))) return false;
					} else {
						for (size_t k = 0; k < deformX.size(); k++) difference.add(deformX[k], deformY[k]);
						if (!difference.isEmpty()) return false;
					}
				}
				return true;
			}

			/// Compares the state of a pair of constraints. There is an overload for every type.
			template<class Rule>
			struct ConstraintComparer {
				Difference<Rule> difference;

				template<class Ik>
				void compareIk(Ik &x, Ik &y) {
					difference.add(x.getMix(), y.getMix());
					difference.add(x.getSoftness(), y.getSoftness());
					difference.add(x.getBendDirection(), y.getBendDirection());
					difference.add(x.getCompress(), y.getCompress());
					difference.add(x.getStretch(), y.getStretch());
				}
				void compareTransform(TransformConstraint &x, TransformConstraint &y) {
					difference.add(x.getRotateMix(), y.getRotateMix());
					difference.add(x.getTranslateMix(), y.getTranslateMix());
					difference.add(x.getScaleMix(), y.getScaleMix());
					difference.add(x.getShearMix(), y.getShearMix());
				}
				void comparePath(PathConstraint &x, PathConstraint &y) {
					difference.add(x.getPosition(), y.getPosition());
					difference.add(x.getSpacing(), y.getSpacing());
					difference.add(x.getRotateMix(), y.getRotateMix());
					difference.add(x.getTranslateMix(), y.getTranslateMix());
				}

				void operator()(IkConstraint &x, IkConstraint &y) { compareIk(x, y); }
				void operator()(TransformConstraint &x, TransformConstraint &y) { compareTransform(x, y); }
				void operator()(PathConstraint &x, PathConstraint &y) { comparePath(x, y); }
			};

			template<class Rule>
			bool hasSameConstraints(Skeleton &a, Skeleton &b) {
				ConstraintComparer<Rule> comparer;
				return api::visitConstraints(a, b, comparer) && comparer.difference.isEmpty();
			}

			template<class Rule>
			bool comparePoses(Skeleton &a, Skeleton &b) {
				// If the skeleton data is the same, the numbers of bones, slots and constraints are too.
				if (a.getData() != b.getData()) return false;
				Difference<Rule> difference;
				// The skin decides which bones and constraints are active and in which order they are computed.
				difference.add(a.getSkin(), b.getSkin());
				difference.add(a.getX(), b.getX());
				difference.add(a.getY(), b.getY());
				difference.add(a.getScaleX(), b.getScaleX());
				difference.add(a.getScaleY(), b.getScaleY());
				difference.add(a.getColor(), b.getColor());
				return difference.isEmpty() && hasSameBones<Rule>(a.getBones(), b.getBones()) && hasSameSlots<Rule>(a.getDrawOrder(), b.getDrawOrder()) && hasSameConstraints<Rule>(a, b);
			}
		}

		bool hasSamePose(Skeleton &a, Skeleton &b) {
			return comparePoses<ExactRule>(a, b);
		}

		bool hasNearlySamePose(Skeleton &a, Skeleton &b) {
			return comparePoses<NearRule>(a, b);
		}

		std::vector<int> findBonesReadAsTurns(SkeletonData &data, Animation *animation) {
			std::vector<int> found;
			api::visitBonesReadAsTurns(data, animation, [&found](BoneData &bone) { found.push_back(bone.getIndex()); });
			std::sort(found.begin(), found.end());
			found.erase(std::unique(found.begin(), found.end()), found.end());
			return found;
		}

		bool hasSameTurns(Skeleton &a, Skeleton &b, const std::vector<int> &bones) {
			for (int bone : bones)
				if (!(std::abs(a.getBones()[bone]->getRotation() - b.getBones()[bone]->getRotation()) < 180)) return false;
			return true;
		}

		bool dependsOnInactiveBones(Skeleton &skeleton) {
			Vector<Bone *> &bones = skeleton.getBones();
			bool isFound = false;
			for (size_t i = 0; i < bones.size(); i++) {
				if (bones[i]->isActive()) isFound = isFound || (bones[i]->getParent() && !bones[i]->getParent()->isActive());
			}
			api::visitConstrainedBones(skeleton, [&](BoneData &bone) { isFound = isFound || !bones[bone.getIndex()]->isActive(); });
			for (size_t i = 0; i < skeleton.getSlots().size() && !isFound; i++) {
				Slot &slot = *skeleton.getSlots()[i];
				Attachment *attachment = slot.getAttachment();
				if (!slot.getBone().isActive() || !attachment || !attachment->getRTTI().instanceOf(VertexAttachment::rtti)) continue;
				// First the number of bones of a vertex, then the indices of these bones.
				auto &weights = static_cast<VertexAttachment *>(attachment)->getBones();
				for (size_t k = 0; k < weights.size();)
					for (size_t end = k + static_cast<size_t>(weights[k]) + 1; ++k < end;) isFound = isFound || !bones[weights[k]]->isActive();
			}
			return isFound;
		}

		void getInactiveBones(Skeleton &skeleton, std::vector<float> &state) {
			state.clear();
			for (size_t i = 0; i < skeleton.getBones().size(); i++) {
				if (skeleton.getBones()[i]->isActive()) continue;
				const InactiveState values = getInactiveState(*skeleton.getBones()[i]);
				state.insert(state.end(), values.begin(), values.end());
			}
		}

		bool isUndeformed(Attachment *attachment, Vector<float> &deform) {
			return deform.size() == 0 || isSetupShape<EqualRule>(attachment, deform);
		}

		void copyWorldTransform(Skeleton &from, Skeleton &to) {
			api::copyAppliedPose(from, to);
		}
	}
}
