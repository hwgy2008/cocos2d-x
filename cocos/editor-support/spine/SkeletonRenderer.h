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

#ifndef SPINE_SKELETONRENDERER_H_
#define SPINE_SKELETONRENDERER_H_

#include <spine/SpineInternals.h>
#include <spine/PlayMode.h>
#include <spine/SpinePlayback.h>
#include "cocos2d.h"
#include <spine/playback/DrawScheduler.h>
#include <spine/playback/PosePlayer.h>
#include <spine/playback/WorldTransform.h>
#include <spine/spine.h>

namespace spine {

	namespace playback {
		class AnimationTimelines;
		class SkeletonTimelines;
		class StoredDrawList;
	}

	class AttachmentVertices;
	class DrawMethod;
	class NodeScheduler;
	class SpotCheck;
	class TwoColorTrianglesCommand;
	enum class Demand;

	/* Draws a skeleton. */
	class SkeletonRenderer : public cocos2d::Node, public cocos2d::BlendProtocol {
	public:
		CREATE_FUNC(SkeletonRenderer);
		static SkeletonRenderer *createWithSkeleton(Skeleton *skeleton, bool ownsSkeleton = false, bool ownsSkeletonData = false);
		static SkeletonRenderer *createWithData(SkeletonData *skeletonData, bool ownsSkeletonData = false);
		/// Returns null if the file or an image it uses cannot be read, the reason is in the log.
		static SkeletonRenderer *createWithFile(const std::string &skeletonDataFile, Atlas *atlas, float scale = 1);
		static SkeletonRenderer *createWithFile(const std::string &skeletonDataFile, const std::string &atlasFile, float scale = 1);

		void update(float deltaTime) override;
		using cocos2d::Node::visit;
		void visit(cocos2d::Renderer *renderer, const cocos2d::Mat4 &parentTransform, uint32_t parentFlags) override;
		void draw(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags) override;
		cocos2d::Rect getBoundingBox() const override;
		void onEnter() override;
		void onExit() override;

		Skeleton *getSkeleton() const;

		void setTimeScale(float scale);
		float getTimeScale() const;

		/*  */
		void setDebugSlotsEnabled(bool enabled);
		bool getDebugSlotsEnabled() const;

		void setDebugBonesEnabled(bool enabled);
		bool getDebugBonesEnabled() const;

		void setDebugMeshesEnabled(bool enabled);
		bool getDebugMeshesEnabled() const;

		void setDebugBoundingRectEnabled(bool enabled);
		bool getDebugBoundingRectEnabled() const;

		// --- Convenience methods for common Skeleton_* functions.
		void updateWorldTransform();

		void setToSetupPose();
		void setBonesToSetupPose();
		void setSlotsToSetupPose();

		/* Returns 0 if the bone was not found. */
		Bone *findBone(const std::string &boneName) const;
		/* Returns 0 if the slot was not found. */
		Slot *findSlot(const std::string &slotName) const;

		/* Sets the skin used to look up attachments not found in the SkeletonData defaultSkin. Attachments from the new skin are
		 * attached if the corresponding attachment from the old skin was attached.
		 * @param skin May be empty string ("") for no skin.*/
		void setSkin(const std::string &skinName);
		/** @param skin May be 0 for no skin.*/
		void setSkin(const char *skinName);

		/* Returns 0 if the slot or attachment was not found. */
		Attachment *getAttachment(const std::string &slotName, const std::string &attachmentName) const;
		/* Returns false if the slot or attachment was not found.
		 * @param attachmentName May be empty string ("") for no attachment. */
		bool setAttachment(const std::string &slotName, const std::string &attachmentName);
		/* @param attachmentName May be 0 for no attachment. */
		bool setAttachment(const std::string &slotName, const char *attachmentName);

		/* Enables/disables two color tinting for this instance. May break batching */
		void setTwoColorTint(bool enabled);
		/* Whether two color tinting is enabled */
		bool isTwoColorTint();

		/// Sets how this node is turned into draw commands. Can be changed at any time, takes effect with the next draw.
		void setPlayMode(PlayMode mode);
		PlayMode getPlayMode() const;
		/// The mode that was used by the last draw. If it is not the one that was set, reason tells why.
		PlayStatus getPlayStatus() const;

		/// The mode of nodes that are created from now on, PlayMode::Exact in the beginning. Existing nodes are not affected.
		static void setDefaultPlayMode(PlayMode mode);
		static PlayMode getDefaultPlayMode();

