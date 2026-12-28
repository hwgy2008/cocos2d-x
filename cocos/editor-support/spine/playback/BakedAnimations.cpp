#include <spine/playback/BakedAnimations.h>

#include <spine/playback/TimelineKeys.h>

#include <spine/Animation.h>
#include <spine/BoneData.h>
#include <spine/MeshAttachment.h>
#include <spine/RegionAttachment.h>
#include <spine/SkeletonData.h>
#include <spine/Skin.h>
#include <spine/SlotData.h>
#include <spine/Timeline.h>

#include <cmath>
#include <cstring>
#include <map>

namespace spine {
	namespace playback {

		namespace {
			// File format: magic number, version, digest of the skeleton data, number of animations, the animations, digest of all of this.
			// Numbers with several bytes are little endian, as on all platforms that cocos2d-x supports.
			const uint32_t MAGIC = 0x4B425053;// "SPBK"
			const uint32_t VERSION = 2;

			/// An FNV-1a digest that is computed byte by byte
			class Digest {
			public:
				void add(const void *bytes, size_t size) {
					const unsigned char *data = static_cast<const unsigned char *>(bytes);
					for (size_t i = 0; i < size; i++) _value = (_value ^ data[i]) * 0x100000001B3ull;
				}
				void add(float value) { add(&value, sizeof(value)); }
				void add(int value) { add(&value, sizeof(value)); }
				void add(const String &text) {
					add(static_cast<int>(text.length()));
					if (text.length()) add(text.buffer(), text.length());
				}
				void add(const Color &color) {
					add(color.r);
					add(color.g);
					add(color.b);
					add(color.a);
				}
				template<class T>
				void add(Vector<T> &values) {
					add(static_cast<int>(values.size()));
					if (values.size()) add(values.buffer(), values.size() * sizeof(T));
				}
				uint64_t getValue() const { return _value; }

			private:
				uint64_t _value = 0xCBF29CE484222325ull;
			};

			/// The attachments of all skins in the order they were loaded. The same file is always loaded in the same order.
			std::vector<Attachment *> listAttachments(SkeletonData &data) {
				std::vector<Attachment *> attachments;
				for (size_t i = 0; i < data.getSkins().size(); i++) {
					Skin::AttachmentMap::Entries entries = data.getSkins()[i]->getAttachments();
					while (entries.hasNext()) attachments.push_back(entries.next()._attachment);
				}
				return attachments;
			}

			class Writer {
			public:
				explicit Writer(std::vector<unsigned char> &bytes) : _bytes(bytes) {}

				template<class T>
				void write(T value) {
					writeArray(&value, 1);
				}
				template<class T>
				void writeArray(const T *values, size_t count) {
					const unsigned char *data = reinterpret_cast<const unsigned char *>(values);
					_bytes.insert(_bytes.end(), data, data + count * sizeof(T));
				}
				void writeString(const std::string &text) {
					write(static_cast<uint32_t>(text.size()));
					writeArray(text.data(), text.size());
				}

			private:
				std::vector<unsigned char> &_bytes;
			};

			struct BadFile {
				std::string reason;
			};

			class Reader {
			public:
				Reader(const unsigned char *bytes, size_t size) : _bytes(bytes), _remaining(size) {}

				template<class T>
				T read() {
					T value;
					readArray(&value, 1);
					return value;
				}
				template<class T>
				void readArray(T *values, size_t count) {
					if (count > _remaining / sizeof(T)) throw BadFile{"the content is incomplete"};
					if (count) std::memcpy(values, _bytes, count * sizeof(T));
					_bytes += count * sizeof(T);
					_remaining -= count * sizeof(T);
				}
				/// Reads a number of elements. Every element takes elementSize bytes at least, so there cannot be more than fit into the rest.
				/// Checking this first avoids to allocate too much.
				size_t readCount(size_t elementSize) {
					const uint32_t count = read<uint32_t>();
					if (count > _remaining / elementSize) throw BadFile{"there are more elements than the file can contain"};
					return count;
				}
				std::string readString() {
					std::string text(readCount(1), '\0');
					if (!text.empty()) readArray(&text[0], text.size());
					return text;
				}
				size_t getRemaining() const { return _remaining; }

