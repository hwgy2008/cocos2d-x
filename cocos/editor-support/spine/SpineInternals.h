#ifndef SPINE_SPINEINTERNALS_H_
#define SPINE_SPINEINTERNALS_H_

#include <spine/AttachmentVertices.h>
#include <spine/spine.h>

#include <cstddef>
#include <cstdint>

/// How the nodes and playback use spine-cpp. Much of what they need is not public there, and all of that is accessed through this file. It is the
/// main place to change when spine is upgraded.
namespace spine {

	// spine-cpp has one id for what a timeline controls. Here every property has its own.
	typedef long long PropertyId;
	enum Property {
		Property_Rotate = 1 << 0,
		Property_X = 1 << 1,
		Property_Y = 1 << 2,
		Property_ScaleX = 1 << 3,
		Property_ScaleY = 1 << 4,
		Property_ShearX = 1 << 5,
		Property_ShearY = 1 << 6,
		Property_Rgb = 1 << 7,
		Property_Alpha = 1 << 8,
		Property_Rgb2 = 1 << 9,
		Property_Attachment = 1 << 10,
		/// Everything else that does not have to be told apart
		Property_Other = 1 << 11
	};

	namespace api {
		/// The texture coordinates of an image: those of vertex i are values[i * stride] and the next one.
		struct ImageUVs {
			const float *values;
			int stride;
		};

		template<class T>
		bool contains(Vector<T *> &list, const T *item) {
			for (size_t i = 0; i < list.size(); i++)
				if (list[i] == item) return true;
			return false;
		}

		inline bool isType(const Attachment &attachment, const RTTI &type) { return &attachment.getRTTI() == &type; }

		/// Applies the animation at time to a skeleton in its setup pose.
		inline void applyToSetupPose(Animation &animation, Skeleton &skeleton, float time) { animation.apply(skeleton, time, time, false, nullptr, 1, MixBlend_Setup, MixDirection_In); }

		/// Calls visitor(BoneData &) for every bone that an active constraint controls.
		template<class Visitor>
		void visitConstrainedBones(Skeleton &skeleton, Visitor visitor) {
			auto visit = [&visitor](Vector<BoneData *> &bones) {
				for (size_t i = 0; i < bones.size(); i++) visitor(*bones[i]);
			};
			for (size_t i = 0; i < skeleton.getIkConstraints().size(); i++)
				if (skeleton.getIkConstraints()[i]->isActive()) visit(skeleton.getIkConstraints()[i]->getData().getBones());
			for (size_t i = 0; i < skeleton.getTransformConstraints().size(); i++)
				if (skeleton.getTransformConstraints()[i]->isActive()) visit(skeleton.getTransformConstraints()[i]->getData().getBones());
			for (size_t i = 0; i < skeleton.getPathConstraints().size(); i++)
				if (skeleton.getPathConstraints()[i]->isActive()) visit(skeleton.getPathConstraints()[i]->getData().getBones());
		}

		/// Whether the rotation weight of a constraint is ever not an integer. timeline is the type of the timeline that changes the weight, index is
		/// its index, and mix is the weight of the setup pose.
		/// Full turns multiplied by an integer are still full turns. So with an integer it does not matter how many turns the bone has made.
		/// If animation is not null, only what happens when it is played alone. If it is null, all animations and the mixes between them.
		bool usesPartialTurns(SkeletonData &data, Animation *animation, const RTTI &timeline, int index, float mix);

		/// Some constraints multiply the value of the local rotation by their weight, so angles that differ by full turns give different results.
		/// Calls visitor(BoneData &) for every bone that is read like that. For animation see usesPartialTurns.
		template<class Visitor>
		void visitBonesReadAsTurns(SkeletonData &data, Animation *animation, Visitor visitor) {
			for (size_t i = 0; i < data.getIkConstraints().size(); i++) {
				IkConstraintData &ik = *data.getIkConstraints()[i];
				if (!usesPartialTurns(data, animation, IkConstraintTimeline::rtti, static_cast<int>(i), ik.getMix())) continue;
				for (size_t k = 0; k < ik.getBones().size(); k++) visitor(*ik.getBones()[k]);
			}
			for (size_t i = 0; i < data.getTransformConstraints().size(); i++) {
				TransformConstraintData &transform = *data.getTransformConstraints()[i];
				if (transform.isLocal() && transform.isRelative() && usesPartialTurns(data, animation, TransformConstraintTimeline::rtti, static_cast<int>(i), transform.getRotateMix())) visitor(*transform.getTarget());
			}
		}