		/// How many threads compute skeletons, including the main thread. 1 means that only the main thread does. The default is the number of
		/// processor cores, but 4 at most.
		/// The number of cores is also the upper limit. A number less than 1 counts as 1 and is logged. Takes effect with the next frame. If the
		/// system cannot provide that many threads, those that it can are used.
		static void setThreadCount(int count);
		static int getThreadCount();
		/// Totals since the number of threads was changed: batches that were split between threads, skeletons that were computed, and skeletons that
		/// used the result of another.
		static playback::DrawScheduler::Statistics getParallelStatistics();

		/// Checks in production whether results are correct: on average, one of interval draws uses the original code, and the bytes are compared with
		/// what would have been drawn.
		/// If they differ, report is called with the skeleton, the animation, the time and the first difference. With an interval of 0, which is the
		/// default, nothing is checked.
		/// Only checks nodes with PlayMode::Exact. The picture does not change, and a check costs about as much as computing one skeleton.
		static void setSpotCheck(int interval, const std::function<void(const std::string &)> &report);

		void setParallelPolicy(ParallelPolicy policy);
		ParallelPolicy getParallelPolicy() const;
		/// Why this node does not take part in computing on several threads now.
		ParallelBlocker getParallelBlocker() const;

		/// Reads the current world transform of a bone, which is its position, rotation and scale relative to this node. Returns false if there is no
		/// such bone.
		/// Unlike findBone, this does not exclude the node from computing on several threads.
		bool getBoneWorldTransform(const std::string &boneName, cocos2d::AffineTransform &transform) const;

		/// Makes the world transform reflect the last update and invalidates the draw content that was computed.
		/// With the policy Always, call this before the skeleton is read or changed through a pointer. Not needed otherwise.
		void syncPose();

		/* Sets the vertex effect to be used, set to 0 to disable vertex effects */
		/// The effect calls code of the game for every vertex, which can be different in every frame. So such nodes are drawn with the original code
		/// and do not take part in computing on several threads.
		void setVertexEffect(VertexEffect *effect);

		/* Sets the range of slots that should be rendered. Use -1, -1 to clear the range */
		void setSlotsRange(int startSlotIndex, int endSlotIndex);

		// --- BlendProtocol
		void setBlendFunc(const cocos2d::BlendFunc &blendFunc) override;
		const cocos2d::BlendFunc &getBlendFunc() const override;
		void setOpacityModifyRGB(bool value) override;
		bool isOpacityModifyRGB() const override;

		CC_CONSTRUCTOR_ACCESS : SkeletonRenderer();
		SkeletonRenderer(Skeleton *skeleton, bool ownsSkeleton = false, bool ownsSkeletonData = false, bool ownsAtlas = false);
		SkeletonRenderer(SkeletonData *skeletonData, bool ownsSkeletonData = false);
		SkeletonRenderer(const std::string &skeletonDataFile, Atlas *atlas, float scale = 1);
		SkeletonRenderer(const std::string &skeletonDataFile, const std::string &atlasFile, float scale = 1);

		virtual ~SkeletonRenderer();

		void initWithSkeleton(Skeleton *skeleton, bool ownsSkeleton = false, bool ownsSkeletonData = false, bool ownsAtlas = false);
		void initWithData(SkeletonData *skeletonData, bool ownsSkeletonData = false);
		void initWithJsonFile(const std::string &skeletonDataFile, Atlas *atlas, float scale = 1);
		void initWithJsonFile(const std::string &skeletonDataFile, const std::string &atlasFile, float scale = 1);
		void initWithBinaryFile(const std::string &skeletonDataFile, Atlas *atlas, float scale = 1);
		void initWithBinaryFile(const std::string &skeletonDataFile, const std::string &atlasFile, float scale = 1);

		virtual void initialize();

