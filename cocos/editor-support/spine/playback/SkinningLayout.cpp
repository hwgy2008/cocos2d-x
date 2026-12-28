#include <spine/playback/SkinningLayout.h>

#include <spine/playback/DrawListWriter.h>
#include <spine/playback/SkeletonPose.h>

#include <spine/Attachment.h>
#include <spine/Bone.h>
#include <spine/BoneData.h>
#include <spine/ClippingAttachment.h>
#include <spine/MeshAttachment.h>
#include <spine/RegionAttachment.h>
#include <spine/Skeleton.h>
#include <spine/Slot.h>
#include <spine/SlotData.h>

#include <algorithm>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			uint32_t getIdentity(Attachment &attachment, bool isRegion) {
				if (!isRegion) return static_cast<uint32_t>(static_cast<MeshAttachment &>(attachment).getId());
				uint32_t hash = 2166136261u;
				auto add = [&](float value) {
					uint32_t bits;
					std::memcpy(&bits, &value, sizeof(bits));
					hash = (hash ^ bits) * 16777619u;
				};
				Vector<float> &corners = api::getCorners(attachment);
				const api::ImageUVs uvs = api::getUVs(attachment);
				for (size_t i = 0; i < corners.size(); i++) add(corners[i]);
				for (int i = 0; i < 4; i++) {
					add(uvs.values[i * uvs.stride]);
					add(uvs.values[i * uvs.stride + 1]);
				}
				return hash;
			}

			/// The position of value in list, it is added to the end if it is missing.
			int findOrAdd(std::vector<int> &list, int value) {
				const auto found = std::find(list.begin(), list.end(), value);
				if (found != list.end()) return static_cast<int>(found - list.begin());
				list.push_back(value);
				return static_cast<int>(list.size()) - 1;
			}

			/// The vertices of a slot, the bone indices are still those of the skeleton
			struct PartVertices {
				std::vector<SkinningLayout::Vertex> vertices;
				std::vector<int> bones;
			};

			void addInfluence(PartVertices &part, SkinningLayout::Vertex &vertex, int slot, float x, float y, float weight, int bone) {
				vertex.influences[slot][0] = x;
				vertex.influences[slot][1] = y;
				vertex.influences[slot][2] = weight;
				vertex.influences[slot][3] = static_cast<float>(bone);
				findOrAdd(part.bones, bone);
			}

			SkinningLayout::Blocker readPart(Skeleton &skeleton, const SkinnedPart &skinned, PartVertices &part) {
				const int ownBone = skeleton.getSlots()[skinned.slot->getIndex()]->getBone().getData().getIndex();
				const SkinningLayout::Vertex EMPTY = {};
				if (skinned.isRegion) {
					// The order of the vertices is bottom right, bottom left, top left, top right.
					Vector<float> &offset = api::getCorners(*skinned.attachment);
					const int CORNERS[] = {3, 0, 1, 2};
					for (int corner : CORNERS) {
						SkinningLayout::Vertex vertex = EMPTY;
						addInfluence(part, vertex, 0, offset[corner * 2], offset[corner * 2 + 1], 1, ownBone);
						part.vertices.push_back(vertex);
					}
					return SkinningLayout::Blocker::None;
				}
				MeshAttachment &mesh = static_cast<MeshAttachment &>(*skinned.attachment);
				auto &bones = mesh.getBones();
				Vector<float> &positions = mesh.getVertices();
				const int count = static_cast<int>(mesh.getWorldVerticesLength() / 2);
				if (bones.size() == 0) {
					for (int i = 0; i < count; i++) {
						SkinningLayout::Vertex vertex = EMPTY;
						addInfluence(part, vertex, 0, positions[i * 2], positions[i * 2 + 1], 1, ownBone);
						part.vertices.push_back(vertex);
					}
					return SkinningLayout::Blocker::None;
				}
				size_t next = 0, position = 0;
				for (int i = 0; i < count; i++) {
					SkinningLayout::Vertex vertex = EMPTY;
					const int influences = static_cast<int>(bones[next++]);
					if (influences > SkinningLayout::MAX_INFLUENCES) return SkinningLayout::Blocker::TooManyBones;
					for (int k = 0; k < influences; k++, position += 3) addInfluence(part, vertex, k, positions[position], positions[position + 1], positions[position + 2], static_cast<int>(bones[next++]));
					part.vertices.push_back(vertex);
				}
				return SkinningLayout::Blocker::None;
			}

			/// The number of bones including those in added.
			size_t countUnion(const std::vector<int> &bones, const std::vector<int> &added) {
				size_t count = bones.size();
				for (int bone : added) count += std::find(bones.begin(), bones.end(), bone) == bones.end();
				return count;
			}
		}

		SkinningLayout::Blocker SkinningLayout::collectParts(const DrawInput &input, std::vector<SkinnedPart> &parts) {
			parts.clear();
			Vector<Slot *> &drawOrder = input.skeleton->getDrawOrder();
			for (size_t i = 0; i < drawOrder.size(); i++) {
				Slot &slot = *drawOrder[i];
				Attachment *attachment = slot.getAttachment();
				const int slotIndex = slot.getData().getIndex();
				if (!attachment || slotIndex < input.startSlotIndex || slotIndex > input.endSlotIndex || !slot.getBone().isActive()) continue;
				if (api::isType(*attachment, ClippingAttachment::rtti)) return Blocker::HasClipping;
				SkinnedPart part;
				part.slot = &slot.getData();
				part.isRegion = api::isType(*attachment, RegionAttachment::rtti);
				if (!part.isRegion && !api::isType(*attachment, MeshAttachment::rtti)) continue;
				if (!part.isRegion && !isUndeformed(attachment, slot.getDeform())) return Blocker::Deformed;
				part.attachment = attachment;
				// An attachment without a texture cannot be drawn, see DrawListBuilder::getSlotWithoutRegion.
				if (!api::hasRegion(*attachment)) continue;
				part.identity = getIdentity(*attachment, part.isRegion);
				parts.push_back(part);
			}
			return Blocker::None;
		}

		SkinningLayout::Blocker SkinningLayout::build(Skeleton &skeleton, const std::vector<SkinnedPart> &skinnedParts) {
			parts = skinnedParts;
			for (size_t i = 0; i < parts.size(); i++) {
				PartVertices part;
				const Blocker blocker = readPart(skeleton, parts[i], part);
				if (blocker != Blocker::None) return blocker;
				if (part.bones.size() > static_cast<size_t>(MAX_BONES)) return Blocker::TooManyBones;
				const PartGeometry geometry = getPartGeometry(*parts[i].slot, *parts[i].attachment, parts[i].isRegion, static_cast<int>(part.vertices.size()));
				if (vertices.size() + part.vertices.size() > 65535) return Blocker::TooManyVertices;

				if (draws.empty() || draws.back().texture != geometry.texture || draws.back().blendMode != geometry.blendMode ||
					draws.back().parts.size() >= static_cast<size_t>(MAX_PARTS) || countUnion(draws.back().bones, part.bones) > static_cast<size_t>(MAX_BONES)) {
					Draw draw;
					draw.texture = geometry.texture;
					draw.blendMode = geometry.blendMode;
					draw.firstIndex = static_cast<int>(indices.size());
					draw.indexCount = 0;
					draws.push_back(draw);
				}
				Draw &draw = draws.back();
				const int firstVertex = static_cast<int>(vertices.size());
				for (size_t v = 0; v < part.vertices.size(); v++) {
					Vertex vertex = part.vertices[v];
					vertex.u = geometry.uvs[v * geometry.uvStride];
					vertex.v = geometry.uvs[v * geometry.uvStride + 1];
					vertex.part = static_cast<float>(draw.parts.size());
					for (float(&influence)[4] : vertex.influences) {
						if (influence[2] == 0) {
							// The shader also reads influences that are not used, so they point to a bone that always exists.
							influence[3] = 0;
							continue;
						}
						const int bone = static_cast<int>(influence[3]);
						extendBounds(bone, influence[0], influence[1]);
						influence[3] = static_cast<float>(findOrAdd(draw.bones, bone));
					}
					vertices.push_back(vertex);
				}
				for (int k = 0; k < geometry.indexCount; k++) indices.push_back(static_cast<unsigned short>(firstVertex + geometry.triangles[k]));
				draw.indexCount += geometry.indexCount;
				draw.parts.push_back(static_cast<int>(i));
			}
			return Blocker::None;
		}

		void SkinningLayout::extendBounds(int bone, float x, float y) {
			for (BoneBounds &bounds : _boneBounds) {
				if (bounds.bone != bone) continue;
				bounds.local.minX = std::min(bounds.local.minX, x);
				bounds.local.minY = std::min(bounds.local.minY, y);
				bounds.local.maxX = std::max(bounds.local.maxX, x);
				bounds.local.maxY = std::max(bounds.local.maxY, y);
				return;
			}
			_boneBounds.push_back({bone, {x, y, x, y}});
		}

		Bounds SkinningLayout::getBounds(Skeleton &skeleton) const {
			// A vertex is the weighted average of its positions under every bone, and the weights add up to 1. So it is always within the range of
			// these positions.
			Bounds bounds = {0, 0, 0, 0};
			bool isFirst = true;
			for (const BoneBounds &item : _boneBounds) {
				auto &bone = *skeleton.getBones()[item.bone];
				for (int corner = 0; corner < 4; corner++) {
					const float localX = corner & 1 ? item.local.maxX : item.local.minX, localY = corner & 2 ? item.local.maxY : item.local.minY;
					const float x = localX * bone.getA() + localY * bone.getB() + bone.getWorldX(), y = localX * bone.getC() + localY * bone.getD() + bone.getWorldY();
					bounds.minX = isFirst ? x : std::min(bounds.minX, x);
					bounds.minY = isFirst ? y : std::min(bounds.minY, y);
					bounds.maxX = isFirst ? x : std::max(bounds.maxX, x);
					bounds.maxY = isFirst ? y : std::max(bounds.maxY, y);
					isFirst = false;
				}
			}
			return bounds;
		}
	}
}
