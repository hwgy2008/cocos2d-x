#include <spine/DrawSupport.h>

#include <algorithm>
#include <cmath>

USING_NS_CC;

namespace spine {

	namespace {
		// The Renderer requires a triangles command to have less than VBO_SIZE vertices and INDEX_VBO_SIZE indices.
		const playback::BatchLimits SINGLE_TINT_LIMITS = {Renderer::VBO_SIZE - 1, Renderer::INDEX_VBO_SIZE - 1};
		// The two color batch uses the limit that spine-cocos2dx has for its buffers: 64000 vertices and 64000 indices.
		const playback::BatchLimits TWO_COLOR_LIMITS = {63999, 63999};
	}

	BlendFunc makeBlendFunc(BlendMode blendMode, bool premultipliedAlpha) {
		BlendFunc blendFunc;

		switch (blendMode) {
			case BlendMode_Additive:
				blendFunc.src = premultipliedAlpha ? backend::BlendFactor::ONE : backend::BlendFactor::SRC_ALPHA;
				blendFunc.dst = backend::BlendFactor::ONE;
				break;
			case BlendMode_Multiply:
				blendFunc.src = backend::BlendFactor::DST_COLOR;
				blendFunc.dst = backend::BlendFactor::ONE_MINUS_SRC_ALPHA;
				break;
			case BlendMode_Screen:
				blendFunc.src = backend::BlendFactor::ONE;
				blendFunc.dst = backend::BlendFactor::ONE_MINUS_SRC_COLOR;
				break;
			default:
				blendFunc.src = premultipliedAlpha ? backend::BlendFactor::ONE : backend::BlendFactor::SRC_ALPHA;
				blendFunc.dst = backend::BlendFactor::ONE_MINUS_SRC_ALPHA;
		}
		return blendFunc;
	}

	BlendFunc makeBlendFunc(int blendMode, const Texture2D &texture) {
		return makeBlendFunc(static_cast<BlendMode>(blendMode), texture.hasPremultipliedAlpha());
	}

	bool cullRectangle(Renderer *renderer, const Mat4 &transform, const cocos2d::Rect &rect) {
		if (Camera::getVisitingCamera() == nullptr)
			return false;

		auto director = Director::getInstance();
		auto scene = director->getRunningScene();

		if (!scene || (scene && Camera::getDefaultCamera() != Camera::getVisitingCamera()))
			return false;

		Rect visibleRect(director->getVisibleOrigin(), director->getVisibleSize());

		// transform center point to screen space
		float hSizeX = rect.size.width / 2;
		float hSizeY = rect.size.height / 2;
		Vec3 v3p(rect.origin.x + hSizeX, rect.origin.y + hSizeY, 0);
		transform.transformPoint(&v3p);
		Vec2 v2p = Camera::getVisitingCamera()->projectGL(v3p);

		// convert content size to world coordinates
		float wshw = std::max(fabsf(hSizeX * transform.m[0] + hSizeY * transform.m[4]), fabsf(hSizeX * transform.m[0] - hSizeY * transform.m[4]));
		float wshh = std::max(fabsf(hSizeX * transform.m[1] + hSizeY * transform.m[5]), fabsf(hSizeX * transform.m[1] - hSizeY * transform.m[5]));

		// enlarge visible rect half size in screen coord
		visibleRect.origin.x -= wshw;
		visibleRect.origin.y -= wshh;
		visibleRect.size.width += wshw * 2;
		visibleRect.size.height += wshh * 2;
		return !visibleRect.containsPoint(v2p);
	}

	bool isOffScreen(const Mat4 &transform, const playback::Bounds &bounds) {
#if CC_USE_CULLING
		return cullRectangle(nullptr, transform, cocos2d::Rect(bounds.minX, bounds.minY, bounds.maxX - bounds.minX, bounds.maxY - bounds.minY));
#else
		return false;
#endif
	}

	float getPixelsPerUnit(const Mat4 &transform) {
		const float *m = transform.m;
		const float scale = std::sqrt(std::max(m[0] * m[0] + m[1] * m[1], m[4] * m[4] + m[5] * m[5]));
		GLView *view = Director::getInstance()->getOpenGLView();
		return view ? scale * std::max(view->getScaleX(), view->getScaleY()) : scale;
	}

	bool isSameInput(const playback::DrawInput &a, const playback::DrawInput &b) {
		return a.skeleton == b.skeleton && a.startSlotIndex == b.startSlotIndex && a.endSlotIndex == b.endSlotIndex &&
			   a.tint.r == b.tint.r && a.tint.g == b.tint.g && a.tint.b == b.tint.b && a.tint.a == b.tint.a &&
			   a.premultipliedAlpha == b.premultipliedAlpha && a.twoColorTint == b.twoColorTint;
	}

	playback::BatchLimits getBatchLimits(bool twoColorTint) {
		return twoColorTint ? TWO_COLOR_LIMITS : SINGLE_TINT_LIMITS;
	}

	bool hasAllTextures(const playback::DrawList &list) {
		for (int i = 0; i < list.batchCount; i++)
			if (!list.batches[i].texture) return false;
		return true;
	}
}
