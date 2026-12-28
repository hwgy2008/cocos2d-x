#ifndef SPINE_SPINEPLAYBACK_H_
#define SPINE_SPINEPLAYBACK_H_

#include <spine/PlayMode.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace spine {

	class SharedSkeletonData;
	class SkeletonData;

	/// The settings for a skeleton file
	struct SpineConfig {
		/// Starts with the mode that SkeletonRenderer::setDefaultPlayMode has set.
		SpineConfig();

		PlayMode mode;
		/// Nodes that are created with the same skeleton file, atlas file and scale share the skeleton data, which is loaded once.
		/// If the skeleton data is changed by code, that affects all of them, just like sharing it with createWithData.
		bool shareData = false;
		/// With shareData, removes keyframes that are not needed after loading. That saves memory and does not change the picture at all. Turn it off
		/// if code changes keyframes of this data, because there will be fewer of them.
		bool compactKeys = true;
		/// With PlayMode::Cached, how many pixels of the screen a position may differ from computing it directly. Considers the scale of the node but
		/// not the zoom of the camera.
		float maxErrorPixels = 0.5f;
		/// A file that SpinePlayback::bake has written, can be empty. Its animations do not have to be sampled at run time. Those that are missing or
		/// not exact enough still are.
		std::string bakedFile;
	};

	struct BakeOptions {
		/// The skins to bake, each is stored separately. An empty string means that no skin is set.
		std::vector<std::string> skins = {std::string()};
		/// Only bakes these animations, the first ones get into the budget first. All of them if this is empty.
		std::vector<std::string> animations;
		/// How much a position may differ, in units of the skeleton. If nodes are not scaled and the design resolution is that of the screen, a unit
		/// is a pixel.
		float maxError = 0.5f;
	};

	/// The global settings and those for every skeleton file. Only used on the main thread.
	class SpinePlayback {
	public:
		/// Nodes that are created with this skeleton file from now on use config. The name must be exactly the one that is passed to create them.
		static void configure(const std::string &skeletonFile, const SpineConfig &config);

		/// Reads the settings from a JSON file. If there is any error, returns false with the place and the reason in error, and no setting is changed.
		///
		/// {
		///   "threads": 4,
		///   "cacheBudgetMB": 32,
		///   "default": {"shareData": true, "compactKeys": true},
		///   "skeletons": {"npc.skel": {"mode": "cached", "maxErrorPixels": 0.3, "bakedFile": "npc.baked"}}
		/// }
		///
		/// Modes are exact, cached, gpuSkinned, gpuInstanced and original. What a skeleton does not specify comes from default.
		static bool loadConfig(const std::string &jsonFile, std::string &error);

		/// Returns null if there are no settings for this file.
		static std::shared_ptr<const SpineConfig> findConfig(const std::string &skeletonFile);
		/// Removes the settings of all files. Existing nodes are not affected.
		static void clearConfig();

		/// Loads shared skeleton data in advance and keeps it until unload is called. Names that end with .json are read as JSON, others as binary.
		/// Only useful for skeleton files with shareData. Returns false and the reason in error if it fails.
		static bool preload(const std::string &skeletonFile, const std::string &atlasFile, float scale, std::string &error);
		/// Does not keep it any more. If nodes use it, it is released when the last one is destroyed.
		static void unload(const std::string &skeletonFile, const std::string &atlasFile, float scale);
		/// Does not keep any preloaded skeleton data any more. Called automatically when the Director ends or restarts, because all textures are
		/// invalid after that.
		static void unloadAll();

		/// Called after code has changed the content of skeleton data, for example vertices or texture regions of attachments, or has added or removed
		/// skins and animations.
		/// Everything that was computed from it and stored (cached animations, meshes in GPU memory, draw content that is kept) becomes
		/// invalid and is made again from the new content.
		/// Not needed if only the state of a skeleton, bone or slot is changed.
		static void invalidateData(SkeletonData *data);

		/// For skeleton data that the game loads itself and passes to createWithData: call this once after loading to remove keyframes that are not
		/// needed, with the same effect as SpineConfig::compactKeys.
		/// Has to be called before nodes are created. Returns how many bytes were saved.
		static size_t compactData(SkeletonData *data);

		/// Releases all memory and GPU memory that is not needed now: cached animations that no node uses, and unused draw commands. Call it when the
		/// system warns about low memory.
		/// Does not affect what is shown now. Everything is made again when it is needed.
		static void purge();

		/// Computes the animations of a skeleton and writes them to a baked file, for use on a development machine. All of them are loaded into memory
		/// later, so together they do not exceed the current budget of the cache.
		/// Those that cannot be cached (for example with clipping), that take more than a quarter of the budget or that do not fit are not written.
		/// Their names are in skipped, and they are drawn as PlayMode::Exact.
		/// Returns false and the reason in error if a file cannot be read or written. Bake again after the skeleton file,
		/// the atlas or the scale was changed.
		static bool bake(const std::string &skeletonFile, const std::string &atlasFile, float scale, const BakeOptions &options, const std::string &outputFile, std::vector<std::string> &skipped, std::string &error);

		/// How much memory cached animations can take at most, 32 MB by default. One animation takes a quarter of it at most. If it is exceeded, those
		/// that were not used for the longest time are released. If it is full with animations in use, new ones are drawn as PlayMode::Exact.
		static void setCacheBudget(size_t bytes);
		static size_t getCacheBudget();

		struct Statistics {
			/// How many draws used the previous content because the pose had not changed, and how many bytes are kept for that now
			long long keptDraws = 0;
			size_t keptBytes = 0;
			/// How many draw contents were played from the cache
			long long cachedDraws = 0;
			/// How many pose updates were put off until drawing, how many of them skipped the timelines that never change, and how many were never
			/// needed and so not applied
			long long deferredPoses = 0, shortenedPoses = 0, droppedPoses = 0;
			/// How many animations are cached and how many bytes they take
			int cachedAnimations = 0;
			size_t cachedBytes = 0;
			/// How many bytes are taken by animations that are being sampled, released when that is done
			size_t samplingBytes = 0;
			/// How much GPU memory the buffers and textures for skinning and instancing take, without the atlas
			size_t gpuBytes = 0;
		};
		static Statistics getStatistics();
	};
}

#endif
