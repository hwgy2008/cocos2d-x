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

#include <spine/DrawMethod.h>
#include <spine/DrawSupport.h>
#include <spine/Extension.h>
#include <spine/NodeScheduler.h>
#include <spine/SharedSkeletonData.h>
#include <spine/playback/AnimationTimelines.h>
#include <spine/playback/SkeletonPose.h>
#include <spine/playback/StoredDrawList.h>
#include <spine/spine-cocos2dx.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <typeinfo>

USING_NS_CC;

namespace spine {

	namespace {
		Cocos2dTextureLoader textureLoader;

		int computeTotalCoordCount(Skeleton &skeleton, int startSlotIndex, int endSlotIndex);
		cocos2d::Rect computeBoundingRect(const float *coords, int vertexCount);
		void interleaveCoordinates(float *dst, const float *src, int vertexCount, int dstStride);
		void transformWorldVertices(float *dstCoord, int coordCount, Skeleton &skeleton, int startSlotIndex, int endSlotIndex);
		Color4B ColorToColor4B(const Color &color);
		bool slotIsOutRange(Slot &slot, int startSlotIndex, int endSlotIndex);
		bool nothingToDraw(Slot &slot, int startSlotIndex, int endSlotIndex);

		/// Lets the vertex effect change vertices that were filled already. light and dark are the colors before rounding, every vertex starts from
		/// them.
		void applyEffect(VertexEffect &effect, V3F_C4B_T2F *vertices, int count, const Color &light) {
			Color unused;
			for (V3F_C4B_T2F *vertex = vertices; vertex != vertices + count; ++vertex) {
				Color copy = light;
				effect.transform(vertex->vertices.x, vertex->vertices.y, vertex->texCoords.u, vertex->texCoords.v, copy, unused);
				vertex->colors = ColorToColor4B(copy);
			}
		}
		void applyEffect(VertexEffect &effect, V3F_C4B_C4B_T2F *vertices, int count, const Color &light, const Color &dark) {
			for (V3F_C4B_C4B_T2F *vertex = vertices; vertex != vertices + count; ++vertex) {
				Color lightCopy = light, darkCopy = dark;
				effect.transform(vertex->position.x, vertex->position.y, vertex->texCoords.u, vertex->texCoords.v, lightCopy, darkCopy);
				vertex->color = ColorToColor4B(lightCopy);
				vertex->color2 = ColorToColor4B(darkCopy);
			}
		}

		PlayMode defaultPlayMode = PlayMode::Exact;

		// Vertices are written float by float, this makes sure that it matches the format of the engine.
		const size_t FLOAT_SIZE = sizeof(float);
		static_assert(sizeof(V3F_C4B_T2F) == 6 * FLOAT_SIZE && offsetof(V3F_C4B_T2F, vertices) == 0 && offsetof(V3F_C4B_T2F, colors) == 3 * FLOAT_SIZE && offsetof(V3F_C4B_T2F, texCoords) == 4 * FLOAT_SIZE, "the format of vertices with one color has changed");
		static_assert(sizeof(V3F_C4B_C4B_T2F) == 7 * FLOAT_SIZE && offsetof(V3F_C4B_C4B_T2F, position) == 0 && offsetof(V3F_C4B_C4B_T2F, color) == 3 * FLOAT_SIZE && offsetof(V3F_C4B_C4B_T2F, color2) == 4 * FLOAT_SIZE && offsetof(V3F_C4B_C4B_T2F, texCoords) == 5 * FLOAT_SIZE, "the format of vertices with two colors has changed");

	}// namespace

// C Variable length array
#ifdef _MSC_VER
// VLA not supported, use _malloca
#define VLA(type, arr, count) \
	type *arr = static_cast<type *>(_malloca(sizeof(type) * count))
#define VLA_FREE(arr) \
	do { _freea(arr); } while (false)
#else
#define VLA(type, arr, count) \
	type arr[count]
#define VLA_FREE(arr)
#endif

	SkeletonRenderer *SkeletonRenderer::createWithSkeleton(Skeleton *skeleton, bool ownsSkeleton, bool ownsSkeletonData) {
		SkeletonRenderer *node = new SkeletonRenderer(skeleton, ownsSkeleton, ownsSkeletonData);
		node->autorelease();
		return node;
	}

	SkeletonRenderer *SkeletonRenderer::createWithData(SkeletonData *skeletonData, bool ownsSkeletonData) {
		SkeletonRenderer *node = new SkeletonRenderer(skeletonData, ownsSkeletonData);
		node->autorelease();
		return node;
	}

	SkeletonRenderer *SkeletonRenderer::createWithFile(const std::string &skeletonDataFile, Atlas *atlas, float scale) {
		SkeletonRenderer *node = new SkeletonRenderer(skeletonDataFile, atlas, scale);
		node->autorelease();
		return node->_skeleton ? node : nullptr;
	}

	SkeletonRenderer *SkeletonRenderer::createWithFile(const std::string &skeletonDataFile, const std::string &atlasFile, float scale) {
		SkeletonRenderer *node = new SkeletonRenderer(skeletonDataFile, atlasFile, scale);
		node->autorelease();
		return node->_skeleton ? node : nullptr;
	}

	void SkeletonRenderer::initialize() {
		_clipper = new (__FILE__, __LINE__) SkeletonClipping();

		_blendFunc = BlendFunc::ALPHA_PREMULTIPLIED;
		setOpacityModifyRGB(true);

		setTwoColorTint(false);

		_skeleton->setToSetupPose();
		_skeleton->updateWorldTransform();
	}

	void SkeletonRenderer::setupGLProgramState(bool twoColorTintEnabled) {
	}

	void SkeletonRenderer::setSkeletonData(SkeletonData *skeletonData, bool ownsSkeletonData) {
		_skeleton = new (__FILE__, __LINE__) Skeleton(skeletonData);
		_ownsSkeletonData = ownsSkeletonData;
	}

	SkeletonRenderer::SkeletonRenderer()
		: _atlas(nullptr), _attachmentLoader(nullptr), _timeScale(1), _debugSlots(false), _debugBones(false), _debugMeshes(false), _debugBoundingRect(false), _startSlotIndex(0), _endSlotIndex(std::numeric_limits<int>::max()), _playMode(PlayMode::Exact) {
		setPlayMode(defaultPlayMode);
	}

	SkeletonRenderer::SkeletonRenderer(Skeleton *skeleton, bool ownsSkeleton, bool ownsSkeletonData, bool ownsAtlas)
		: _atlas(nullptr), _attachmentLoader(nullptr), _timeScale(1), _debugSlots(false), _debugBones(false), _debugMeshes(false), _debugBoundingRect(false), _startSlotIndex(0), _endSlotIndex(std::numeric_limits<int>::max()), _playMode(PlayMode::Exact) {
		setPlayMode(defaultPlayMode);
		initWithSkeleton(skeleton, ownsSkeleton, ownsSkeletonData, ownsAtlas);
	}

	SkeletonRenderer::SkeletonRenderer(SkeletonData *skeletonData, bool ownsSkeletonData)
		: _atlas(nullptr), _attachmentLoader(nullptr), _timeScale(1), _debugSlots(false), _debugBones(false), _debugMeshes(false), _debugBoundingRect(false), _startSlotIndex(0), _endSlotIndex(std::numeric_limits<int>::max()), _playMode(PlayMode::Exact) {
		setPlayMode(defaultPlayMode);
		initWithData(skeletonData, ownsSkeletonData);
	}

	SkeletonRenderer::SkeletonRenderer(const std::string &skeletonDataFile, Atlas *atlas, float scale)
		: _atlas(nullptr), _attachmentLoader(nullptr), _timeScale(1), _debugSlots(false), _debugBones(false), _debugMeshes(false), _debugBoundingRect(false), _startSlotIndex(0), _endSlotIndex(std::numeric_limits<int>::max()), _playMode(PlayMode::Exact) {
		setPlayMode(defaultPlayMode);
		initWithJsonFile(skeletonDataFile, atlas, scale);
	}