			private:
				const unsigned char *_bytes;
				size_t _remaining;
			};

			std::string toString(const String &text) {
				return text.buffer() ? std::string(text.buffer(), text.length()) : std::string();
			}

			void writeAnimation(Writer &writer, const BakedAnimation &animation, const std::map<Attachment *, uint32_t> &attachmentIndices) {
				const CachedAnimation &content = *animation.content;
				writer.writeString(animation.skin ? toString(animation.skin->getName()) : std::string());
				writer.write<unsigned char>(animation.skin != nullptr);
				writer.writeString(toString(animation.animation->getName()));
				writer.write(content.maxError);

				writer.write(static_cast<uint32_t>(content.partLists.size()));
				for (const CachedAnimation::PartList &list : content.partLists) {
					writer.write(static_cast<uint32_t>(list.parts.size()));
					for (const CachedAnimation::Part &part : list.parts) {
						const auto found = attachmentIndices.find(part.attachment);
						if (found == attachmentIndices.end()) throw BadFile{"animation " + toString(animation.animation->getName()) + " uses attachment " + toString(part.attachment->getName()) + ", which is in no skin"};
						writer.write(static_cast<uint32_t>(part.slot->getIndex()));
						writer.write(found->second);
					}
				}
				writer.write(static_cast<uint32_t>(content.frames.size()));
				for (const CachedAnimation::Frame &frame : content.frames) {
					writer.write(frame.time);
					writer.write(static_cast<uint32_t>(frame.partList));
					writer.write<uint32_t>(frame.isHeld);
					writer.write(frame.firstPosition);
					writer.write(frame.firstColor);
					writer.write(frame.bounds);
				}
				writer.write(static_cast<uint32_t>(content.positions.size()));
				writer.writeArray(content.positions.data(), content.positions.size());
				writer.write(static_cast<uint32_t>(content.colors.size()));
				writer.writeArray(content.colors.data(), content.colors.size());
			}

			CachedAnimation::Part readPart(Reader &reader, SkeletonData &data, const std::vector<Attachment *> &attachments) {
				const uint32_t slotIndex = reader.read<uint32_t>(), attachmentIndex = reader.read<uint32_t>();
				if (slotIndex >= data.getSlots().size() || attachmentIndex >= attachments.size()) throw BadFile{"the index of a slot or attachment is out of range"};
				CachedAnimation::Part part;
				part.slot = data.getSlots()[slotIndex];
				part.hasDark = part.slot->hasDarkColor();
				Attachment &attachment = *attachments[attachmentIndex];
				part.isRegion = api::isType(attachment, RegionAttachment::rtti);
				if (!part.isRegion && !api::isType(attachment, MeshAttachment::rtti)) throw BadFile{"an attachment is neither a region nor a mesh"};
				part.vertexCount = part.isRegion ? 4 : static_cast<int>(static_cast<MeshAttachment &>(attachment).getWorldVerticesLength() / 2);
				part.attachment = &attachment;
				// There is no texture if the atlas lacks the image.
				if (!api::hasRegion(attachment)) throw BadFile{"an attachment has no texture"};
				return part;
			}

