#ifndef SPINE_SPOTCHECK_H_
#define SPINE_SPOTCHECK_H_

#include "cocos2d.h"
#include <spine/playback/DrawList.h>

#include <functional>
#include <string>
#include <vector>

namespace spine {

	/// Checks results: once in a number of draws, a skeleton is drawn with the original code, and the bytes are compared with what would have been
	/// drawn.
	/// That does not affect the picture, because both should be the same. Only used on the main thread.
	class SpotCheck {
	public:
		typedef std::function<void(const std::string &)> Report;

		/// Checks one of interval draws on average, 0 means never.
		void configure(int interval, const Report &report);
		bool isEnabled() const { return _interval > 0; }
		/// Called for every draw of a skeleton, returns whether to check this one.
		bool isDue();

		/// Called for every slot that the original code submits.
		void begin(int vertexStride);
		void add(const cocos2d::Texture2D *texture, const cocos2d::BlendFunc &blend, const void *vertices, const unsigned short *indices, int indexCount);

		/// Compares it with the computed content and returns the first difference, or an empty string if there is none.
		std::string compare(const playback::DrawList &list, const std::function<cocos2d::BlendFunc(const playback::DrawBatch &)> &getBlend) const;
		void report(const std::string &text) const {
			// Calls a copy: the game may set or turn off the check in it, which would destroy the function while it runs.
			const Report report = _report;
			if (report) report(text);
		}

	private:
		/// Adjacent triangles with the same material
		struct Run {
			const cocos2d::Texture2D *texture;
			cocos2d::BlendFunc blend;
			int indexCount;
		};
		static void append(std::vector<Run> &runs, const cocos2d::Texture2D *texture, const cocos2d::BlendFunc &blend, int indexCount);

		int _interval = 0;
		int _remaining = 0;
		uint32_t _random = 1;
		Report _report;

		int _stride = 0;
		std::vector<Run> _runs;
		/// The vertices in the order of the indices, so it does not matter how many commands a batch consists of
		std::vector<float> _vertices;
	};
}

#endif