	SkeletonRenderer::SkeletonRenderer(const std::string &skeletonDataFile, const std::string &atlasFile, float scale)
		: _atlas(nullptr), _attachmentLoader(nullptr), _timeScale(1), _debugSlots(false), _debugBones(false), _debugMeshes(false), _debugBoundingRect(false), _startSlotIndex(0), _endSlotIndex(std::numeric_limits<int>::max()), _playMode(PlayMode::Exact) {
		setPlayMode(defaultPlayMode);
		initWithJsonFile(skeletonDataFile, atlasFile, scale);
	}

	SkeletonRenderer::~SkeletonRenderer() {
		NodeScheduler::getInstance().remove(*this);
		releaseDataUsers();
		if (_ownsSkeletonData && _skeleton) delete _skeleton->getData();
		if (_ownsSkeleton) delete _skeleton;
		_sharedData.reset();
		if (_ownsAtlas && _atlas) delete _atlas;
		if (_attachmentLoader) delete _attachmentLoader;
		delete _clipper;
	}

	void SkeletonRenderer::initWithSkeleton(Skeleton *skeleton, bool ownsSkeleton, bool ownsSkeletonData, bool ownsAtlas) {
		_skeleton = skeleton;
		_ownsSkeleton = ownsSkeleton;
		_ownsSkeletonData = ownsSkeletonData;
		_ownsAtlas = ownsAtlas;
		// The skeleton comes from outside, where pointers to it may be kept.
		_pointerExposed = true;
		initialize();
	}

	void SkeletonRenderer::initWithData(SkeletonData *skeletonData, bool ownsSkeletonData) {
		_dataExposed = true;
		_ownsSkeleton = true;
		setSkeletonData(skeletonData, ownsSkeletonData);
		initialize();
	}

	bool SkeletonRenderer::initWithConfig(const std::string &skeletonDataFile, const std::string &atlasFile, float scale, bool isJson) {
		const std::shared_ptr<const SpineConfig> config = SpinePlayback::findConfig(skeletonDataFile);
		if (!config) return false;
		setPlayMode(config->mode);
		_maxErrorPixels = config->maxErrorPixels;
		if (!config->shareData || atlasFile.empty()) return false;
		std::string error;
		_sharedData = SharedSkeletonData::load(skeletonDataFile, atlasFile, scale, isJson, error, config->compactKeys);
		if (!_sharedData) {
			CCLOGERROR("[spine] Error(LoadFailed): %s", error.c_str());
			return false;
		}
		if (!config->bakedFile.empty() && !_sharedData->loadBakedFile(config->bakedFile, error)) CCLOGERROR("[spine] Error(BadBakedFile): %s. It is sampled at run time instead", error.c_str());
		_ownsSkeleton = true;
		setSkeletonData(_sharedData->getData(), false);
		initialize();
		return true;
	}

	void SkeletonRenderer::acceptLoaded(SkeletonData *skeletonData, const String &error) {
		if (!skeletonData) {
			cocos2d::log("[spine] Error(LoadFailed): %s: %s", _resourceName.c_str(), error.isEmpty() ? "Error reading skeleton data." : error.buffer());
			CCASSERT(false, "Error reading skeleton data.");
			return;
		}
		_ownsSkeleton = true;
		setSkeletonData(skeletonData, true);
		initialize();
	}

	void SkeletonRenderer::initWithJsonFile(const std::string &skeletonDataFile, Atlas *atlas, float scale) {
		_resourceName = skeletonDataFile;
		initWithConfig(skeletonDataFile, std::string(), scale, true);
		_atlas = atlas;
		_attachmentLoader = new (__FILE__, __LINE__) Cocos2dAtlasAttachmentLoader(_atlas);

		SkeletonJson json(_attachmentLoader);
		json.setScale(scale);
		SkeletonData *skeletonData = json.readSkeletonDataFile(skeletonDataFile.c_str());
		acceptLoaded(skeletonData, json.getError());
	}

	void SkeletonRenderer::initWithJsonFile(const std::string &skeletonDataFile, const std::string &atlasFile, float scale) {
		_resourceName = skeletonDataFile;
		if (initWithConfig(skeletonDataFile, atlasFile, scale, true)) return;
		_atlas = new (__FILE__, __LINE__) Atlas(atlasFile.c_str(), &textureLoader, true);
		CCASSERT(_atlas, "Error reading atlas file.");

		_attachmentLoader = new (__FILE__, __LINE__) Cocos2dAtlasAttachmentLoader(_atlas);

		SkeletonJson json(_attachmentLoader);
		json.setScale(scale);
		SkeletonData *skeletonData = json.readSkeletonDataFile(skeletonDataFile.c_str());
		_ownsAtlas = true;
		acceptLoaded(skeletonData, json.getError());
	}

	void SkeletonRenderer::initWithBinaryFile(const std::string &skeletonDataFile, Atlas *atlas, float scale) {
		_resourceName = skeletonDataFile;
		initWithConfig(skeletonDataFile, std::string(), scale, false);
		_atlas = atlas;
		_attachmentLoader = new (__FILE__, __LINE__) Cocos2dAtlasAttachmentLoader(_atlas);

		SkeletonBinary binary(_attachmentLoader);
		binary.setScale(scale);
		SkeletonData *skeletonData = binary.readSkeletonDataFile(skeletonDataFile.c_str());
		acceptLoaded(skeletonData, binary.getError());
	}

	void SkeletonRenderer::initWithBinaryFile(const std::string &skeletonDataFile, const std::string &atlasFile, float scale) {
		_resourceName = skeletonDataFile;
		if (initWithConfig(skeletonDataFile, atlasFile, scale, false)) return;
		_atlas = new (__FILE__, __LINE__) Atlas(atlasFile.c_str(), &textureLoader, true);
		CCASSERT(_atlas, "Error reading atlas file.");

		_attachmentLoader = new (__FILE__, __LINE__) Cocos2dAtlasAttachmentLoader(_atlas);

		SkeletonBinary binary(_attachmentLoader);
		binary.setScale(scale);
		SkeletonData *skeletonData = binary.readSkeletonDataFile(skeletonDataFile.c_str());
		_ownsAtlas = true;
		acceptLoaded(skeletonData, binary.getError());
	}

	void SkeletonRenderer::update(float deltaTime) {
		Node::update(deltaTime);
	}

	void SkeletonRenderer::visit(Renderer *renderer, const Mat4 &parentTransform, uint32_t parentFlags) {
		if (_method) _method->beginVisit(parentTransform);
		Node::visit(renderer, parentTransform, parentFlags);
	}

	void SkeletonRenderer::draw(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags) {
		// Early exit if the skeleton is invisible.
		if (!_skeleton || getDisplayedOpacity() == 0 || _skeleton->getColor().a == 0) {
			return;
		}

		finishExternalPose();
		if (usesOriginalFlow()) {
			finishPose();
			drawOriginal(renderer, transform, transformFlags);
			return;
		}
		const unsigned int frame = NodeScheduler::getInstance().beginDraw();
		_pixelsPerUnit = getPixelsPerUnit(transform);
		_isDrawnByMethod = _method && _method->draw(renderer, transform, transformFlags, frame);
		if (_isDrawnByMethod) _avoidsWorldTransform = _method->getDemand() == Demand::Nothing;
		else drawContent(renderer, transform, transformFlags, frame);
		_lastDrawnFrame = frame;
	}

	void SkeletonRenderer::setThreadCount(int count) {
		NodeScheduler::getInstance().setThreadCount(count);
	}

	int SkeletonRenderer::getThreadCount() {
		return NodeScheduler::getInstance().getThreadCount();
	}

	playback::DrawScheduler::Statistics SkeletonRenderer::getParallelStatistics() {
		return NodeScheduler::getInstance().getStatistics();
	}

	void SkeletonRenderer::setSpotCheck(int interval, const std::function<void(const std::string &)> &report) {
		NodeScheduler::getInstance().getSpotCheck().configure(interval, report);
	}

	void SkeletonRenderer::setParallelPolicy(ParallelPolicy policy) {
		_parallelPolicy = policy;
	}

	ParallelPolicy SkeletonRenderer::getParallelPolicy() const {
		return _parallelPolicy;
	}