			BakedAnimation readAnimation(Reader &reader, SkeletonData &data, const std::vector<Attachment *> &attachments) {
				BakedAnimation animation;
				const std::string skinName = reader.readString();
				animation.skin = reader.read<unsigned char>() ? data.findSkin(skinName.c_str()) : nullptr;
				if (!animation.skin && !skinName.empty()) throw BadFile{"the skeleton data has no skin " + skinName};
				const std::string name = reader.readString();
				animation.animation = data.findAnimation(name.c_str());
				if (!animation.animation) throw BadFile{"the skeleton data has no animation " + name};

				std::shared_ptr<CachedAnimation> content(new CachedAnimation());
				content->maxError = reader.read<float>();
				if (!(content->maxError >= 0) || std::isinf(content->maxError)) throw BadFile{"the error is not a valid number"};
				content->partLists.resize(reader.readCount(sizeof(uint32_t)));
				for (CachedAnimation::PartList &list : content->partLists) {
					const size_t count = reader.readCount(2 * sizeof(uint32_t));
					for (size_t i = 0; i < count; i++) {
						list.parts.push_back(readPart(reader, data, attachments));
						list.vertexCount += list.parts.back().vertexCount;
						list.colorCount += list.parts.back().hasDark ? 8 : 4;
					}
				}
				const size_t frameCount = reader.readCount(5 * sizeof(uint32_t) + sizeof(Bounds));
				if (!frameCount) throw BadFile{"animation " + name + " is empty"};
				content->frames.reserve(frameCount);
				for (size_t i = 0; i < frameCount; i++) {
					CachedAnimation::Frame frame;
					frame.time = reader.read<float>();
					if (!std::isfinite(frame.time) || (i > 0 && !(frame.time > content->frames.back().time))) throw BadFile{"the times are not in ascending order"};
					const uint32_t partList = reader.read<uint32_t>(), isHeld = reader.read<uint32_t>();
					if (partList >= content->partLists.size() || isHeld > 1) throw BadFile{"the index of a list of slots is out of range"};
					frame.partList = static_cast<int>(partList);
					frame.isHeld = isHeld != 0;
					frame.firstPosition = reader.read<uint32_t>();
					frame.firstColor = reader.read<uint32_t>();
					frame.bounds = reader.read<Bounds>();
					if (!std::isfinite(frame.bounds.minX) || !std::isfinite(frame.bounds.minY) || !std::isfinite(frame.bounds.maxX) || !std::isfinite(frame.bounds.maxY)) throw BadFile{"the bounds are not valid numbers"};
					content->frames.push_back(frame);
				}
				content->positions.resize(reader.readCount(sizeof(uint16_t)));
				reader.readArray(content->positions.data(), content->positions.size());
				content->colors.resize(reader.readCount(sizeof(uint16_t)));
				reader.readArray(content->colors.data(), content->colors.size());
				for (const CachedAnimation::Frame &frame : content->frames) {
					const CachedAnimation::PartList &list = content->partLists[frame.partList];
					if (frame.firstPosition > content->positions.size() || content->positions.size() - frame.firstPosition < static_cast<size_t>(list.vertexCount) * 2 ||
						frame.firstColor > content->colors.size() || content->colors.size() - frame.firstColor < static_cast<size_t>(list.colorCount)) throw BadFile{"the position of vertices or colors is out of range"};
				}
				for (CachedAnimation::PartList &list : content->partLists) list.merge();
				animation.content = content;
				return animation;
			}
		}

		uint64_t computeDigest(const unsigned char *bytes, size_t size) {
			Digest digest;
			digest.add(bytes, size);
			return digest.getValue();
		}

		/// The digest is the same before and after keyframes were compacted.
		void addKeys(Digest &digest, Timeline &timeline) {
			Vector<float> &frames = api::getFrames(timeline);
			if (timeline.getRTTI().instanceOf(CurveTimeline::rtti)) {
				const TimelineKeys keys(static_cast<CurveTimeline &>(timeline));
				if (keys.isUnderstood()) {
					const size_t entries = api::getFrameEntries(timeline);
					std::vector<TimelineKeys::NeededKey> needed;
					keys.listNeeded(needed);
					for (const TimelineKeys::NeededKey &key : needed)
						for (size_t i = 0; i < entries; i++) digest.add(frames[key.index * entries + i]);
					return;
				}
			}
			digest.add(frames);
		}

