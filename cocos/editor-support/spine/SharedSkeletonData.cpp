#include <spine/SharedSkeletonData.h>

#include <spine/EngineEvents.h>
#include <spine/playback/AnimationCache.h>
#include <spine/playback/BakedAnimations.h>
#include <spine/playback/KeyCompactor.h>
#include <spine/spine-cocos2dx.h>

#include <map>
#include <tuple>

namespace spine {

	namespace {
		typedef std::tuple<std::string, std::string, float, bool> Key;
		typedef std::map<Key, std::weak_ptr<SharedSkeletonData>> Registry;

		// Never destroyed: static nodes may be destructed when the program exits and still need this table then.
		Registry &getRegistry() {
			static Registry *registry = new Registry();
			return *registry;
		}

		template<class Reader>
		SkeletonData *read(AttachmentLoader &loader, const std::string &file, float scale, std::string &error) {
			Reader reader(&loader);
			reader.setScale(scale);
			SkeletonData *data = reader.readSkeletonDataFile(file.c_str());
			if (!data) error = "cannot read the skeleton file " + file + (reader.getError().isEmpty() ? std::string() : std::string(": ") + reader.getError().buffer());
			return data;
		}
	}

	std::shared_ptr<SharedSkeletonData> SharedSkeletonData::load(const std::string &skeletonFile, const std::string &atlasFile, float scale, bool isJson, std::string &error, bool compactsKeys) {
		const Key key(skeletonFile, atlasFile, scale, isJson);
		const auto found = getRegistry().find(key);
		if (found != getRegistry().end()) {
			if (std::shared_ptr<SharedSkeletonData> shared = found->second.lock()) return shared;
		}
		std::shared_ptr<SharedSkeletonData> loaded(new SharedSkeletonData(), [key](SharedSkeletonData *instance) {
			const auto registered = getRegistry().find(key);
			if (registered != getRegistry().end() && registered->second.expired()) getRegistry().erase(registered);
			delete instance;
		});
		EngineEvents::watch();
		static Cocos2dTextureLoader textureLoader;
		loaded->_atlas.reset(new (__FILE__, __LINE__) Atlas(atlasFile.c_str(), &textureLoader, true));
		if (loaded->_atlas->getPages().size() == 0) {
			error = "the atlas file " + atlasFile + " does not exist or is empty";
			return nullptr;
		}
		loaded->_attachmentLoader.reset(new (__FILE__, __LINE__) Cocos2dAtlasAttachmentLoader(loaded->_atlas.get()));
		loaded->_data = isJson ? read<SkeletonJson>(*loaded->_attachmentLoader, skeletonFile, scale, error) : read<SkeletonBinary>(*loaded->_attachmentLoader, skeletonFile, scale, error);
		if (!loaded->_data) return nullptr;
		if (compactsKeys) playback::compactKeys(*loaded->_data);
		// After it was registered, cached animations stay with this data and are not released when nodes leave the scene.
		playback::AnimationCache::getInstance().retainData(loaded->_data);
		getRegistry()[key] = loaded;
		return loaded;
	}

	bool SharedSkeletonData::loadBakedFile(const std::string &file, std::string &error) {
		if (_bakedFile == file) return true;
		_bakedFile = file;
		const cocos2d::Data content = cocos2d::FileUtils::getInstance()->getDataFromFile(file);
		if (content.isNull()) {
			error = "the baked file " + file + " does not exist or is empty";
			return false;
		}
		std::vector<playback::BakedAnimation> animations;
		if (!playback::readBakedAnimations(*_data, content.getBytes(), static_cast<size_t>(content.getSize()), animations, error)) {
			error = "the baked file " + file + ": " + error;
			return false;
		}
		const unsigned int frame = cocos2d::Director::getInstance()->getTotalFrames();
		for (const playback::BakedAnimation &animation : animations) playback::AnimationCache::getInstance().insert(_data, animation.skin, animation.animation, animation.content, frame);
		return true;
	}

	SharedSkeletonData::~SharedSkeletonData() {
		if (_data) playback::AnimationCache::getInstance().releaseData(_data);
		// Attachments refer to regions of the atlas, so the skeleton data is released first.
		delete _data;
	}
}