		/// Calls visitor(a, b) with the states of every pair of constraints of two skeletons.
		/// Code can replace the source of a constraint, returns false if it differs. Both skeletons must have the same skeleton data.
		template<class Visitor>
		bool visitConstraints(Skeleton &a, Skeleton &b, Visitor &visitor) {
			for (size_t i = 0; i < a.getIkConstraints().size(); i++) {
				IkConstraint &x = *a.getIkConstraints()[i], &y = *b.getIkConstraints()[i];
				if (&x.getTarget()->getData() != &y.getTarget()->getData() || x.isActive() != y.isActive()) return false;
				visitor(x, y);
			}
			for (size_t i = 0; i < a.getTransformConstraints().size(); i++) {
				TransformConstraint &x = *a.getTransformConstraints()[i], &y = *b.getTransformConstraints()[i];
				if (&x.getTarget()->getData() != &y.getTarget()->getData() || x.isActive() != y.isActive()) return false;
				visitor(x, y);
			}
			for (size_t i = 0; i < a.getPathConstraints().size(); i++) {
				PathConstraint &x = *a.getPathConstraints()[i], &y = *b.getPathConstraints()[i];
				if (&x.getTarget()->getData() != &y.getTarget()->getData() || x.isActive() != y.isActive()) return false;
				visitor(x, y);
			}
			return true;
		}

		/// Copies the world transform of from and its state after the constraints to to, with the same effect as computing it. The states of both
		/// skeletons must be the same.
		inline void copyAppliedPose(Skeleton &from, Skeleton &to) {
			Vector<Bone *> &source = from.getBones(), &destination = to.getBones();
			for (size_t i = 0; i < source.size(); i++) {
				Bone &a = *source[i], &b = *destination[i];
				b.setAX(a.getAX());
				b.setAY(a.getAY());
				b.setAppliedRotation(a.getAppliedRotation());
				b.setAScaleX(a.getAScaleX());
				b.setAScaleY(a.getAScaleY());
				b.setAShearX(a.getAShearX());
				b.setAShearY(a.getAShearY());
				b.setA(a.getA());
				b.setB(a.getB());
				b.setC(a.getC());
				b.setD(a.getD());
				b.setWorldX(a.getWorldX());
				b.setWorldY(a.getWorldY());
				// If a constraint has only changed the world transform, spine-cpp marks the local state as outdated and derives it when it is needed.
				b.setAppliedValid(a.isAppliedValid());
			}
		}

		/// SkeletonRenderer draws the texture, texture coordinates and triangles that are attached here, and this is also what the game replaces to
		/// change the texture. Returns null if there is none.
		inline AttachmentVertices *getRendererData(Attachment &attachment) {
			void *data = isType(attachment, RegionAttachment::rtti) ? static_cast<RegionAttachment &>(attachment).getRendererObject() : static_cast<MeshAttachment &>(attachment).getRendererObject();
			return static_cast<AttachmentVertices *>(data);
		}
		inline bool hasRegion(Attachment &attachment) { return getRendererData(attachment) != nullptr; }
		inline void *getTexture(Attachment &attachment) { return getRendererData(attachment)->_texture; }
		inline ImageUVs getUVs(Attachment &attachment) {
			cocos2d::V3F_C4B_T2F *vertices = getRendererData(attachment)->_triangles->verts;
			return {&vertices->texCoords.u, static_cast<int>(sizeof(*vertices) / sizeof(float))};
		}
		/// What was trimmed from the image in the atlas, which affects the positions.
		inline void visitTrims(Attachment &attachment, void (*visit)(void *context, float value), void *context) {
			if (!isType(attachment, RegionAttachment::rtti)) return;
			RegionAttachment &region = static_cast<RegionAttachment &>(attachment);
			for (float value : {region.getRegionOffsetX(), region.getRegionOffsetY(), region.getRegionWidth(), region.getRegionHeight(), region.getRegionOriginalWidth(), region.getRegionOriginalHeight()}) visit(context, value);
		}
		/// The four corners of the image relative to the bone: bottom left, top left, top right, bottom right.
		inline Vector<float> &getCorners(Attachment &attachment) { return static_cast<RegionAttachment &>(attachment).getOffset(); }

