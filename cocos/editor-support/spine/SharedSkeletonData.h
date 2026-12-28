#ifndef SPINE_SHAREDSKELETONDATA_H_
#define SPINE_SHAREDSKELETONDATA_H_

#include <spine/spine.h>

#include <memory>
#include <string>

namespace spine {

	/// Skeleton data and an atlas that were loaded from files and are shared by several nodes. Destroyed when the last user releases it. Only used on
	/// the main thread.
	class SharedSkeletonData {
	public:
		/// The same arguments return the same object. Returns null and the reason in error if loading fails.
		/// compactsKeys: removes keyframes that are not needed, see playback::compactKeys. What was loaded before is not changed.
		static std::shared_ptr<SharedSkeletonData> load(const std::string &skeletonFile, const std::string &atlasFile, float scale, bool isJson, std::string &error, bool compactsKeys = true);

		~SharedSkeletonData();

		SkeletonData *getData() const { return _data; }

		/// Reads a baked file. Its animations can be used directly without sampling. A file is only read once, and not tried again if it failed.
		/// Returns false and the reason in error if it cannot be read.
		bool loadBakedFile(const std::string &file, std::string &error);

		/// The game may have a pointer to this data, so its content can be changed at any time.
		void setExposed() { _isExposed = true; }
		bool isExposed() const { return _isExposed; }

	private:
		SharedSkeletonData() {}

		std::unique_ptr<Atlas> _atlas;
		std::unique_ptr<AttachmentLoader> _attachmentLoader;
		SkeletonData *_data = nullptr;
		bool _isExposed = false;
		std::string _bakedFile;
	};
}

#endif