	protected:
		/// Called when the game may get a pointer to the skeleton data. Its content can be changed at any time then, so previous results cannot be
		/// used any more.
		void exposeData() const;
		/// Finishes the pose updates and the world transform that were put off. Has to be called before the pose or the world transform is read.
		void finishPose() const;
		/// Has to be called before the pose is changed: finishes what was put off, and the pose is not assumed to come from the animation any more.
		void beginPoseEdit() const;
		/// Only advancing the animation changes the pose, so it can be put off until drawing and computed with the world transform.
		bool canDeferPose() const;
		/// The groups of timelines of an animation, null if it is not one of the skeleton data. Only call this if canDeferPose returns true.
		/// startsOver means that the animation has looped to its start.
		playback::AnimationTimelines *findTimelines(Animation &animation, bool startsOver);
		/// Records a pose update that is put off and then calls notify to send the events. What listeners read is the same as with the original code.
		void deferPose(playback::AnimationTimelines &timelines, float lastTime, float time, float deltaTime, const std::function<void()> &notify);
		/// Records an AnimationState::apply that is put off, for mixing and several tracks. Returns false if it cannot be put off. Call beginPoseEdit
		/// before.
		bool deferApply(AnimationState &state, float deltaTime);
		/// If an update that was put off needs the animation state, it is applied now. Has to be called before a track is added.
		void beginStateEdit() const { _pose.applyState(*_skeleton); }
		/// Applies the pose updates that were put off, the world transform is still put off. Has to be called before a track is cleared, because the
		/// game may destroy the animation right after that.
		void finishPoseUpdate() const;
		/// Called after the pose was updated: puts off the world transform until drawing if possible, or else computes it at once.
		void updateWorldTransformLater();

		/// A rough identifier of the pose. Only nodes with the same one are compared to share the result. 0 means that it does not take part.
		virtual uint64_t getPoseHint() const { return 0; }
		virtual bool hasPostUpdateListener() const { return false; }
		/// Whether the pose is just an animation at some time. If so, returns PlayReason::None and gives both.
		virtual PlayReason getSingleAnimation(Animation *&animation, float &time) const { return PlayReason::NoAnimation; }
		/// The last draw did not need the world transform, so it was not computed.
		bool avoidsWorldTransform() const { return _avoidsWorldTransform; }
		/// Gives the animation and the time if the current pose is just that.
		bool getMoment(Animation *&animation, float &time) const { return _pose.getMoment(animation, time); }
		/// The playback state for the report of a check
		virtual std::string describePlayback() const { return std::string(); }
		/// If a subclass does not access _skeleton directly, override this and return true. Then it takes part in computing on several threads like
		/// any other node.
		virtual bool usesOnlyNodeInterface() const { return false; }
		/// Whether the pose will be updated before the next draw. What is computed in advance would be invalid then, so it is not computed.
		virtual bool willUpdateInDraw() const { return false; }

		void setSkeletonData(SkeletonData *skeletonData, bool ownsSkeletonData);
		void setupGLProgramState(bool twoColorTintEnabled);
		virtual void drawDebug(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags);

		bool _ownsSkeletonData = false;
		bool _ownsSkeleton = false;
		bool _ownsAtlas = false;
		Atlas *_atlas;
		AttachmentLoader *_attachmentLoader;
		cocos2d::CustomCommand _debugCommand;
		cocos2d::BlendFunc _blendFunc = cocos2d::BlendFunc::ALPHA_PREMULTIPLIED;
		bool _premultipliedAlpha = true;
		/// Null if only create() was called without skeleton data. The node neither updates nor draws then.
		Skeleton *_skeleton = nullptr;
		float _timeScale;
		bool _debugSlots;
		bool _debugBones;
		bool _debugMeshes;
		bool _debugBoundingRect;
		SkeletonClipping *_clipper = nullptr;
		VertexEffect *_effect = nullptr;
		cocos2d::Rect _boundingRect;

		int _startSlotIndex;
		int _endSlotIndex;
		bool _twoColorTint = false;

        Pool<AttachmentVertices*> _verticesPool;
		PlayMode _playMode;

	private:
		friend class DrawMethod;
		friend class NodeScheduler;
		friend class SpinePlayback;

		/// The draw content that was computed last, and its input
		struct Result {
			playback::DrawResult content;
			playback::DrawInput input;
			unsigned int frame = 0;
			bool isValid = false;
			/// The content comes from the cache
			bool isCached = false;
			/// The world transform was computed from the pose along with this result, so computing it again would not change it.
			/// False after only the pose was changed without updating the world transform, for example by setToSetupPose: the original code uses the
			/// old world transform for drawing as well.
			bool isWorldFromPose = false;
			/// After pose and input have not changed for two frames, the content is kept until they do. There is no kept if only the bounds were
			/// computed.
			bool isKept = false, shouldKeep = false;
			std::shared_ptr<const playback::StoredDrawList> kept;
		};

		/// Uses the config of this skeleton file. If it wants shared data and loading succeeds, the node is initialized and this returns true.
		bool initWithConfig(const std::string &skeletonDataFile, const std::string &atlasFile, float scale, bool isJson);
		/// Initializes the node with skeleton data that was read. If there is none, this is logged, the node has no skeleton and the create function
		/// returns null.
		void acceptLoaded(SkeletonData *skeletonData, const String &error);