		inline void computeWorldVertices(Slot &slot, Attachment &attachment, bool isRegion, size_t length, float *positions, size_t stride) {
			if (isRegion) static_cast<RegionAttachment &>(attachment).computeWorldVertices(slot.getBone(), positions, 0, stride);
			else static_cast<MeshAttachment &>(attachment).computeWorldVertices(slot, 0, length, positions, 0, stride);
		}

		/// Applies a timeline with the same effect as AnimationState on track 0 without mixing and at full alpha. Creates no events.
		inline void applyTimeline(Timeline &timeline, Skeleton &skeleton, float lastTime, float time) { timeline.apply(skeleton, lastTime, time, nullptr, 1, MixBlend_First, MixDirection_In); }

		// The functions below are in SpineInternals.cpp.

		/// AnimationState::apply does two things: it advances the playback logic (time, events, completion) and writes the pose to the skeleton.
		/// They can only be separated if track 0 plays a complete animation, then this returns that track. Returns null in all other cases, where the
		/// original apply is needed.
		TrackEntry *getSeparableTrack(AnimationState &state);
		/// Only advances the playback logic, like apply but without the skeleton. Events stay in the queue.
		/// track comes from getSeparableTrack. events is an animation of the same duration that only has the event timelines.
		void applyLogic(AnimationState &state, TrackEntry &track, Animation &events);
		/// Sends the events in the queue, which is the last step of apply.
		void dispatchEvents(AnimationState &state);
		/// Like apply but without notifications. Events stay in the queue and are sent with the next update.
		void applySilently(AnimationState &state, Skeleton &skeleton);

		/// A track has started or ended, so the next apply has to arrange how the timelines are mixed.
		bool haveTracksChanged(AnimationState &state);
		/// The position of the track when it was applied last, -1 if it was not applied yet.
		float getTrackLast(TrackEntry &track);
		/// The rotation directions that are recorded for every timeline when mixing, see TrackEntry::resetRotationDirections.
		Vector<float> &getRotationDirections(TrackEntry &track);

		/// Whether the track was applied already
		bool wasApplied(TrackEntry &track);
		/// Whether playing from lastTime to time sends a completion. Returns true if it is not certain. The conditions are those of
		/// AnimationState::queueEvents.
		bool mayComplete(TrackEntry &track, float lastTime, float time);

		/// Settings of a track that the game can change at any time and apply reads
		struct TrackSettings {
			float numbers[12];
			bool flags[2];
			MixBlend blend;

			explicit TrackSettings(TrackEntry &track);
			bool operator==(const TrackSettings &other) const;
			/// The current settings of the track are from. Changes those that differ to the ones here.
			void replace(const TrackSettings &from, TrackEntry &track) const;
		};

		/// An animation that only has the event timelines of another one without owning them. Use destroyEventsOnly to destroy it.
		Animation *createEventsOnly(Animation &animation);
		void destroyEventsOnly(Animation *events);

		/// The keyframes of a timeline: getFrameEntries numbers each, the first is the time.
		Vector<float> &getFrames(Timeline &timeline);
		size_t getFrameEntries(Timeline &timeline);
		Vector<float> &getCurves(CurveTimeline &timeline);
		/// A timeline that only controls the color of a slot
		bool isColorTimeline(Timeline &timeline);

		/// The value of a property as bits. Every property uses different places, those that are not used are 0.
		struct PropertyBits {
			uint32_t words[3] = {0, 0, 0};

			bool operator==(const PropertyBits &other) const { return words[0] == other.words[0] && words[1] == other.words[1] && words[2] == other.words[2]; }
		};
		/// The properties that the timeline controls. MAX_PROPERTIES at most, returns 0 if there are more.
		const size_t MAX_PROPERTIES = 4;
		size_t getProperties(Timeline &timeline, PropertyId (&properties)[MAX_PROPERTIES]);
		/// Whether readProperty can read the property
		bool isReadable(PropertyId property);
		PropertyBits readProperty(Skeleton &skeleton, PropertyId property);
	}
}

#endif