	ParallelBlocker SkeletonRenderer::getParallelBlocker() const {
		if (_parallelPolicy == ParallelPolicy::Never || getThreadCount() < 2) return ParallelBlocker::Disabled;
		if (usesOriginalFlow()) return ParallelBlocker::OriginalMode;
		return getAccessBlocker();
	}

	ParallelBlocker SkeletonRenderer::getAccessBlocker() const {
		if (_schedulerIndex < 0) return ParallelBlocker::NotRunning;
		if (!_ownsSkeleton) return ParallelBlocker::ExternalSkeleton;
		if (_isSubclass < 0) _isSubclass = typeid(*this) != typeid(SkeletonAnimation) && typeid(*this) != typeid(SkeletonRenderer);
		if (_parallelPolicy == ParallelPolicy::Always) return ParallelBlocker::None;
		if (_isSubclass && !usesOnlyNodeInterface()) return ParallelBlocker::Subclass;
		if (_pointerExposed) return ParallelBlocker::PointerExposed;
		if (hasPostUpdateListener()) return ParallelBlocker::PostUpdateListener;
		return ParallelBlocker::None;
	}

	void SkeletonRenderer::finishPose() const {
		if (!_worldPending && !_pose.isPending()) return;
		if (!_isNotifying) _pose.apply(*_skeleton);
		else _pose.applyPrevious(*_skeleton);
		if (_worldPending) {
			_worldPending = false;
			_world.update(*_skeleton);
		}
		if (_isNotifying) _pose.apply(*_skeleton);
	}

	void SkeletonRenderer::finishPoseUpdate() const {
		// While listeners are called, the last world transform has to be computed before this pose is applied.
		if (_isNotifying) finishPose();
		else _pose.apply(*_skeleton);
	}

	void SkeletonRenderer::beginPoseEdit() const {
		finishPose();
		_pose.disturb();
	}

	bool SkeletonRenderer::canDeferPose() const {
		return !usesOriginalFlow() && getAccessBlocker() == ParallelBlocker::None;
	}

	playback::AnimationTimelines *SkeletonRenderer::findTimelines(Animation &animation, bool startsOver) {
		SkeletonData &data = *_skeleton->getData();
		if (!_timelines) _timelines = playback::SharedPerData<playback::SkeletonTimelines>::acquire(&data);
		// The skeleton data does not change if nobody else can reach it.
		if (isDataSealed()) return _timelines->find(data, animation, false);
		// The game may change keyframes before it plays the animation, so this is checked whenever it starts and at the start of every loop.
		if (startsOver) _pose.recheck();
		Animation *current = nullptr;
		float time = 0;
		const bool isContinuing = !startsOver && _pose.getMoment(current, time) && current == &animation;
		return _timelines->find(data, animation, !isContinuing);
	}

	void SkeletonRenderer::deferPose(playback::AnimationTimelines &timelines, float lastTime, float time, float deltaTime, const std::function<void()> &notify) {
		struct Notifying {
			SkeletonRenderer &node;
			explicit Notifying(SkeletonRenderer &owner) : node(owner) { node._isNotifying = true; }
			~Notifying() {
				node._isNotifying = false;
				// With the cache, the last pose update was never applied. No listener has read it, so it is not needed any more.
				if (node._pose.dropPrevious(*node._skeleton)) NodeScheduler::getInstance().countDroppedPose();
			}
		};
		_pose.schedule(timelines, lastTime, time, deltaTime);
		NodeScheduler::getInstance().countDeferredPose(_pose.isSettled());
		const Notifying notifying(*this);
		notify();
	}

	void SkeletonRenderer::finishExternalPose() const {
		const NodeScheduler &scheduler = NodeScheduler::getInstance();
		if (_ownsSkeleton || !scheduler.lendsPendingSkeleton()) return;
		for (SkeletonRenderer *node : scheduler.getNodes())
			if (node->_skeleton == _skeleton) node->finishPose();
	}

	bool SkeletonRenderer::deferApply(AnimationState &state, float deltaTime) {
		// Without other threads it is no use to put it off.
		if (getParallelBlocker() != ParallelBlocker::None) return false;
		SkeletonData &data = *_skeleton->getData();
		if (!_timelines) _timelines = playback::SharedPerData<playback::SkeletonTimelines>::acquire(&data);
		// As in findTimelines, the game may have changed the animation before playing it.
		const playback::StateApply::Source source = {data, *_timelines, !isDataSealed() && api::haveTracksChanged(state)};
		if (!_pose.schedule(state, deltaTime, source)) return false;
		NodeScheduler::getInstance().countDeferredPose(false);
		return true;
	}

	void SkeletonRenderer::updateWorldTransformLater() {
		invalidateResult();
		_worldPending = true;
		const ParallelBlocker blocker = _method && _method->mayAvoidWorldTransform() ? getAccessBlocker() : getParallelBlocker();
		if (blocker != ParallelBlocker::None || hasPostUpdateListener()) {
			finishPose();
			return;
		}
		if (_pointerExposed) NodeScheduler::getInstance().setLendsPendingSkeleton();
	}

	void SkeletonRenderer::exposePose() const {
		exposeData();
		beginPoseEdit();
		invalidateResult();
		_pointerExposed = true;
	}

	void SkeletonRenderer::syncPose() {
		if (_method) _method->onPoseEdited();
		beginPoseEdit();
		invalidateResult();
	}

	bool SkeletonRenderer::getBoneWorldTransform(const std::string &boneName, AffineTransform &transform) const {
		finishExternalPose();
		finishPose();
		Bone *bone = _skeleton->findBone(boneName.c_str());
		if (!bone) return false;
		auto &pose = *bone;
		transform = AffineTransformMake(pose.getA(), pose.getC(), pose.getB(), pose.getD(), pose.getWorldX(), pose.getWorldY());
		return true;
	}

	bool SkeletonRenderer::isDataSealed() const {
		if (_sharedData) return !_sharedData->isExposed();
		return !_dataExposed && _ownsSkeletonData && _ownsAtlas;
	}

	void SkeletonRenderer::exposeData() const {
		_dataExposed = true;
		if (_sharedData) _sharedData->setExposed();
	}

	void SkeletonRenderer::invalidateDataUsers() {
		// An animation that was removed from the skeleton data must not be applied.
		Animation *animation = nullptr;
		float time = 0;
		if (_pose.getMoment(animation, time) && !api::contains(_skeleton->getData()->getAnimations(), animation)) _pose.forget();
		_pose.distrust();
		beginPoseEdit();
		_pose.forget();
		_timelines.reset();
		invalidateResult();
		if (_method) _method->release();
	}

	void SkeletonRenderer::releaseDataUsers() {
		_result.isValid = false;
		dropKeptResult();
		_pose.forget();
		_world.release();
		_timelines.reset();
		if (_method) _method->release();
	}

	PlayStatus SkeletonRenderer::getPlayStatus() const {
		PlayStatus status = {_playMode, _playMode, PlayReason::None};
		if (!_method) return status;
		status.reason = _method->getReason();
		if (!_isDrawnByMethod) status.active = _result.isCached ? PlayMode::Cached : PlayMode::Exact;
		return status;
	}

	void SkeletonRenderer::setPlayMode(PlayMode mode) {
		if (_playMode == mode) return;
		_playMode = mode;
		if (_method) _method->release();
		_method = DrawMethod::create(mode, *this);
		_isDrawnByMethod = _avoidsWorldTransform = false;
		// The previous content may come from the cache.
		invalidateResult();
	}

	playback::DrawInput SkeletonRenderer::getDrawInput() const {
		const Color3B displayedColor = getDisplayedColor();
		playback::DrawInput input;
		input.skeleton = _skeleton;
		input.startSlotIndex = _startSlotIndex;
		input.endSlotIndex = _endSlotIndex;
		input.tint.set(displayedColor.r / 255.f, displayedColor.g / 255.f, displayedColor.b / 255.f, getDisplayedOpacity() / 255.f);
		input.premultipliedAlpha = _premultipliedAlpha;
		input.twoColorTint = const_cast<SkeletonRenderer *>(this)->isTwoColorTint();
		return input;
	}

