#include <spine/SpotCheck.h>

#include <algorithm>
#include <cstring>

USING_NS_CC;

namespace spine {

	void SpotCheck::configure(int interval, const Report &report) {
		_interval = std::max(interval, 0);
		_remaining = _interval;
		_report = report;
	}

	bool SpotCheck::isDue() {
		if (_interval == 0 || --_remaining > 0) return false;
		// The interval varies randomly between 0.5 and 1.5 times. If it were fixed and a multiple of the number of skeletons, the same one would be
		// checked every time.
		_random = _random * 1664525u + 1013904223u;
		_remaining = std::max(1, _interval / 2 + static_cast<int>((_random >> 8) % static_cast<uint32_t>(_interval + 1)));
		return true;
	}

	void SpotCheck::begin(int vertexStride) {
		_stride = vertexStride;
		_runs.clear();
		_vertices.clear();
	}

	void SpotCheck::append(std::vector<Run> &runs, const Texture2D *texture, const BlendFunc &blend, int indexCount) {
		if (runs.empty() || runs.back().texture != texture || runs.back().blend != blend) runs.push_back({texture, blend, 0});
		runs.back().indexCount += indexCount;
	}

	void SpotCheck::add(const Texture2D *texture, const BlendFunc &blend, const void *vertices, const unsigned short *indices, int indexCount) {
		append(_runs, texture, blend, indexCount);
		const float *source = static_cast<const float *>(vertices);
		for (int i = 0; i < indexCount; i++) _vertices.insert(_vertices.end(), source + indices[i] * _stride, source + (indices[i] + 1) * _stride);
	}

	std::string SpotCheck::compare(const playback::DrawList &list, const std::function<BlendFunc(const playback::DrawBatch &)> &getBlend) const {
		std::vector<Run> runs;
		size_t position = 0;
		for (int b = 0; b < list.batchCount; b++) {
			const playback::DrawBatch &batch = list.batches[b];
			append(runs, static_cast<const Texture2D *>(batch.texture), getBlend(batch), batch.indexCount);
			for (int i = 0; i < batch.indexCount; i++, position += _stride) {
				const float *actual = list.vertices + static_cast<size_t>(batch.firstVertex + list.indices[batch.firstIndex + i]) * _stride;
				if (position + _stride > _vertices.size()) return StringUtils::format("triangle %d should not have been drawn", static_cast<int>(position / _stride / 3));
				const float *expected = &_vertices[position];
				if (!std::memcmp(expected, actual, _stride * sizeof(float))) continue;
				return StringUtils::format("a vertex of triangle %d should be (%.9g, %.9g) but is (%.9g, %.9g). If these are equal, the color or the texture coordinates differ", static_cast<int>(position / _stride / 3), expected[0], expected[1], actual[0], actual[1]);
			}
		}
		if (position != _vertices.size()) return StringUtils::format("%d triangles should have been drawn, but it was %d", static_cast<int>(_vertices.size() / _stride / 3), static_cast<int>(position / _stride / 3));
		for (size_t i = 0; i < std::min(runs.size(), _runs.size()); i++)
			if (runs[i].texture != _runs[i].texture || runs[i].blend != _runs[i].blend || runs[i].indexCount != _runs[i].indexCount) return StringUtils::format("the texture or the blend mode of batch %d differs", static_cast<int>(i));
		return std::string();
	}
}