		/// Whether the pose can be put off until drawing, without considering the number of threads and the PlayMode.
		ParallelBlocker getAccessBlocker() const;
		/// The content that was computed is not valid any more.
		void invalidateResult() const;
		/// Nobody else can reach the skeleton data, so its content does not change.
		bool isDataSealed() const;
		void dropKeptResult() const;
		/// Called before a pointer is handed out.
		void exposePose() const;
		/// If another node owns the skeleton, makes that node finish the world transform first.
		void finishExternalPose() const;
		/// The content of the skeleton data was changed, so everything that was computed from it is invalid.
		void invalidateDataUsers();
		/// Releases everything that refers to the skeleton data, because the data may be released before the node.
		void releaseDataUsers();

		playback::DrawInput getDrawInput() const;
		bool hasValidResult(const playback::DrawInput &input, unsigned int frame) const;
		/// Fills in what this node needs from this batch. Returns false if nothing has to be computed. isCurrent means that this node is being drawn,
		/// then demand decides.
		/// Otherwise it depends on whether the node will probably be drawn in this frame.
		bool describeRequest(playback::DrawRequest &request, Demand demand, bool isCurrent, unsigned int frame);
		void acceptResult(const playback::DrawRequest &request, unsigned int frame);
		/// Makes sure that _result is the draw content of this frame.
		void computeContent(unsigned int frame);

		/// If check is not null, it also gets every slot that is submitted.
		void drawOriginal(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, SpotCheck *check = nullptr);
		void drawContent(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, unsigned int frame);
		void submitContent(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags);
		/// Draws with the original code and compares that with the content that was computed in this frame.
		void drawAndCheck(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags, SpotCheck &check);
		/// The program state for drawing, null for the default one.
		cocos2d::backend::ProgramState *getShaderState() const { return _programState; }
		/// Draws with the original code, without computing draw content in batches.
		bool usesOriginalFlow() const {
			if (_effect) return true;
			return _playMode == PlayMode::Original;
		}
		void drawDebugIfEnabled(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, uint32_t transformFlags);
		bool hasDebugDraw() const { return _debugBoundingRect || _debugSlots || _debugBones || _debugMeshes; }
		/// Two color commands are batched with the two color nodes that follow. If the next node cannot be batched, this requests to submit after
		/// lastCommand.
		void requestTwoColorFlush(TwoColorTrianglesCommand *lastCommand);

		/// The file name if the node was created from a file, only used for reports
		std::string _resourceName;
		/// If this is not null, it owns the skeleton data and the atlas
		std::shared_ptr<SharedSkeletonData> _sharedData;

		/// The method if the mode is not exact, null otherwise
		std::unique_ptr<DrawMethod> _method;
		float _maxErrorPixels = 0.5f;
		/// How many pixels one unit of the skeleton covers at most, 0 if it has not been drawn yet
		float _pixelsPerUnit = 0;
		/// Whether _method submitted its own commands the last time
		bool _isDrawnByMethod = false;
		bool _avoidsWorldTransform = false;

		ParallelPolicy _parallelPolicy = ParallelPolicy::Auto;
		/// The world transform was not computed yet from the pose of the last update
		mutable bool _worldPending = false;
		/// Listeners are being called. As with the original code, the pose is already the new one during that and the world transform is still the
		/// previous one.
		bool _isNotifying = false;
		/// Pose updates that were put off
		mutable playback::PosePlayer _pose;
		mutable playback::WorldTransform _world;
		/// Not null after getTimelines was used, shared by nodes with the same skeleton data
		std::shared_ptr<playback::SkeletonTimelines> _timelines;
		mutable bool _pointerExposed = false;
		mutable bool _dataExposed = false;
		/// Whether it is SkeletonRenderer or SkeletonAnimation and no other subclass: 0 yes, 1 no, -1 not known yet
		mutable signed char _isSubclass = -1;

		mutable Result _result;
		/// Used to estimate whether this node will be drawn in this frame and whether it will be outside of the screen. A wrong estimate only makes it
		/// slower.
		unsigned int _lastDrawnFrame = 0;
		bool _justEntered = false;
		bool _hasReportedMissingRegion = false;
		bool _wasCulled = false;

		/// The positions in the two lists of NodeScheduler, -1 if it is not in there
		int _schedulerIndex = -1;
		int _staleIndex = -1;
	};

}// namespace spine

#endif /* SPINE_SKELETONRENDERER_H_ */