		uint64_t computeDataDigest(SkeletonData &data) {
			Digest digest;
			// The digest that the Spine editor writes. It covers bones, constraints and animations, but neither the scale for loading nor the atlas.
			digest.add(data.getHash());
			digest.add(data.getVersion());
			for (size_t i = 0; i < data.getBones().size(); i++) {
				BoneData &bone = *data.getBones()[i];
				digest.add(bone.getName());
				digest.add(bone.getX());
				digest.add(bone.getY());
				digest.add(bone.getRotation());
				digest.add(bone.getScaleX());
				digest.add(bone.getScaleY());
				digest.add(bone.getShearX());
				digest.add(bone.getShearY());
				digest.add(bone.getTransformMode());
			}
			for (size_t i = 0; i < data.getSlots().size(); i++) {
				SlotData &slot = *data.getSlots()[i];
				digest.add(slot.getName());
				digest.add(slot.getColor());
				digest.add(static_cast<int>(slot.hasDarkColor()));
				if (slot.hasDarkColor()) digest.add(slot.getDarkColor());
				digest.add(slot.getAttachmentName());
				digest.add(static_cast<int>(slot.getBlendMode()));
			}
			for (Attachment *attachment : listAttachments(data)) {
				digest.add(attachment->getName());
				if (api::isType(*attachment, RegionAttachment::rtti)) {
					RegionAttachment &region = static_cast<RegionAttachment &>(*attachment);
					digest.add(region.getX());
					digest.add(region.getY());
					digest.add(region.getRotation());
					digest.add(region.getScaleX());
					digest.add(region.getScaleY());
					digest.add(region.getWidth());
					digest.add(region.getHeight());
					digest.add(region.getColor());
				} else if (api::isType(*attachment, MeshAttachment::rtti)) {
					MeshAttachment &mesh = static_cast<MeshAttachment &>(*attachment);
					digest.add(mesh.getBones());
					digest.add(mesh.getVertices());
					digest.add(static_cast<int>(mesh.getWorldVerticesLength()));
					digest.add(mesh.getColor());
				}
				api::visitTrims(*attachment, [](void *context, float value) { static_cast<Digest *>(context)->add(value); }, &digest);
			}
			for (size_t i = 0; i < data.getAnimations().size(); i++) {
				Animation &animation = *data.getAnimations()[i];
				digest.add(animation.getName());
				digest.add(animation.getDuration());
				for (size_t k = 0; k < animation.getTimelines().size(); k++) addKeys(digest, *animation.getTimelines()[k]);
			}
			return digest.getValue();
		}

		bool writeBakedAnimations(SkeletonData &data, const std::vector<BakedAnimation> &animations, std::vector<unsigned char> &bytes, std::string &error) {
			bytes.clear();
			Writer writer(bytes);
			writer.write(MAGIC);
			writer.write(VERSION);
			writer.write(computeDataDigest(data));
			writer.write(static_cast<uint32_t>(animations.size()));
			std::map<Attachment *, uint32_t> attachmentIndices;
			const std::vector<Attachment *> attachments = listAttachments(data);
			for (size_t i = 0; i < attachments.size(); i++) attachmentIndices.insert(std::make_pair(attachments[i], static_cast<uint32_t>(i)));
			try {
				for (const BakedAnimation &animation : animations) writeAnimation(writer, animation, attachmentIndices);
			} catch (const BadFile &bad) {
				error = bad.reason;
				return false;
			}
			writer.write(computeDigest(bytes.data(), bytes.size()));
			return true;
		}

		bool readBakedAnimations(SkeletonData &data, const unsigned char *bytes, size_t size, std::vector<BakedAnimation> &animations, std::string &error) {
			try {
				Reader reader(bytes, size);
				if (reader.read<uint32_t>() != MAGIC) throw BadFile{"this is not a baked file"};
				const uint32_t version = reader.read<uint32_t>();
				if (version != VERSION) throw BadFile{"the version of the file is " + std::to_string(version) + ", but only this version can be read: " + std::to_string(VERSION)};
				if (size < sizeof(uint64_t)) throw BadFile{"the content is incomplete"};
				uint64_t digest;
				std::memcpy(&digest, bytes + size - sizeof(digest), sizeof(digest));
				if (digest != computeDigest(bytes, size - sizeof(digest))) throw BadFile{"the digest does not match, the file is damaged"};
				if (reader.read<uint64_t>() != computeDataDigest(data)) throw BadFile{"it does not match the skeleton data. The skeleton, the trimming in the atlas or the scale was changed after baking, so it has to be baked again"};
				const size_t count = reader.readCount(1);
				const std::vector<Attachment *> attachments = listAttachments(data);
				std::vector<BakedAnimation> result;
				for (size_t i = 0; i < count; i++) result.push_back(readAnimation(reader, data, attachments));
				if (reader.getRemaining() != sizeof(uint64_t)) throw BadFile{"there is something after the end"};
				animations.swap(result);
				return true;
			} catch (const BadFile &bad) {
				error = bad.reason;
				return false;
			}
		}
	}
}