	// ---- Draw content

	void SkeletonRenderer::invalidateResult() const {
		_result.isValid = false;
		dropKeptResult();
		NodeScheduler::getInstance().markStale(*const_cast<SkeletonRenderer *>(this));
	}

	void SkeletonRenderer::dropKeptResult() const {
		if (!_result.isKept) return;
		_result.isKept = false;
		NodeScheduler::getInstance().releaseLater(_result.kept);
		_result.kept.reset();
	}

	bool SkeletonRenderer::hasValidResult(const playback::DrawInput &input, unsigned int frame) const {
		return _result.isValid && (_result.frame == frame || (_result.isKept && isDataSealed())) && isSameInput(_result.input, input);
	}

	bool SkeletonRenderer::describeRequest(playback::DrawRequest &request, Demand demand, bool isCurrent, unsigned int frame) {
		if (!isCurrent) {
			if (!_skeleton || getParallelBlocker() != ParallelBlocker::None || willUpdateInDraw()) return false;
			const bool isLikelyDrawn = (_lastDrawnFrame == frame || _lastDrawnFrame + 1 == frame || _justEntered) && isVisible() && getDisplayedOpacity() != 0 && _skeleton->getColor().a != 0;
			demand = !isLikelyDrawn ? Demand::World : _method ? _method->getDemand() : Demand::Content;
			if (demand == Demand::Nothing || (demand == Demand::World && (!_worldPending || _avoidsWorldTransform))) return false;
		}
		request.draw = demand == Demand::Content;
		if (request.draw) {
			request.input = getDrawInput();
			if (!isCurrent && hasValidResult(request.input, frame)) return false;
			request.limits = getBatchLimits(request.input.twoColorTint);
			request.boundsOnly = _wasCulled;
			request.result = &_result.content;
			_justEntered = false;
			// The content is still valid since it was computed, so the pose was not updated. Most likely it will not be in the next frame either.
			_result.shouldKeep = _result.isValid && isSameInput(_result.input, request.input) && isDataSealed() && getParallelBlocker() == ParallelBlocker::None;
			if (_method) _method->prepare(request, frame);
		} else
			request.input.skeleton = _skeleton;
		request.updateWorld = _worldPending && !request.cached;
		request.pose = &_pose;
		request.world = &_world;
		if (request.updateWorld && request.draw) {
			request.poseHint = getPoseHint();
			request.shareable = request.poseHint != 0;
		}
		return true;
	}

	void SkeletonRenderer::acceptResult(const playback::DrawRequest &request, unsigned int frame) {
		if (request.worldReady) _worldPending = false;
		if (!request.draw) return;
		dropKeptResult();
		if (_result.shouldKeep) {
			_result.isKept = true;
			if (_result.content.built) {
				_result.kept = std::make_shared<const playback::StoredDrawList>(_result.content.list);
				_result.content.list = _result.kept->getList();
			}
		}
		_result.input = request.input;
		_result.frame = frame;
		_result.isValid = true;
		_result.isCached = request.cached != nullptr;
		_result.isWorldFromPose = request.updateWorld;
		if (_result.content.slotWithoutRegion && !_hasReportedMissingRegion) {
			_hasReportedMissingRegion = true;
			CCLOGERROR("[spine] Error(NoRegion): slot %s is not drawn, because its attachment %s has no image", const_cast<Slot *>(_result.content.slotWithoutRegion)->getData().getName().buffer(), const_cast<Slot *>(_result.content.slotWithoutRegion)->getAttachment()->getName().buffer());
		}
	}

	void SkeletonRenderer::computeContent(unsigned int frame) {
		NodeScheduler &scheduler = NodeScheduler::getInstance();
		// If a node cannot take part, a pointer may change its pose at any time, so it is computed for every draw.
		if (getParallelBlocker() != ParallelBlocker::None) scheduler.computeAlone(*this, Demand::Content, frame);
		else if (!hasValidResult(getDrawInput(), frame)) scheduler.compute(*this, Demand::Content, frame);
		else if (_result.isKept) scheduler.countKeptDraw();
		// The batch used the scale of the last draw, the node may have been enlarged since then.
		if (_result.isCached && !_method->isAccurate()) scheduler.computeAlone(*this, Demand::Content, frame);
	}

	void SkeletonRenderer::drawContent(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags, unsigned int frame) {
		computeContent(frame);
		_avoidsWorldTransform = _result.isCached;
		if (!_result.content.hasGeometry) return;
		_wasCulled = isOffScreen(transform, _result.content.bounds);
		if (_wasCulled) return;
		// It was outside of the screen in the last frame, so only the bounds were computed. Now it is visible again.
		if (!_result.content.built) NodeScheduler::getInstance().computeAlone(*this, Demand::Content, frame);

		SpotCheck &check = NodeScheduler::getInstance().getSpotCheck();
		if (!_result.isCached && check.isDue() && hasAllTextures(_result.content.list)) drawAndCheck(renderer, transform, transformFlags, check);
		else submitContent(renderer, transform, transformFlags);
	}

	void SkeletonRenderer::submitContent(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags) {
		const bool twoColorTint = _result.input.twoColorTint;
		const playback::DrawList &list = _result.content.list;
		if (list.lastTexture) _blendFunc = makeBlendFunc(list.lastBlendMode, *static_cast<Texture2D *>(list.lastTexture));

		TwoColorTrianglesCommand *lastTwoColorTrianglesCommand = nullptr;
		for (int i = 0; i < list.batchCount; i++) {
			const playback::DrawBatch &part = list.batches[i];
			Texture2D *texture = static_cast<Texture2D *>(part.texture);
			// If the texture of the atlas was not loaded, there is nothing to draw. TextureCache reports the failure.
			if (!texture) continue;
			const BlendFunc blendFunc = makeBlendFunc(part.blendMode, *texture);
			float *vertices = list.vertices + static_cast<size_t>(part.firstVertex) * list.vertexStride;
			// The engine does not declare it const, but it only reads.
			unsigned short *indices = const_cast<unsigned short *>(list.indices) + part.firstIndex;
			if (twoColorTint) {
				TwoColorTriangles triangles;
				triangles.verts = reinterpret_cast<V3F_C4B_C4B_T2F *>(vertices);
				triangles.indices = indices;
				triangles.vertCount = part.vertexCount;
				triangles.indexCount = part.indexCount;
				lastTwoColorTrianglesCommand = SkeletonTwoColorBatch::getInstance()->addCommand(renderer, _globalZOrder, texture, getShaderState(), blendFunc, triangles, transform, transformFlags);
			} else {
				cocos2d::TrianglesCommand::Triangles triangles;
				triangles.verts = reinterpret_cast<V3F_C4B_T2F *>(vertices);
				triangles.indices = indices;
				triangles.vertCount = part.vertexCount;
				triangles.indexCount = part.indexCount;
				SkeletonBatch::getInstance()->addCommand(renderer, _globalZOrder, texture, getShaderState(), blendFunc, triangles, transform, transformFlags);
			}
		}

		if (lastTwoColorTrianglesCommand) requestTwoColorFlush(lastTwoColorTrianglesCommand);
		drawDebugIfEnabled(renderer, transform, transformFlags);
	}

	void SkeletonRenderer::drawDebugIfEnabled(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags) {
		if (!hasDebugDraw()) return;
		finishPose();
		drawDebug(renderer, transform, transformFlags);
	}

