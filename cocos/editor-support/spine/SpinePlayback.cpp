#include <spine/SpinePlayback.h>

#include <spine/NodeScheduler.h>
#include <spine/SharedSkeletonData.h>
#include <spine/playback/SkeletonPose.h>
#include <spine/playback/AnimationCache.h>
#include <spine/playback/BakedAnimations.h>
#include <spine/playback/KeyCompactor.h>
#include <spine/playback/StoredDrawList.h>
#include <spine/spine-cocos2dx.h>
#include <spine/v4/GpuMemory.h>

#include "json/document-wrapper.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <tuple>

USING_NS_CC;

namespace spine {

	namespace {
		typedef std::map<std::string, std::shared_ptr<const SpineConfig>> ConfigMap;

		struct Settings {
			ConfigMap configs;
			/// The skeleton data that preload keeps
			std::map<std::tuple<std::string, std::string, float>, std::shared_ptr<SharedSkeletonData>> preloaded;
		};

		// Never destroyed: the textures in it can only be released while the engine exists, which may be gone when static objects are destructed.
		Settings &getSettings() {
			static Settings *settings = new Settings();
			return *settings;
		}

		bool hasJsonExtension(const std::string &file) {
			return file.size() >= 5 && file.compare(file.size() - 5, 5, ".json") == 0;
		}

		std::shared_ptr<SharedSkeletonData> loadShared(const std::string &skeletonFile, const std::string &atlasFile, float scale, std::string &error) {
			const std::shared_ptr<const SpineConfig> config = SpinePlayback::findConfig(skeletonFile);
			return SharedSkeletonData::load(skeletonFile, atlasFile, scale, hasJsonExtension(skeletonFile), error, !config || config->compactKeys);
		}

		/// The first error that was met while reading
		struct ConfigError {
			std::string text;
		};

		void readMode(const rapidjson::Value &value, const std::string &path, SpineConfig &config) {
			const std::pair<const char *, PlayMode> NAMES[] = {{"exact", PlayMode::Exact}, {"cached", PlayMode::Cached}, {"gpuSkinned", PlayMode::GpuSkinned}, {"gpuInstanced", PlayMode::GpuInstanced}, {"original", PlayMode::Original}};
			std::string known;
			for (const auto &name : NAMES) {
				if (value.IsString() && !std::strcmp(value.GetString(), name.first)) {
					config.mode = name.second;
					return;
				}
				known += (known.empty() ? "" : ", ") + std::string(name.first);
			}
			throw ConfigError{path + " must be one of " + known + (value.IsString() ? std::string(", but it is ") + value.GetString() : ", but it is not a string")};
		}

		SpineConfig readConfig(const rapidjson::Value &value, const std::string &path, SpineConfig config) {
			if (!value.IsObject()) throw ConfigError{path + " must be an object"};
			for (auto member = value.MemberBegin(); member != value.MemberEnd(); ++member) {
				const std::string name = member->name.GetString(), memberPath = path + "." + name;
				if (name == "mode") readMode(member->value, memberPath, config);
				else if (name == "shareData") {
					if (!member->value.IsBool()) throw ConfigError{memberPath + " must be true or false"};
					config.shareData = member->value.GetBool();
				} else if (name == "compactKeys") {
					if (!member->value.IsBool()) throw ConfigError{memberPath + " must be true or false"};
					config.compactKeys = member->value.GetBool();
				} else if (name == "bakedFile") {
					if (!member->value.IsString()) throw ConfigError{memberPath + " must be a file name"};
					config.bakedFile = member->value.GetString();
				} else if (name == "maxErrorPixels") {
					if (!member->value.IsNumber() || !(member->value.GetDouble() > 0)) throw ConfigError{memberPath + " must be a number greater than 0"};
					config.maxErrorPixels = static_cast<float>(member->value.GetDouble());
				} else
					throw ConfigError{memberPath + " is not a known setting"};
			}
			return config;
		}

		void checkConfig(const SpineConfig &config, const std::string &path) {
			if ((config.mode == PlayMode::Cached || config.mode == PlayMode::GpuInstanced) && !config.shareData) throw ConfigError{path + ": shareData must be true if mode is cached or gpuInstanced, or no other node could share the cache"};
		}
	}

