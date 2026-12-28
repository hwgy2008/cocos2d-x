#ifndef SPINE_PLAYBACK_BAKEDANIMATIONS_H_
#define SPINE_PLAYBACK_BAKEDANIMATIONS_H_

#include <spine/playback/CachedAnimation.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace spine {
	class Animation;
	class SkeletonData;
	class Skin;

	namespace playback {

		/// An animation in a baked file. If skin is null, no skin is set.
		struct BakedAnimation {
			Skin *skin;
			Animation *animation;
			std::shared_ptr<const CachedAnimation> content;
		};

		/// Writes cached animations as bytes. Attachments are identified by their index in the skeleton data, so it can only be used with the same
		/// data.
		/// Returns false and the reason in error if the animation uses an attachment that is in no skin.
		bool writeBakedAnimations(SkeletonData &data, const std::vector<BakedAnimation> &animations, std::vector<unsigned char> &bytes, std::string &error);

		/// Reads it back. If the content is damaged, the version differs or the skeleton data does not match, returns false and the reason in error,
		/// and animations is not changed.
		/// No sequence of bytes can cause access out of bounds.
		bool readBakedAnimations(SkeletonData &data, const unsigned char *bytes, size_t size, std::vector<BakedAnimation> &animations, std::string &error);

		/// A digest of everything in the skeleton data that has an effect on positions and colors, including the scale for loading. The place of a
		/// texture in the atlas has no effect on it.
		uint64_t computeDataDigest(SkeletonData &data);

		uint64_t computeDigest(const unsigned char *bytes, size_t size);
	}
}

#endif