	void SkeletonRenderer::drawAndCheck(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags, SpotCheck &check) {
		const playback::DrawList &list = _result.content.list;
		// The world transform may have been copied from another skeleton. A wrong copy is only noticed if it is computed again.
		// That is not possible for skeletons with constraints on inactive bones, because every computation changes the result.
		if (_result.isWorldFromPose && !playback::dependsOnInactiveBones(*_skeleton)) _skeleton->updateWorldTransform();
		Timeline *changed = _pose.findChanged(*_skeleton);
		check.begin(list.vertexStride);
		drawOriginal(renderer, transform, transformFlags, &check);
		const std::string difference = changed ? StringUtils::format("a property that %s controls has changed although it should not. If keyframes were changed while it plays, call SpinePlayback::invalidateData afterwards", changed->getRTTI().getClassName()) : check.compare(list, [](const playback::DrawBatch &batch) { return makeBlendFunc(batch.blendMode, *static_cast<Texture2D *>(batch.texture)); });
		if (difference.empty()) return;
		const char *dataName = _skeleton->getData()->getName().buffer();
		const char *name = !_resourceName.empty() ? _resourceName.c_str() : dataName ? dataName : "(no name)";
		check.report(StringUtils::format("[spine] Error(SpotCheck): skeleton %s, %s: %s", name, describePlayback().c_str(), difference.c_str()));
	}

	void SkeletonRenderer::drawOriginal(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags, SpotCheck *check) {
		const int coordCount = computeTotalCoordCount(*_skeleton, _startSlotIndex, _endSlotIndex);
		if (coordCount == 0) {
			return;
		}
		assert(coordCount % 2 == 0);

		VLA(float, worldCoords, coordCount);
		transformWorldVertices(worldCoords, coordCount, *_skeleton, _startSlotIndex, _endSlotIndex);

#if CC_USE_CULLING
		const cocos2d::Rect bb = computeBoundingRect(worldCoords, coordCount / 2);

		if (cullRectangle(renderer, transform, bb)) {
			VLA_FREE(worldCoords);
			return;
		}
#endif

		const float *worldCoordPtr = worldCoords;
		SkeletonBatch *batch = SkeletonBatch::getInstance();
		SkeletonTwoColorBatch *twoColorBatch = SkeletonTwoColorBatch::getInstance();
		const bool hasSingleTint = (isTwoColorTint() == false);

		if (_effect) _effect->begin(*_skeleton);

		const Color3B displayedColor = getDisplayedColor();
		Color nodeColor;
		nodeColor.r = displayedColor.r / 255.f;
		nodeColor.g = displayedColor.g / 255.f;
		nodeColor.b = displayedColor.b / 255.f;
		nodeColor.a = getDisplayedOpacity() / 255.f;

		Color color;
		Color darkColor;
		const float darkPremultipliedAlpha = _premultipliedAlpha ? 1.f : 0;
		TwoColorTrianglesCommand *lastTwoColorTrianglesCommand = nullptr;
		for (int i = 0, n = (int)_skeleton->getSlots().size(); i < n; ++i) {
			Slot *slot = _skeleton->getDrawOrder()[i];

			if (nothingToDraw(*slot, _startSlotIndex, _endSlotIndex)) {
				_clipper->clipEnd(*slot);
				continue;
			}

			cocos2d::TrianglesCommand::Triangles triangles;
			TwoColorTriangles trianglesTwoColor;
            static unsigned short quadIndices[6] = {0, 1, 2, 2, 3, 0};
            Texture2D *texture = nullptr;
			api::ImageUVs uvs = {nullptr, 0};

			if (slot->getAttachment()->getRTTI().isExactly(RegionAttachment::rtti)) {
				RegionAttachment *attachment = static_cast<RegionAttachment *>(slot->getAttachment());
				uvs = api::getUVs(*attachment);
				texture = static_cast<Texture2D *>(api::getTexture(*attachment));

				float *dstTriangleVertices = nullptr;
				int dstStride = 0;// in floats
				if (hasSingleTint) {
					triangles.indices = quadIndices;
					triangles.indexCount = 6;
					triangles.verts = batch->allocateVertices(4);
					triangles.vertCount = 4;
					assert(triangles.vertCount == 4);
                    for (int v = 0, i = 0; v < triangles.vertCount; v++, i += uvs.stride) {
                        auto &texCoords = triangles.verts[v].texCoords;
                        texCoords.u = uvs.values[i];
                        texCoords.v = uvs.values[i + 1];
                    }
					dstStride = sizeof(V3F_C4B_T2F) / sizeof(float);
					dstTriangleVertices = reinterpret_cast<float *>(triangles.verts);
				} else {
					trianglesTwoColor.indices = quadIndices;
					trianglesTwoColor.indexCount = 6;
					trianglesTwoColor.verts = twoColorBatch->allocateVertices(4);
					trianglesTwoColor.vertCount = 4;
					assert(trianglesTwoColor.vertCount == 4);
                    for (int v = 0, i = 0; v < trianglesTwoColor.vertCount; v++, i += uvs.stride) {
                        auto &texCoords = trianglesTwoColor.verts[v].texCoords;
                        texCoords.u = uvs.values[i];
                        texCoords.v = uvs.values[i + 1];
                    }
					dstTriangleVertices = reinterpret_cast<float *>(trianglesTwoColor.verts);
					dstStride = sizeof(V3F_C4B_C4B_T2F) / sizeof(float);
				}
				// Copy world vertices to triangle vertices.
				interleaveCoordinates(dstTriangleVertices, worldCoordPtr, 4, dstStride);
				worldCoordPtr += 8;

				color = attachment->getColor();
			} else if (slot->getAttachment()->getRTTI().isExactly(MeshAttachment::rtti)) {
				MeshAttachment *attachment = (MeshAttachment *) slot->getAttachment();
				uvs = api::getUVs(*attachment);
				texture = static_cast<Texture2D *>(api::getTexture(*attachment));

				float *dstTriangleVertices = nullptr;
				int dstStride = 0;// in floats
				int dstVertexCount = 0;
				if (hasSingleTint) {
					triangles.indices = attachment->getTriangles().buffer();
					triangles.indexCount = (unsigned short)attachment->getTriangles().size();
					triangles.verts = batch->allocateVertices((int)attachment->getWorldVerticesLength() / 2);
					triangles.vertCount = (int)attachment->getWorldVerticesLength() / 2;
                    for (int v = 0, i = 0; v < triangles.vertCount; v++, i += uvs.stride) {
                        auto &texCoords = triangles.verts[v].texCoords;
                        texCoords.u = uvs.values[i];
                        texCoords.v = uvs.values[i + 1];
                    }
					dstTriangleVertices = (float *) triangles.verts;
					dstStride = sizeof(V3F_C4B_T2F) / sizeof(float);
					dstVertexCount = triangles.vertCount;
				} else {
					trianglesTwoColor.indices = attachment->getTriangles().buffer();
					trianglesTwoColor.indexCount = (unsigned short)attachment->getTriangles().size();
					trianglesTwoColor.verts = twoColorBatch->allocateVertices((int)attachment->getWorldVerticesLength() / 2);
					trianglesTwoColor.vertCount = (int)attachment->getWorldVerticesLength() / 2;
                    for (int v = 0, i = 0; v < trianglesTwoColor.vertCount; v++, i += uvs.stride) {
                        auto &texCoords = trianglesTwoColor.verts[v].texCoords;
                        texCoords.u = uvs.values[i];
                        texCoords.v = uvs.values[i + 1];
                    }
					dstTriangleVertices = (float *) trianglesTwoColor.verts;
					dstStride = sizeof(V3F_C4B_C4B_T2F) / sizeof(float);
					dstVertexCount = trianglesTwoColor.vertCount;
				}

				// Copy world vertices to triangle vertices.
				//assert(dstVertexCount * 2 == attachment->super.worldVerticesLength);
				interleaveCoordinates(dstTriangleVertices, worldCoordPtr, dstVertexCount, dstStride);
				worldCoordPtr += dstVertexCount * 2;

				color = attachment->getColor();
			} else if (slot->getAttachment()->getRTTI().isExactly(ClippingAttachment::rtti)) {
				ClippingAttachment *clip = (ClippingAttachment *) slot->getAttachment();
				_clipper->clipStart(*slot, clip);
				continue;
			} else {
				_clipper->clipEnd(*slot);
				continue;
			}

			if (slot->hasDarkColor()) {
				darkColor = slot->getDarkColor();
			} else {
				darkColor.r = 0;
				darkColor.g = 0;
				darkColor.b = 0;
			}
			darkColor.a = darkPremultipliedAlpha;

			color.a *= nodeColor.a * _skeleton->getColor().a * slot->getColor().a;
			if (color.a == 0) {
				_clipper->clipEnd(*slot);
				continue;
			}
			color.r *= nodeColor.r * _skeleton->getColor().r * slot->getColor().r;
			color.g *= nodeColor.g * _skeleton->getColor().g * slot->getColor().g;
			color.b *= nodeColor.b * _skeleton->getColor().b * slot->getColor().b;
			if (_premultipliedAlpha) {
				color.r *= color.a;
				color.g *= color.a;
				color.b *= color.a;
			}

			const cocos2d::Color4B color4B = ColorToColor4B(color);
			const cocos2d::Color4B darkColor4B = ColorToColor4B(darkColor);
			const BlendFunc blendFunc = makeBlendFunc(slot->getData().getBlendMode(), texture->hasPremultipliedAlpha());
			_blendFunc = blendFunc;

			if (hasSingleTint) {
				if (_clipper->isClipping()) {
					_clipper->clipTriangles((float *) &triangles.verts[0].vertices, triangles.indices, triangles.indexCount, (float *) &triangles.verts[0].texCoords, sizeof(cocos2d::V3F_C4B_T2F) / 4);
					batch->deallocateVertices(triangles.vertCount);

					if (_clipper->getClippedTriangles().size() == 0) {
						_clipper->clipEnd(*slot);
						continue;
					}

					triangles.vertCount = (int)_clipper->getClippedVertices().size() / 2;
					triangles.verts = batch->allocateVertices(triangles.vertCount);
					triangles.indexCount = (int)_clipper->getClippedTriangles().size();
					triangles.indices = batch->allocateIndices(triangles.indexCount);
					memcpy(triangles.indices, _clipper->getClippedTriangles().buffer(), sizeof(unsigned short) * _clipper->getClippedTriangles().size());

					cocos2d::TrianglesCommand *batchedTriangles = batch->addCommand(renderer, _globalZOrder, texture, getShaderState(), blendFunc, triangles, transform, transformFlags);

					const float *verts = _clipper->getClippedVertices().buffer();
					const float *uvs = _clipper->getClippedUVs().buffer();
                    V3F_C4B_T2F *vertex = batchedTriangles->getTriangles().verts;
                    for (int v = 0, vn = batchedTriangles->getTriangles().vertCount, vv = 0; v < vn; ++v, vv += 2, ++vertex) {
                        vertex->vertices.x = verts[vv];
                        vertex->vertices.y = verts[vv + 1];
                        vertex->texCoords.u = uvs[vv];
                        vertex->texCoords.v = uvs[vv + 1];
                        vertex->colors = color4B;
                    }
					if (_effect) applyEffect(*_effect, batchedTriangles->getTriangles().verts, batchedTriangles->getTriangles().vertCount, color);
					if (check) check->add(texture, blendFunc, batchedTriangles->getTriangles().verts, batchedTriangles->getTriangles().indices, batchedTriangles->getTriangles().indexCount);
				} else {
					// Not clipping.
					cocos2d::TrianglesCommand *batchedTriangles = batch->addCommand(renderer, _globalZOrder, texture, getShaderState(), blendFunc, triangles, transform, transformFlags);
                    V3F_C4B_T2F *vertex = batchedTriangles->getTriangles().verts;
                    for (int v = 0, vn = batchedTriangles->getTriangles().vertCount; v < vn; ++v, ++vertex) {
                        vertex->colors = color4B;
                    }
					if (_effect) applyEffect(*_effect, batchedTriangles->getTriangles().verts, batchedTriangles->getTriangles().vertCount, color);
					if (check) check->add(texture, blendFunc, batchedTriangles->getTriangles().verts, batchedTriangles->getTriangles().indices, batchedTriangles->getTriangles().indexCount);
				}
			} else {
				// Two color tinting.

				if (_clipper->isClipping()) {
					_clipper->clipTriangles((float *) &trianglesTwoColor.verts[0].position, trianglesTwoColor.indices, trianglesTwoColor.indexCount, (float *) &trianglesTwoColor.verts[0].texCoords, sizeof(V3F_C4B_C4B_T2F) / 4);
					twoColorBatch->deallocateVertices(trianglesTwoColor.vertCount);

					if (_clipper->getClippedTriangles().size() == 0) {
						_clipper->clipEnd(*slot);
						continue;
					}

					trianglesTwoColor.vertCount = (int)_clipper->getClippedVertices().size() / 2;
					trianglesTwoColor.verts = twoColorBatch->allocateVertices(trianglesTwoColor.vertCount);
					trianglesTwoColor.indexCount = (int)_clipper->getClippedTriangles().size();
					trianglesTwoColor.indices = twoColorBatch->allocateIndices(trianglesTwoColor.indexCount);
					memcpy(trianglesTwoColor.indices, _clipper->getClippedTriangles().buffer(), sizeof(unsigned short) * _clipper->getClippedTriangles().size());

					const float *verts = _clipper->getClippedVertices().buffer();
					const float *uvs = _clipper->getClippedUVs().buffer();

                    V3F_C4B_C4B_T2F *vertex = trianglesTwoColor.verts;
                    for (int v = 0, vn = trianglesTwoColor.vertCount, vv = 0; v < vn; ++v, vv += 2, ++vertex) {
                        vertex->position.x = verts[vv];
                        vertex->position.y = verts[vv + 1];
                        vertex->texCoords.u = uvs[vv];
                        vertex->texCoords.v = uvs[vv + 1];
                        vertex->color = color4B;
                        vertex->color2 = darkColor4B;
                    }
					if (_effect) applyEffect(*_effect, trianglesTwoColor.verts, trianglesTwoColor.vertCount, color, darkColor);

                    lastTwoColorTrianglesCommand = twoColorBatch->addCommand(renderer, _globalZOrder, texture, getShaderState(), blendFunc, trianglesTwoColor, transform, transformFlags);
				} else {
                    V3F_C4B_C4B_T2F* vertex = trianglesTwoColor.verts;
                    for (int v = 0, vn = trianglesTwoColor.vertCount; v < vn; ++v, ++vertex)
                    {
                        vertex->color  = color4B;
                        vertex->color2 = darkColor4B;
                    }
					if (_effect) applyEffect(*_effect, trianglesTwoColor.verts, trianglesTwoColor.vertCount, color, darkColor);
                    lastTwoColorTrianglesCommand = twoColorBatch->addCommand(renderer, _globalZOrder, texture, getShaderState(), blendFunc, trianglesTwoColor, transform, transformFlags);
				}
				if (check) check->add(texture, blendFunc, trianglesTwoColor.verts, trianglesTwoColor.indices, trianglesTwoColor.indexCount);
			}
			_clipper->clipEnd(*slot);
		}
		_clipper->clipEnd();

		if (lastTwoColorTrianglesCommand) requestTwoColorFlush(lastTwoColorTrianglesCommand);

		if (_effect) _effect->end();

		if (_debugBoundingRect || _debugSlots || _debugBones || _debugMeshes) {
			drawDebug(renderer, transform, transformFlags);
		}

		VLA_FREE(worldCoords);
	}

