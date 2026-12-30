#include <spine/playback/CachedAnimation.h>

#include <spine/playback/DrawScheduler.h>
#include <spine/playback/FrameArena.h>

#include <algorithm>
#include <cstring>

namespace spine {
	namespace playback {

		namespace {
			// Shared by one and two colors, so the limit of two colors is used, which is smaller.
			const BatchLimits MERGE_LIMITS = {63999, 63999};

			float mix(float a, float b, float ratio) {
				return a + (b - a) * ratio;
			}
		}

		size_t CachedAnimation::getSize() const {
			size_t size = sizeof(*this) + frames.capacity() * sizeof(Frame) + partLists.capacity() * sizeof(PartList) + (positions.capacity() + colors.capacity()) * sizeof(uint16_t);
			for (const PartList &list : partLists)
				size += list.parts.capacity() * sizeof(Part) + list.uvs.capacity() * sizeof(float) + list.indices.capacity() * sizeof(unsigned short) + list.batches.capacity() * sizeof(DrawBatch);
			return size;
		}

		void CachedAnimation::PartList::merge() {
			uvs.clear();
			indices.clear();
			batches.clear();
			for (const Part &part : parts) {
				const PartGeometry geometry = getPartGeometry(*part.slot, *part.attachment, part.isRegion, part.vertexCount);
				if (batches.empty() || batches.back().texture != geometry.texture || batches.back().blendMode != geometry.blendMode ||
					batches.back().vertexCount + geometry.vertexCount > MERGE_LIMITS.maxVertices || batches.back().indexCount + geometry.indexCount > MERGE_LIMITS.maxIndices) {
					DrawBatch batch = {geometry.texture, geometry.blendMode, static_cast<int>(uvs.size() / 2), 0, static_cast<int>(indices.size()), 0};
					batches.push_back(batch);
				}
				DrawBatch &batch = batches.back();
				for (int i = 0; i < geometry.indexCount; i++) indices.push_back(static_cast<unsigned short>(batch.vertexCount + geometry.triangles[i]));
				for (int i = 0; i < geometry.vertexCount; i++) uvs.insert(uvs.end(), geometry.uvs + static_cast<size_t>(i) * geometry.uvStride, geometry.uvs + static_cast<size_t>(i) * geometry.uvStride + 2);
				batch.vertexCount += geometry.vertexCount;
				batch.indexCount += geometry.indexCount;
			}
			parts.shrink_to_fit();
			uvs.shrink_to_fit();
			indices.shrink_to_fit();
			batches.shrink_to_fit();
		}

		CachedAnimation::Moment CachedAnimation::locate(float time) const {
			const auto next = std::upper_bound(frames.begin(), frames.end(), time, [](float value, const Frame &frame) { return value < frame.time; });
			const size_t index = next == frames.begin() ? 0 : next - frames.begin() - 1;
			Moment moment;
			moment.a = moment.b = &frames[index];
			moment.ratio = 0;
			if (index + 1 < frames.size() && !moment.a->isHeld && frames[index + 1].partList == moment.a->partList && time > moment.a->time) {
				moment.b = &frames[index + 1];
				moment.ratio = (time - moment.a->time) / (moment.b->time - moment.a->time);
			}
			return moment;
		}

		Bounds CachedAnimation::Moment::getBounds() const {
			return {mix(a->bounds.minX, b->bounds.minX, ratio), mix(a->bounds.minY, b->bounds.minY, ratio), mix(a->bounds.maxX, b->bounds.maxX, ratio), mix(a->bounds.maxY, b->bounds.maxY, ratio)};
		}

		CachedAnimation::Moment::Scale CachedAnimation::Moment::getScale() const {
			const float UNIT = 1.f / 65535;
			const Bounds &from = a->bounds, &to = b->bounds;
			return {mix(from.minX, to.minX, ratio), mix(from.minY, to.minY, ratio), (from.maxX - from.minX) * UNIT * (1 - ratio), (from.maxY - from.minY) * UNIT * (1 - ratio), (to.maxX - to.minX) * UNIT * ratio, (to.maxY - to.minY) * UNIT * ratio};
		}

		void CachedAnimation::draw(float time, const DrawInput &input, bool boundsOnly, FrameArena &arena, DrawResult &result) const {
			const Moment moment = locate(time);
			const Frame &a = *moment.a, &b = *moment.b;
			const float ratio = moment.ratio;
			const PartList &list = partLists[a.partList];
			result.built = false;
			result.hasGeometry = !list.parts.empty();
			result.bounds = moment.getBounds();
			if (!result.hasGeometry || boundsOnly) return;

			const int stride = input.twoColorTint ? 7 : 6;
			result.list = DrawList();
			result.list.vertexStride = stride;
			result.list.vertices = static_cast<float *>(arena.allocate(static_cast<size_t>(list.vertexCount) * stride * sizeof(float)));
			result.list.indices = list.indices.data();
			result.list.batches = list.batches.data();
			result.list.batchCount = static_cast<int>(list.batches.size());
			result.list.lastTexture = list.batches.back().texture;
			result.list.lastBlendMode = list.batches.back().blendMode;
			result.built = true;

			const uint16_t *positionA = positions.data() + a.firstPosition, *positionB = positions.data() + b.firstPosition;
			const uint16_t *colorA = colors.data() + a.firstColor, *colorB = colors.data() + b.firstColor;
			// Every step of the color is the same as in the shader of InstancedBatch, only then are both the same once the fraction is cut off.
			const float COLOR_UNIT = getColorUnit(), BYTE = 1.f / 255;
			const float tint[] = {input.tint.r * COLOR_UNIT, input.tint.g * COLOR_UNIT, input.tint.b * COLOR_UNIT, input.tint.a * COLOR_UNIT};
			const Moment::Scale scale = moment.getScale();
			const float *uv = list.uvs.data();
			float *vertex = result.list.vertices;
			for (const Part &part : list.parts) {
				float color[4];
				for (int i = 0; i < 4; i++) color[i] = mix(colorA[i], colorB[i], ratio) * tint[i];
				// A completely transparent slot is in the same run as others and cannot be removed. If all colors are 0, no blend mode changes the
				// picture.
				if (color[3] <= 0) color[0] = color[1] = color[2] = 0;
				if (input.premultipliedAlpha)
					for (int i = 0; i < 3; i++) color[i] *= color[3] * BYTE;
				unsigned char light[4], dark[4] = {0, 0, 0, static_cast<unsigned char>(input.premultipliedAlpha ? 255 : 0)};
				for (int i = 0; i < 4; i++) light[i] = static_cast<unsigned char>(color[i]);
				if (part.hasDark)
					for (int i = 0; i < 3; i++) dark[i] = static_cast<unsigned char>(mix(colorA[4 + i], colorB[4 + i], ratio) * COLOR_UNIT);

				for (int i = 0; i < part.vertexCount; i++, vertex += stride, positionA += 2, positionB += 2, uv += 2) {
					vertex[0] = scale.baseX + positionA[0] * scale.scaleXA + positionB[0] * scale.scaleXB;
					vertex[1] = scale.baseY + positionA[1] * scale.scaleYA + positionB[1] * scale.scaleYB;
					vertex[2] = 0;
					std::memcpy(vertex + 3, light, sizeof(light));
					if (stride == 7) std::memcpy(vertex + 4, dark, sizeof(dark));
					vertex[stride - 2] = uv[0];
					vertex[stride - 1] = uv[1];
				}
				colorA += part.hasDark ? 8 : 4;
				colorB += part.hasDark ? 8 : 4;
			}
		}
	}
}
