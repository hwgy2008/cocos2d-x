#ifndef SPINE_PLAYMODE_H_
#define SPINE_PLAYMODE_H_

namespace spine {

	/// How a skeleton is turned into draw commands.
	enum class PlayMode {
		/// Exact: writes all vertices in one go and merges adjacent slots with the same material into a command. The picture is the same as with
		/// Original.
		Exact,
		/// Cached: once an animation was played for ten full runs in total, its vertices are stored at a number of times and interpolated from then
		/// on. World transforms and vertices are not computed any more.
		/// There are small differences to Exact, positions differ by SpineConfig::maxErrorPixels pixels at most.
		/// Only for complete animations on a single track, everything else is drawn as Exact. getPlayStatus tells the reason.
		/// Playback logic and callbacks do not change. The pose is only written to the skeleton when code reads it, and what it reads differs from
		/// Exact in the last bits of a float at most.
		Cached,
		/// Skinning on the GPU: the vertices stay in GPU memory and only bone matrices and slot colors are passed in every frame. The shader computes
		/// the vertices.
		/// Saves the time for computing and uploading vertices, but every skeleton takes at least one draw call. The picture differs from Exact by
		/// rounding, which is not visible.
		/// With clipping or deformed meshes it is drawn as Exact. getPlayStatus tells the reason.
		GpuSkinned,
		/// Instancing on the GPU: like Cached, but the cached vertices are in a texture and the GPU interpolates as well.
		/// Adjacent nodes with the same parent that play the same animation are drawn at once, for large crowds of the same character.
		/// The device has to support textures in the vertex shader. If it cannot be used, Cached and then Exact are used. getPlayStatus tells the
		/// reason.
		GpuInstanced,
		/// The original code of spine-cocos2dx, to compare with and to fall back on.
		Original
	};

	/// Whether pose, world transform and vertices of a node can be computed together with other nodes on several threads. Only has an effect with
	/// PlayMode::Exact.
	///
	/// The time of animations, events and all callbacks always stay on the main thread at their original moment, no matter what is set here.
	enum class ParallelPolicy {
		/// Only used if the result is certain to be the same as without other threads. getParallelBlocker tells the reason if not.
		Auto,
		/// Also used for nodes that have handed out a pointer to their skeleton, a bone or a slot, and for subclasses. The caller guarantees this:
		/// call syncPose before reading world transforms or changing the pose through a pointer, if that happens after the node was updated and before
		/// it is drawn.
		/// The same applies before changing the state that SkeletonAnimation::getState returns.
		/// Without that the program does not fail, but positions may be those of the last frame, and changes may have an effect one frame too early or
		/// too late.
		Always,
		/// Not used.
		Never
	};

	/// Why a node does not take part in computing on several threads
	enum class ParallelBlocker {
		/// There is no obstacle, it takes part
		None,
		/// The policy is Never, or there is only 1 thread
		Disabled,
		/// PlayMode::Original is used
		OriginalMode,
		/// It is not in the running scene yet
		NotRunning,
		/// The skeleton belongs to somebody else and may be used by other nodes at the same time. Always does not help here.
		ExternalSkeleton,
		/// It is a subclass, which may access the skeleton directly. Override usesOnlyNodeInterface to declare that it does not
		Subclass,
		/// getSkeleton, findBone, findSlot or getAttachment was called, and the pointer may still be used
		PointerExposed,
		/// A listener for after the update is set, which needs the world transform
		PostUpdateListener
	};

	/// Why a node is drawn as PlayMode::Exact instead of the mode that was set
	enum class PlayReason {
		/// It is drawn in the mode that was set
		None,
		/// It has not been drawn yet
		NotDrawn,
		/// Code outside of the node may see or change the pose, getParallelBlocker tells more
		PoseAccessible,
		/// No animation is played
		NoAnimation,
		/// Several tracks are played at the same time
		MultipleTracks,
		/// It is mixing from the previous animation
		Mixing,
		/// The alpha of the track is not 1, or it is additive
		PartialTrack,
		/// The animation contains clipping
		HasClipping,
		/// setSlotsRange is used to draw only some slots
		SlotsRange,
		/// The skeleton data belongs to this node alone, so nobody could share the cache. Set SpineConfig::shareData
		DataNotShared,
		/// The pose is not only decided by this animation, for example because an attachment was changed or something is left of the previous
		/// animation. In two other cases the picture depends on what was played before: inactive bones are still used after the skin was changed, or a
		/// bone that a constraint reads turns by more than half a turn
		PoseModified,
		/// The cache is being prepared
		Preparing,
		/// The error exceeds SpineConfig::maxErrorPixels
		ErrorTooLarge,
		/// Positions cannot be computed at some times (nan or infinite), often because a constraint works on a bone with a scale of 0. What to draw
		/// then is undefined, so it cannot be stored in advance
		PoseUndefined,
		/// It does not fit into the memory budget of the cache, or the animation takes more than a quarter of it. For instancing, its GPU memory must
		/// not exceed a quarter either
		OverBudget,
		/// This version of the engine does not support the mode
		EngineUnsupported,
		/// The node has a shader of its own
		CustomShader,
		/// A mesh is being deformed
		Deformed,
		/// A vertex is affected by more than 4 bones, or a slot uses too many bones
		TooManyBones,
		/// There are too many vertices, or the combination of slots changes too often to put them all into GPU memory
		TooManyShapes,
		/// The device does not support it, or the engine draws with Vulkan, where neither skinning nor instancing on the GPU can be used
		DeviceUnsupported,
		/// The skeleton uses several textures or blend modes, or two colors. Drawing at once would change what covers what, so it is not merged
		SeveralMaterials,
		/// The animation was not played for ten runs in total yet, so preparing the cache would cost more than it saves. Several nodes that play it at
		/// the same time add up, at 60 frames per second
		RarelyPlayed
	};

	/// The mode that was used when the node was drawn last
	struct PlayStatus {
		PlayMode requested, active;
		PlayReason reason;
	};
}

#endif /* SPINE_PLAYMODE_H_ */