	void SkeletonRenderer::requestTwoColorFlush(TwoColorTrianglesCommand *lastCommand) {
		Node *parent = this->getParent();

		// We need to decide if we can postpone flushing the current batch. We can postpone if the next sibling node is a two color
		// tinted skeleton with the same global-z.
		// The parent->getChildrenCount() > 100 check is a hack as checking for a sibling is an O(n) operation, and if all children
		// of this nodes parent are skeletons, we are in O(n2) territory.
		if (!parent || parent->getChildrenCount() > 100 || getChildrenCount() != 0) {
			lastCommand->setForceFlush(true);
		} else {
			const cocos2d::Vector<Node *> &children = parent->getChildren();
			Node *sibling = nullptr;
			for (ssize_t i = 0; i < children.size(); i++) {
				if (children.at(i) == this) {
					if (i < children.size() - 1) {
						sibling = children.at(i + 1);
						break;
					}
				}
			}
			if (!sibling) {
				lastCommand->setForceFlush(true);
			} else {
				SkeletonRenderer *siblingSkeleton = dynamic_cast<SkeletonRenderer *>(sibling);
				if (!siblingSkeleton ||                                               // flush is next sibling isn't a SkeletonRenderer
					!siblingSkeleton->isTwoColorTint() ||                             // flush if next sibling isn't two color tinted
					!siblingSkeleton->isVisible() ||                                  // flush if next sibling is two color tinted but not visible
					(siblingSkeleton->getGlobalZOrder() != this->getGlobalZOrder())) {// flush if next sibling is two color tinted but z-order differs
					lastCommand->setForceFlush(true);
				}
			}
		}
	}