	SpineConfig::SpineConfig() : mode(SkeletonRenderer::getDefaultPlayMode()) {
	}

	void SpinePlayback::configure(const std::string &skeletonFile, const SpineConfig &config) {
		getSettings().configs[skeletonFile] = std::make_shared<const SpineConfig>(config);
	}

	bool SpinePlayback::loadConfig(const std::string &jsonFile, std::string &error) {
		const std::string text = FileUtils::getInstance()->getStringFromFile(jsonFile);
		if (text.empty()) {
			error = jsonFile + " does not exist or is empty";
			return false;
		}
		rapidjson::Document document;
		document.Parse<0>(text.c_str());
		if (document.HasParseError()) {
			const size_t offset = std::min(static_cast<size_t>(document.GetErrorOffset()), text.size());
			error = StringUtils::format("%s is not valid JSON, see line %d", jsonFile.c_str(), static_cast<int>(std::count(text.begin(), text.begin() + offset, '\n')) + 1);
			return false;
		}
		ConfigMap configs;
		SpineConfig defaults;
		int threads = 0;
		double budget = 0;
		try {
			if (!document.IsObject()) throw ConfigError{"the outermost value must be an object"};
			// What a skeleton does not specify comes from default, so that is read first.
			if (document.HasMember("default")) defaults = readConfig(document["default"], "default", defaults);
			for (auto member = document.MemberBegin(); member != document.MemberEnd(); ++member) {
				const std::string name = member->name.GetString();
				if (name == "default") continue;
				if (name == "threads") {
					if (!member->value.IsInt() || member->value.GetInt() < 1) throw ConfigError{"threads must be an integer of at least 1"};
					threads = member->value.GetInt();
				} else if (name == "cacheBudgetMB") {
					if (!member->value.IsNumber() || !(member->value.GetDouble() > 0)) throw ConfigError{"cacheBudgetMB must be a number greater than 0"};
					budget = member->value.GetDouble();
				} else if (name == "skeletons") {
					if (!member->value.IsObject()) throw ConfigError{"skeletons must be an object"};
					for (auto skeleton = member->value.MemberBegin(); skeleton != member->value.MemberEnd(); ++skeleton) {
						const std::string file = skeleton->name.GetString();
						if (!FileUtils::getInstance()->isFileExist(file)) throw ConfigError{"the skeleton file " + file + " in skeletons does not exist"};
						const SpineConfig config = readConfig(skeleton->value, "skeletons." + file, defaults);
						checkConfig(config, "skeletons." + file);
						configs[file] = std::make_shared<const SpineConfig>(config);
					}
				} else
					throw ConfigError{name + " is not a known setting"};
			}
		} catch (const ConfigError &e) {
			error = jsonFile + ": " + e.text;
			return false;
		}
		if (document.HasMember("default")) SkeletonRenderer::setDefaultPlayMode(defaults.mode);
		if (threads) SkeletonRenderer::setThreadCount(threads);
		if (budget > 0) setCacheBudget(static_cast<size_t>(budget * 1024 * 1024));
		getSettings().configs.swap(configs);
		return true;
	}

	std::shared_ptr<const SpineConfig> SpinePlayback::findConfig(const std::string &skeletonFile) {
		const ConfigMap &configs = getSettings().configs;
		const auto found = configs.find(skeletonFile);
		return found == configs.end() ? nullptr : found->second;
	}

	void SpinePlayback::clearConfig() {
		getSettings().configs.clear();
	}

	bool SpinePlayback::preload(const std::string &skeletonFile, const std::string &atlasFile, float scale, std::string &error) {
		std::shared_ptr<SharedSkeletonData> data = loadShared(skeletonFile, atlasFile, scale, error);
		if (!data) return false;
		getSettings().preloaded[std::make_tuple(skeletonFile, atlasFile, scale)] = data;
		return true;
	}

	void SpinePlayback::unload(const std::string &skeletonFile, const std::string &atlasFile, float scale) {
		getSettings().preloaded.erase(std::make_tuple(skeletonFile, atlasFile, scale));
	}

	void SpinePlayback::unloadAll() {
		getSettings().preloaded.clear();
	}

