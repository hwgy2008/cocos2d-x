#ifndef SPINE_DRAWSUPPORT_H_
#define SPINE_DRAWSUPPORT_H_

#include "cocos2d.h"
#include <spine/playback/DrawList.h>
#include <spine/playback/DrawListBuilder.h>
#include <spine/spine.h>

namespace spine {

	/// Conversions and checks that all methods share.

	cocos2d::BlendFunc makeBlendFunc(BlendMode blendMode, bool premultipliedAlpha);
	/// The texture of the slot decides about premultiplied alpha in the blend mode.
	cocos2d::BlendFunc makeBlendFunc(int blendMode, const cocos2d::Texture2D &texture);

	/// Whether bounds in the space of the skeleton are completely outside of the screen after transform. Always false if CC_USE_CULLING is off.
	bool isOffScreen(const cocos2d::Mat4 &transform, const playback::Bounds &bounds);
	bool cullRectangle(cocos2d::Renderer *renderer, const cocos2d::Mat4 &transform, const cocos2d::Rect &rect);

	/// How many pixels of the screen one unit of the skeleton covers at most after the transform of the node. The zoom of the camera is not
	/// considered.
	float getPixelsPerUnit(const cocos2d::Mat4 &transform);

	bool isSameInput(const playback::DrawInput &a, const playback::DrawInput &b);
	/// The limits of a single draw command
	playback::BatchLimits getBatchLimits(bool twoColorTint);
	/// Whether all textures of the atlas were loaded
	bool hasAllTextures(const playback::DrawList &list);
}

#endif