	void SkeletonRenderer::drawDebug(Renderer *renderer, const Mat4 &transform, uint32_t transformFlags) {

#if !defined(USE_MATRIX_STACK_PROJECTION_ONLY)
		Director *director = Director::getInstance();
		director->pushMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
		director->loadMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW, transform);
#endif

		DrawNode *drawNode = DrawNode::create();
		drawNode->setGlobalZOrder(getGlobalZOrder());

		// Draw bounding rectangle
		if (_debugBoundingRect) {
			drawNode->setLineWidth(2.0f);
			const cocos2d::Rect brect = getBoundingBox();
			const Vec2 points[4] =
					{
							brect.origin,
							{brect.origin.x + brect.size.width, brect.origin.y},
							{brect.origin.x + brect.size.width, brect.origin.y + brect.size.height},
							{brect.origin.x, brect.origin.y + brect.size.height}};
			drawNode->drawPoly(points, 4, true, Color4F::GREEN);
		}

		if (_debugSlots) {
			// Slots.
			// DrawPrimitives::setDrawColor4B(0, 0, 255, 255);
			drawNode->setLineWidth(2.0f);
			V3F_C4B_T2F_Quad quad;
			for (int i = 0, n = (int)_skeleton->getSlots().size(); i < n; i++) {
				Slot *slot = _skeleton->getDrawOrder()[i];

				if (!slot->getBone().isActive()) continue;
				if (!slot->getAttachment() || !slot->getAttachment()->getRTTI().isExactly(RegionAttachment::rtti)) continue;

				if (slotIsOutRange(*slot, _startSlotIndex, _endSlotIndex)) {
					continue;
				}

				RegionAttachment *attachment = (RegionAttachment *) slot->getAttachment();
				float worldVertices[8];
				attachment->computeWorldVertices(slot->getBone(), worldVertices, 0, 2);
				const Vec2 points[4] =
						{
								{worldVertices[0], worldVertices[1]},
								{worldVertices[2], worldVertices[3]},
								{worldVertices[4], worldVertices[5]},
								{worldVertices[6], worldVertices[7]}};
				drawNode->drawPoly(points, 4, true, Color4F::BLUE);
			}
		}

		if (_debugBones) {
			// Bone lengths.
			drawNode->setLineWidth(2.0f);
			for (int i = 0, n = (int)_skeleton->getBones().size(); i < n; i++) {
				Bone *bone = _skeleton->getBones()[i];
				if (!bone->isActive()) continue;
				float x = bone->getData().getLength() * bone->getA() + bone->getWorldX();
				float y = bone->getData().getLength() * bone->getC() + bone->getWorldY();
				drawNode->drawLine(Vec2(bone->getWorldX(), bone->getWorldY()), Vec2(x, y), Color4F::RED);
			}
			// Bone origins.
			auto color = Color4F::BLUE;// Root bone is blue.
			for (int i = 0, n = (int)_skeleton->getBones().size(); i < n; i++) {
				Bone *bone = _skeleton->getBones()[i];
				if (!bone->isActive()) continue;
				drawNode->drawPoint(Vec2(bone->getWorldX(), bone->getWorldY()), 4, color);
				if (i == 0) color = Color4F::GREEN;
			}
		}

		if (_debugMeshes) {
			// Meshes.
			drawNode->setLineWidth(2.0f);
			for (int i = 0, n = (int)_skeleton->getSlots().size(); i < n; ++i) {
				Slot *slot = _skeleton->getDrawOrder()[i];
				if (!slot->getBone().isActive()) continue;
				if (!slot->getAttachment() || !slot->getAttachment()->getRTTI().isExactly(MeshAttachment::rtti)) continue;
				MeshAttachment *const mesh = static_cast<MeshAttachment *>(slot->getAttachment());
				VLA(float, worldCoord, mesh->getWorldVerticesLength());
				mesh->computeWorldVertices(*slot, 0, mesh->getWorldVerticesLength(), worldCoord, 0, 2);
				for (size_t t = 0; t < mesh->getTriangles().size(); t += 3) {
					// Fetch triangle indices
					const int idx0 = mesh->getTriangles()[t + 0];
					const int idx1 = mesh->getTriangles()[t + 1];
					const int idx2 = mesh->getTriangles()[t + 2];
					const Vec2 v[3] =
							{
									worldCoord + (idx0 * 2),
									worldCoord + (idx1 * 2),
									worldCoord + (idx2 * 2)};
					drawNode->drawPoly(v, 3, true, Color4F::YELLOW);
				}
				VLA_FREE(worldCoord);
			}
		}

