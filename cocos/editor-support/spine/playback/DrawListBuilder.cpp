#include <spine/playback/DrawListBuilder.h>
#include <spine/playback/FrameArena.h>

#include <spine/Attachment.h>
#include <spine/Bone.h>
#include <spine/ClippingAttachment.h>
#include <spine/MeshAttachment.h>
#include <spine/RegionAttachment.h>
#include <spine/Skeleton.h>
#include <spine/SkeletonClipping.h>
#include <spine/Slot.h>
#include <spine/SlotData.h>
#include <spine/VertexAttachment.h>

#include <algorithm>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			bool isSelected(Slot &slot, const DrawInput &input, bool isLimited) {
				if (isLimited) {
					const int slotIndex = slot.getData().getIndex();
					if (slotIndex < input.startSlotIndex || slotIndex > input.endSlotIndex) return false;
				}
				return slot.getBone().isActive();
			}

			unsigned char toByte(float value) {
				return static_cast<unsigned char>(std::max(0.f, std::min(value, 1.f)) * 255.f);
			}

			template<class T>
			void ensureSize(std::vector<T> &buffer, size_t size) {
				if (buffer.size() < size) buffer.resize(std::max(size, buffer.size() * 2));
			}
		}

		void packColor(const Color &color, unsigned char *bytes) {
			bytes[0] = toByte(color.r);
			bytes[1] = toByte(color.g);
			bytes[2] = toByte(color.b);
			bytes[3] = toByte(color.a);
		}

		Color getPartColor(const DrawInput &input, Slot &slot, Attachment &attachment, bool isRegion, Color &dark) {
			// The order of the multiplications has an effect on rounding. It is the same as in spine-cocos2dx, so that the results are exactly equal.
			Color color(isRegion ? static_cast<RegionAttachment &>(attachment).getColor() : static_cast<MeshAttachment &>(attachment).getColor());
			const Color &skeletonColor = input.skeleton->getColor();
			const Color &slotColor = slot.getColor();
			color.a *= input.tint.a * skeletonColor.a * slotColor.a;
			color.r *= input.tint.r * skeletonColor.r * slotColor.r;
			color.g *= input.tint.g * skeletonColor.g * slotColor.g;
			color.b *= input.tint.b * skeletonColor.b * slotColor.b;
			if (input.premultipliedAlpha) {
				color.r *= color.a;
				color.g *= color.a;
				color.b *= color.a;
			}
			dark.set(0, 0, 0, 0);
			if (slot.hasDarkColor()) dark = slot.getDarkColor();
			dark.a = input.premultipliedAlpha ? 1.f : 0.f;
			return color;
		}

		PartColors getPartColors(const DrawInput &input, Slot &slot, Attachment &attachment, bool isRegion) {
			PartColors colors = {};
			Color dark;
			const Color light = getPartColor(input, slot, attachment, isRegion, dark);
			colors.transparent = light.a == 0;
			packColor(light, colors.light);
			if (input.twoColorTint) packColor(dark, colors.dark);
			return colors;
		}

		bool DrawListBuilder::computePositions(const DrawInput &input, FrameArena &arena, Bounds &bounds, const BatchLimits *limits) {
			_writer.begin(arena, input.twoColorTint);
			_isBoundsOnly = false;
			_limits = limits;
			return collect(input, bounds);
		}

		bool DrawListBuilder::computeBounds(const DrawInput &input, Bounds &bounds) {
			_isBoundsOnly = true;
			return collect(input, bounds);
		}

		bool DrawListBuilder::collect(const DrawInput &input, Bounds &bounds) {
			_entries.clear();
			_detachedCount = 0;
			_inPlaceVertexCount = 0;
			_hasGeometry = false;
			_transform.begin();
			_slotWithoutRegion = nullptr;

			_skeleton = input.skeleton;
			Vector<Slot *> &drawOrder = input.skeleton->getDrawOrder();
			// Once there is a clipping area, the number of vertices of a slot may change, so the positions are put somewhere else first.
			bool clippingStarted = false;
			const bool isLimited = input.startSlotIndex > 0 || input.endSlotIndex < static_cast<int>(drawOrder.size()) - 1;
			for (size_t i = 0, n = drawOrder.size(); i < n; ++i) {
				Slot &slot = *drawOrder[i];
				Attachment *attachment = slot.getAttachment();
				if (attachment && isSelected(slot, input, isLimited)) {
					if (api::isType(*attachment, ClippingAttachment::rtti)) {
						Entry entry = {};
						entry.slot = &slot;
						entry.attachment = attachment;
						entry.kind = EntryKind::ClipStart;
						_entries.push_back(entry);
						clippingStarted = true;
						continue;
					}
					if (slot.getColor().a != 0) {
						if (api::isType(*attachment, RegionAttachment::rtti)) {
							if (static_cast<RegionAttachment *>(attachment)->getColor().a != 0) {
								addGeometry(input, slot, *attachment, EntryKind::Region, clippingStarted, bounds);
								continue;
							}
						} else if (api::isType(*attachment, MeshAttachment::rtti)) {
							if (static_cast<MeshAttachment *>(attachment)->getColor().a != 0) {
								addGeometry(input, slot, *attachment, EntryKind::Mesh, clippingStarted, bounds);
								continue;
							}
						}
					}
				}
				if (clippingStarted) {
					Entry entry = {};
					entry.slot = &slot;
					entry.kind = EntryKind::ClipEndOnly;
					_entries.push_back(entry);
				}
			}
			return _hasGeometry;
		}

		void DrawListBuilder::computeVertices(const DrawInput &input, Slot &slot, Attachment &attachment, const Entry &entry, float *positions, int stride) {
			const bool isRegion = entry.kind == EntryKind::Region;
			if (!isRegion && VertexTransform::isUsedFor(static_cast<MeshAttachment &>(attachment))) _transform.compute(*input.skeleton, slot, static_cast<MeshAttachment &>(attachment), entry.vertexCount, positions, stride);
			else api::computeWorldVertices(slot, attachment, isRegion, static_cast<size_t>(entry.vertexCount) * 2, positions, stride);
		}

		void DrawListBuilder::addGeometry(const DrawInput &input, Slot &slot, Attachment &attachment, EntryKind kind, bool mayBeClipped, Bounds &bounds) {
			const bool isRegion = kind == EntryKind::Region;
			Entry entry = {};
			entry.slot = &slot;
			entry.kind = kind;
			entry.attachment = &attachment;
			if (!api::hasRegion(attachment)) {
				_slotWithoutRegion = &slot;
				if (mayBeClipped) {
					// The clipping area may still end with this slot.
					entry.kind = EntryKind::ClipEndOnly;
					_entries.push_back(entry);
				}
				return;
			}

			entry.vertexCount = isRegion ? 4 : static_cast<int>(static_cast<MeshAttachment &>(attachment).getWorldVerticesLength() / 2);
			if (_isBoundsOnly) {
				// Every slot is done after it was used, so all are written to the same place.
				ensureSize(_detachedPositions, static_cast<size_t>(entry.vertexCount) * 2);
				computeVertices(input, slot, attachment, entry, _detachedPositions.data(), 2);
				extendBounds(_detachedPositions.data(), entry.vertexCount, 2, bounds);
				return;
			}

			const PartColors colors = getPartColors(input, slot, attachment, isRegion);
			entry.transparent = colors.transparent;
			std::memcpy(entry.light, colors.light, sizeof(entry.light));
			std::memcpy(entry.dark, colors.dark, sizeof(entry.dark));

			entry.inPlace = !mayBeClipped && !entry.transparent;
			int stride;
			float *positions;
			if (entry.inPlace) {
				entry.firstPosition = _inPlaceVertexCount;
				stride = _writer.getStride();
				positions = _writer.reserveVertices(_inPlaceVertexCount + entry.vertexCount, _inPlaceVertexCount) + static_cast<size_t>(_inPlaceVertexCount) * stride;
				_inPlaceVertexCount += entry.vertexCount;
			} else {
				entry.firstPosition = _detachedCount;
				stride = 2;
				ensureSize(_detachedPositions, static_cast<size_t>(_detachedCount + entry.vertexCount) * stride);
				positions = _detachedPositions.data() + static_cast<size_t>(_detachedCount) * stride;
				_detachedCount += entry.vertexCount;
			}
			computeVertices(input, slot, attachment, entry, positions, stride);

			extendBounds(positions, entry.vertexCount, stride, bounds);
			if (_limits && !mayBeClipped) {
				if (!entry.transparent) _writer.addPart(getPartGeometry(slot.getData(), attachment, isRegion, entry.vertexCount), nullptr, entry.light, entry.dark, *_limits);
				return;
			}
			_entries.push_back(entry);
		}

		void DrawListBuilder::extendBounds(const float *positions, int vertexCount, int stride, Bounds &bounds) {
			if (vertexCount <= 0) return;
			// First in local variables: bounds and positions are both floats, and the compiler cannot know that they do not overlap. It would read and
			// write memory for every vertex.
			Bounds extended = bounds;
			if (!_hasGeometry) {
				extended.minX = extended.maxX = positions[0];
				extended.minY = extended.maxY = positions[1];
				_hasGeometry = true;
			}
			for (int i = 0; i < vertexCount; i++, positions += stride) {
				extended.minX = std::min(extended.minX, positions[0]);
				extended.minY = std::min(extended.minY, positions[1]);
				extended.maxX = std::max(extended.maxX, positions[0]);
				extended.maxY = std::max(extended.maxY, positions[1]);
			}
			bounds = extended;
		}

		DrawList DrawListBuilder::build(SkeletonClipping &clipper, const BatchLimits &limits) {
			for (const Entry &entry : _entries) {
				Slot &slot = *entry.slot;
				if (entry.kind == EntryKind::ClipStart) {
					clipper.clipStart(slot, static_cast<ClippingAttachment *>(entry.attachment));
					continue;
				}
				if (entry.kind == EntryKind::ClipEndOnly || entry.transparent) {
					clipper.clipEnd(slot);
					continue;
				}

				PartGeometry geometry = getPartGeometry(slot.getData(), *entry.attachment, entry.kind == EntryKind::Region, entry.vertexCount);
				// A slot of which nothing is left after clipping counts as well.
				_writer.setLastMaterial(geometry.texture, geometry.blendMode);
				const float *positions = nullptr;
				if (!entry.inPlace) {
					float *detached = _detachedPositions.data() + static_cast<size_t>(entry.firstPosition) * 2;
					positions = detached;
					if (clipper.isClipping()) {
						if (geometry.uvStride != 2) {
							// The clipper requires texture coordinates that are packed like the positions.
							ensureSize(_packedUVs, static_cast<size_t>(geometry.vertexCount) * 2);
							for (int i = 0; i < geometry.vertexCount; i++) std::memcpy(&_packedUVs[i * 2], geometry.uvs + static_cast<size_t>(i) * geometry.uvStride, 2 * sizeof(float));
							geometry.uvs = _packedUVs.data();
						}
						clipper.clipTriangles(detached, const_cast<unsigned short *>(geometry.triangles), geometry.indexCount, const_cast<float *>(geometry.uvs), 2);
						geometry.indexCount = static_cast<int>(clipper.getClippedTriangles().size());
						if (geometry.indexCount == 0) {
							clipper.clipEnd(slot);
							continue;
						}
						geometry.vertexCount = static_cast<int>(clipper.getClippedVertices().size() / 2);
						positions = clipper.getClippedVertices().buffer();
						geometry.uvs = clipper.getClippedUVs().buffer();
						geometry.uvStride = 2;
						geometry.triangles = clipper.getClippedTriangles().buffer();
					}
				}
				_writer.addPart(geometry, positions, entry.light, entry.dark, limits);
				clipper.clipEnd(slot);
			}
			clipper.clipEnd();
			return _writer.finish();
		}

		bool DrawListBuilder::getParts(std::vector<PosedPart> &parts) {
			parts.clear();
			for (const Entry &entry : _entries) {
				if (entry.kind == EntryKind::ClipStart) return false;
				PosedPart part;
				part.slot = entry.slot;
				part.attachment = entry.attachment;
				part.isRegion = entry.kind == EntryKind::Region;
				part.vertexCount = entry.vertexCount;
				part.stride = entry.inPlace ? _writer.getStride() : 2;
				part.positions = entry.inPlace ? _writer.reserveVertices(_inPlaceVertexCount, _inPlaceVertexCount) + static_cast<size_t>(entry.firstPosition) * part.stride
											   : _detachedPositions.data() + static_cast<size_t>(entry.firstPosition) * 2;
				parts.push_back(part);
			}
			return true;
		}
	}
}