	void SpinePlayback::invalidateData(SkeletonData *data) {
		// Nodes hold caches, copies and meshes in GPU memory. They let go of them first, and the meshes are released with that. Nodes that are not in
		// the scene hold none.
		for (SkeletonRenderer *node : NodeScheduler::getInstance().getNodes())
			if (node->_skeleton && node->_skeleton->getData() == data) node->invalidateDataUsers();
		playback::AnimationCache::getInstance().invalidateData(data);
	}

	size_t SpinePlayback::compactData(SkeletonData *data) {
		const playback::CompactionResult result = playback::compactKeys(*data);
		// Nodes that were created before may still use it.
		invalidateData(data);
		return result.bytesBefore - result.bytesAfter;
	}

	void SpinePlayback::purge() {
		playback::AnimationCache::getInstance().purge();
		NodeScheduler::getInstance().releaseIdle();
	}

	bool SpinePlayback::bake(const std::string &skeletonFile, const std::string &atlasFile, float scale, const BakeOptions &options, const std::string &outputFile, std::vector<std::string> &skipped, std::string &error) {
		skipped.clear();
		const std::shared_ptr<SharedSkeletonData> shared = loadShared(skeletonFile, atlasFile, scale, error);
		if (!shared) return false;
		SkeletonData &data = *shared->getData();
		std::vector<Animation *> chosen;
		for (const std::string &name : options.animations) {
			chosen.push_back(data.findAnimation(name.c_str()));
			if (!chosen.back()) {
				error = skeletonFile + " has no animation " + name;
				return false;
			}
		}
		if (chosen.empty())
			for (size_t i = 0; i < data.getAnimations().size(); i++) chosen.push_back(data.getAnimations()[i]);
		const playback::AnimationCache &cache = playback::AnimationCache::getInstance();
		size_t totalBytes = 0;
		std::vector<playback::BakedAnimation> animations;
		for (const std::string &name : options.skins) {
			Skin *skin = name.empty() ? nullptr : data.findSkin(name.c_str());
			if (!skin && !name.empty()) {
				error = skeletonFile + " has no skin " + name;
				return false;
			}
			for (Animation *animation : chosen) {
				const std::shared_ptr<const playback::CachedAnimation> content = playback::AnimationCache::sampleNow(data, skin, *animation, options.maxError);
				if (!content || content->getSize() > cache.getAnimationLimit() || totalBytes + content->getSize() > cache.getBudget()) {
					skipped.push_back(animation->getName().buffer());
					continue;
				}
				totalBytes += content->getSize();
				animations.push_back({skin, animation, content});
			}
		}
		std::vector<unsigned char> bytes;
		if (!playback::writeBakedAnimations(data, animations, bytes, error)) return false;
		Data content;
		content.copy(bytes.data(), static_cast<ssize_t>(bytes.size()));
		if (!FileUtils::getInstance()->writeDataToFile(content, outputFile)) {
			error = "cannot write to " + outputFile;
			return false;
		}
		return true;
	}

	void SpinePlayback::setCacheBudget(size_t bytes) {
		playback::AnimationCache::getInstance().setBudget(bytes);
	}

	size_t SpinePlayback::getCacheBudget() {
		return playback::AnimationCache::getInstance().getBudget();
	}

	SpinePlayback::Statistics SpinePlayback::getStatistics() {
		Statistics statistics;
		statistics.keptDraws = NodeScheduler::getInstance().getKeptDraws();
		for (const SkeletonRenderer *node : NodeScheduler::getInstance().getNodes())
			if (node->_result.kept) statistics.keptBytes += node->_result.kept->getSize();
		const playback::AnimationCache &cache = playback::AnimationCache::getInstance();
		statistics.cachedDraws = NodeScheduler::getInstance().getStatistics().cached;
		const NodeScheduler::PoseCounts &poses = NodeScheduler::getInstance().getPoseCounts();
		statistics.deferredPoses = poses.deferred;
		statistics.shortenedPoses = poses.shortened;
		statistics.droppedPoses = poses.dropped;
		statistics.cachedAnimations = cache.getReadyCount();
		statistics.cachedBytes = cache.getUsedBytes();
		statistics.samplingBytes = cache.getSamplingBytes();
		statistics.gpuBytes = GpuMemory::getUsedBytes();
		return statistics;
	}
}