		drawNode->draw(renderer, transform, transformFlags);
#if !defined(USE_MATRIX_STACK_PROJECTION_ONLY)
		director->popMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
#endif
	}

	cocos2d::Rect SkeletonRenderer::getBoundingBox() const {
		finishExternalPose();
		finishPose();
		const int coordCount = computeTotalCoordCount(*_skeleton, _startSlotIndex, _endSlotIndex);
		if (coordCount == 0) return {0, 0, 0, 0};
		VLA(float, worldCoords, coordCount);
		transformWorldVertices(worldCoords, coordCount, *_skeleton, _startSlotIndex, _endSlotIndex);
		const cocos2d::Rect bb = computeBoundingRect(worldCoords, coordCount / 2);
		VLA_FREE(worldCoords);
		return bb;
	}

	// --- Convenience methods for Skeleton_* functions.

	void SkeletonRenderer::updateWorldTransform() {
		syncPose();
		_skeleton->updateWorldTransform();
	}

	void SkeletonRenderer::setVertexEffect(VertexEffect *effect) {
		_effect = effect;
	}

	void SkeletonRenderer::setToSetupPose() {
		syncPose();
		_skeleton->setToSetupPose();
	}
	void SkeletonRenderer::setBonesToSetupPose() {
		syncPose();
		_skeleton->setBonesToSetupPose();
	}
	void SkeletonRenderer::setSlotsToSetupPose() {
		syncPose();
		_skeleton->setSlotsToSetupPose();
	}

	Bone *SkeletonRenderer::findBone(const std::string &boneName) const {
		exposePose();
		return _skeleton->findBone(boneName.c_str());
	}

	Slot *SkeletonRenderer::findSlot(const std::string &slotName) const {
		exposePose();
		return _skeleton->findSlot(slotName.c_str());
	}

	void SkeletonRenderer::setSkin(const std::string &skinName) {
		syncPose();
		_skeleton->setSkin(skinName.empty() ? 0 : skinName.c_str());
	}
	void SkeletonRenderer::setSkin(const char *skinName) {
		syncPose();
		_skeleton->setSkin(skinName);
	}

	Attachment *SkeletonRenderer::getAttachment(const std::string &slotName, const std::string &attachmentName) const {
		exposePose();
		return _skeleton->getAttachment(slotName.c_str(), attachmentName.c_str());
	}
	bool SkeletonRenderer::setAttachment(const std::string &slotName, const std::string &attachmentName) {
		syncPose();
		bool result = _skeleton->getAttachment(slotName.c_str(), attachmentName.empty() ? 0 : attachmentName.c_str()) ? true : false;
		_skeleton->setAttachment(slotName.c_str(), attachmentName.empty() ? 0 : attachmentName.c_str());
		return result;
	}
	bool SkeletonRenderer::setAttachment(const std::string &slotName, const char *attachmentName) {
		syncPose();
		bool result = _skeleton->getAttachment(slotName.c_str(), attachmentName) ? true : false;
		_skeleton->setAttachment(slotName.c_str(), attachmentName);
		return result;
	}

	void SkeletonRenderer::setTwoColorTint(bool enabled) {
		_twoColorTint = enabled;
		setupGLProgramState(enabled);
	}

	bool SkeletonRenderer::isTwoColorTint() {
		return _twoColorTint;
	}

	PlayMode SkeletonRenderer::getPlayMode() const {
		return _playMode;
	}

	void SkeletonRenderer::setDefaultPlayMode(PlayMode mode) {
		defaultPlayMode = mode;
	}

	PlayMode SkeletonRenderer::getDefaultPlayMode() {
		return defaultPlayMode;
	}

	void SkeletonRenderer::setSlotsRange(int startSlotIndex, int endSlotIndex) {
		_startSlotIndex = startSlotIndex == -1 ? 0 : startSlotIndex;
		_endSlotIndex = endSlotIndex == -1 ? std::numeric_limits<int>::max() : endSlotIndex;
	}

	Skeleton *SkeletonRenderer::getSkeleton() const {
		exposePose();
		return _skeleton;
	}

	void SkeletonRenderer::setTimeScale(float scale) {
		_timeScale = scale;
	}
	float SkeletonRenderer::getTimeScale() const {
		return _timeScale;
	}

	void SkeletonRenderer::setDebugSlotsEnabled(bool enabled) {
		_debugSlots = enabled;
	}
	bool SkeletonRenderer::getDebugSlotsEnabled() const {
		return _debugSlots;
	}

	void SkeletonRenderer::setDebugBonesEnabled(bool enabled) {
		_debugBones = enabled;
	}
	bool SkeletonRenderer::getDebugBonesEnabled() const {
		return _debugBones;
	}

	void SkeletonRenderer::setDebugMeshesEnabled(bool enabled) {
		_debugMeshes = enabled;
	}
	bool SkeletonRenderer::getDebugMeshesEnabled() const {
		return _debugMeshes;
	}

	void SkeletonRenderer::setDebugBoundingRectEnabled(bool enabled) {
		_debugBoundingRect = enabled;
	}

	bool SkeletonRenderer::getDebugBoundingRectEnabled() const {
		return _debugBoundingRect;
	}

	void SkeletonRenderer::onEnter() {
		Node::onEnter();
		scheduleUpdate();
		NodeScheduler::getInstance().add(*this);
		_justEntered = true;
	}

	void SkeletonRenderer::onExit() {
		Node::onExit();
		unscheduleUpdate();
		// The skeleton data may be released before the node, so pose updates that need it are applied now.
		// If other nodes still use this skeleton, the world transform is computed now as well. Nobody could tell them to do it after this node has
		// left.
		if (_pointerExposed || _isNotifying) finishPose();
		else if (_skeleton) finishPoseUpdate();
		NodeScheduler::getInstance().remove(*this);
		releaseDataUsers();
	}

	// --- CCBlendProtocol

	const BlendFunc &SkeletonRenderer::getBlendFunc() const {
		return _blendFunc;
	}

	void SkeletonRenderer::setBlendFunc(const BlendFunc &blendFunc) {
		_blendFunc = blendFunc;
	}

	void SkeletonRenderer::setOpacityModifyRGB(bool value) {
		_premultipliedAlpha = value;
	}

	bool SkeletonRenderer::isOpacityModifyRGB() const {
		return _premultipliedAlpha;
	}

	namespace {
		cocos2d::Rect computeBoundingRect(const float *coords, int vertexCount) {
			assert(coords);
			assert(vertexCount > 0);

			const float *v = coords;
			float minX = v[0];
			float minY = v[1];
			float maxX = minX;
			float maxY = minY;
			for (int i = 1; i < vertexCount; ++i) {
				v += 2;
				float x = v[0];
				float y = v[1];
				minX = std::min(minX, x);
				minY = std::min(minY, y);
				maxX = std::max(maxX, x);
				maxY = std::max(maxY, y);
			}
			return {minX, minY, maxX - minX, maxY - minY};
		}

		bool slotIsOutRange(Slot &slot, int startSlotIndex, int endSlotIndex) {
			const int index = slot.getData().getIndex();
			return startSlotIndex > index || endSlotIndex < index;
		}

		bool nothingToDraw(Slot &slot, int startSlotIndex, int endSlotIndex) {
			Attachment *attachment = slot.getAttachment();
			if (!attachment ||
				slotIsOutRange(slot, startSlotIndex, endSlotIndex) ||
				!slot.getBone().isActive())
				return true;
			const auto &attachmentRTTI = attachment->getRTTI();
			if (attachmentRTTI.isExactly(ClippingAttachment::rtti))
				return false;
			if (slot.getColor().a == 0)
				return true;
			// An attachment without an image cannot be drawn, see DrawListBuilder::getSlotWithoutRegion.
			if (attachmentRTTI.isExactly(RegionAttachment::rtti)) {
				RegionAttachment *region = static_cast<RegionAttachment *>(attachment);
				if (region->getColor().a == 0 || !region->getRendererObject())
					return true;
			} else if (attachmentRTTI.isExactly(MeshAttachment::rtti)) {
				MeshAttachment *mesh = static_cast<MeshAttachment *>(attachment);
				if (mesh->getColor().a == 0 || !mesh->getRendererObject())
					return true;
			}
			return false;
		}

		int computeTotalCoordCount(Skeleton &skeleton, int startSlotIndex, int endSlotIndex) {
			int coordCount = 0;
			for (size_t i = 0; i < skeleton.getSlots().size(); ++i) {
				Slot &slot = *skeleton.getSlots()[i];
				if (nothingToDraw(slot, startSlotIndex, endSlotIndex)) {
					continue;
				}
				Attachment *const attachment = slot.getAttachment();
				if (attachment->getRTTI().isExactly(RegionAttachment::rtti)) {
					coordCount += 8;
				} else if (attachment->getRTTI().isExactly(MeshAttachment::rtti)) {
					MeshAttachment *const mesh = static_cast<MeshAttachment *>(attachment);
					coordCount += mesh->getWorldVerticesLength();
				}
			}
			return coordCount;
		}

		void transformWorldVertices(float *dstCoord, int coordCount, Skeleton &skeleton, int startSlotIndex, int endSlotIndex) {
			float *dstPtr = dstCoord;
#ifndef NDEBUG
			float *const dstEnd = dstCoord + coordCount;
#endif
			for (size_t i = 0; i < skeleton.getSlots().size(); ++i) {
				/*const*/ Slot &slot = *skeleton.getDrawOrder()[i];// match the draw order of SkeletonRenderer::Draw
				if (nothingToDraw(slot, startSlotIndex, endSlotIndex)) {
					continue;
				}
				Attachment *const attachment = slot.getAttachment();
				if (attachment->getRTTI().isExactly(RegionAttachment::rtti)) {
					RegionAttachment *const regionAttachment = static_cast<RegionAttachment *>(attachment);
					assert(dstPtr + 8 <= dstEnd);
					regionAttachment->computeWorldVertices(slot.getBone(), dstPtr, 0, 2);
					dstPtr += 8;
				} else if (attachment->getRTTI().isExactly(MeshAttachment::rtti)) {
					MeshAttachment *const mesh = static_cast<MeshAttachment *>(attachment);
					assert(dstPtr + mesh->getWorldVerticesLength() <= dstEnd);
					mesh->computeWorldVertices(slot, 0, mesh->getWorldVerticesLength(), dstPtr, 0, 2);
					dstPtr += mesh->getWorldVerticesLength();
				}
			}
			assert(dstPtr == dstEnd);
		}

		void interleaveCoordinates(float *dst, const float *src, int count, int dstStride) {
			if (dstStride == 2) {
				memcpy(dst, src, sizeof(float) * count * 2);
			} else {
				for (int i = 0; i < count; ++i) {
					dst[0] = src[0];
					dst[1] = src[1];
					dst += dstStride;
					src += 2;
				}
			}
		}

		Color4B ColorToColor4B(const Color &color) {
			unsigned char bytes[4];
			playback::packColor(color, bytes);
			return {bytes[0], bytes[1], bytes[2], bytes[3]};
		}
	}// namespace

}// namespace spine
