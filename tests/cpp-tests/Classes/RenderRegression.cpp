/****************************************************************************
 Copyright (c) 2018-2019 Xiamen Yaji Software Co., Ltd.

 http://www.cocos2d-x.org

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 ****************************************************************************/

#include "RenderRegression.h"
#include "GoldenRunner.h"
#include "ExecutorRules.h"
#include "SpineRegression.h"
#ifdef CC_USE_VULKAN
#include "../../backend-tests/VKChecker.h"
#endif
#include "2d/CCFontAtlasCache.h"
#include "3d/CCSprite3D.h"
#include "Particle3D/CCParticleSystem3D.h"
#include "Particle3D/PU/CCPUParticleSystem3D.h"
#include "Particle3D/PU/CCPURender.h"
#include "cocostudio/ActionTimeline/CCSkeletonNode.h"
#include "cocos2d.h"
#include "extensions/cocos-ext.h"
#include "math/MathUtil.h"
#include "renderer/backend/Buffer.h"
#include "renderer/backend/Device.h"
#if __has_include("renderer/backend/SurfaceHost.h")
#define HAS_RENDER_THREAD 1
#ifndef CC_USE_METAL
#include "platform/CCGL.h"
#endif
#if CC_ENABLE_CACHE_TEXTURE_DATA
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include "platform/android/CCWindowSurface-android.h"
#endif
#endif
#include "renderer/backend/thread/FrameScheduler.h" // needs C++20, see CMakeLists.txt
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include <android/api-level.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#endif
#endif
#include "ui/CocosGUI.h"
#include <spine/spine-cocos2dx.h>
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include "platform/desktop/CCGLViewImpl-desktop.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <set>
#include <thread>

USING_NS_CC;
using namespace cocos2d::ui;

namespace {

struct Picture
{
    std::vector<unsigned char> pixels;
    int width = 0;
    int height = 0;

    bool operator==(const Picture& other) const { return width == other.width && height == other.height && pixels == other.pixels; }
    bool isBlank() const
    {
        for (size_t i = 0; i + 3 < pixels.size(); i += 4)
            if (pixels[i] || pixels[i + 1] || pixels[i + 2])
                return false;
        return true;
    }
    /** The color at a position of the scene. */
    Color3B at(const Vec2& position) const
    {
        auto view = Director::getInstance()->getOpenGLView();
        const auto& area = view->getViewPortRect();
        return at(static_cast<int>(position.x * view->getScaleX() + area.origin.x), height - 1 - static_cast<int>(position.y * view->getScaleY() + area.origin.y));
    }
    Color3B at(int x, int y) const
    {
        const auto pixel = &pixels[(y * width + x) * 4];
        return Color3B(pixel[0], pixel[1], pixel[2]);
    }
};

Picture takePicture()
{
    Picture picture;
    if (!GoldenRunner::captureFrame(picture.pixels, picture.width, picture.height))
    {
        // Never compare two failed readbacks as equal or index an empty picture.
        // The runner records this case as failed and continues in a fresh process.
        std::fputs("Regression: the frame could not be read back\n", stderr);
        std::fflush(nullptr);
        std::_Exit(EXIT_FAILURE);
    }
    return picture;
}

void savePicture(const Picture& picture, const std::string& name)
{
    if (picture.pixels.empty())
        return;
    auto image = new Image();
    image->initWithRawData(picture.pixels.data(), picture.pixels.size(), picture.width, picture.height, 8);
    // Keep the alpha channel: a blend can change coverage without changing any RGB byte.
    image->saveToFile(GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/" + name + ".png", false);
    image->release();
}

/** A channel may differ by up to `tolerance`. */
std::string compare(const Picture& actual, const Picture& expected, const std::string& name, int tolerance = 0)
{
    if (actual == expected)
        return "";
    int different = 0, most = 0;
    if (actual.pixels.size() == expected.pixels.size())
        for (size_t i = 0; i < actual.pixels.size(); i += 4)
        {
            const auto difference = [&](int channel) { return std::abs(actual.pixels[i + channel] - expected.pixels[i + channel]); };
            const int largest = std::max({difference(0), difference(1), difference(2)});
            most = std::max(most, largest);
            different += largest > tolerance;
        }
    if (different == 0 && actual.pixels.size() == expected.pixels.size())
        return "";
    savePicture(actual, name + "_actual");
    savePicture(expected, name + "_expected");
    return std::to_string(different) + " pixels differ by up to " + std::to_string(most);
}

std::vector<unsigned char> bytesOf(Image* image)
{
    return image ? std::vector<unsigned char>(image->getData(), image->getData() + image->getDataLen()) : std::vector<unsigned char>();
}

/** A name for a file no other process uses, because several test programs can run at the same time. */
std::string ownFile(const std::string& name)
{
    static const auto start = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::to_string(start) + "_" + name;
}

Scene* show(Node* node)
{
    auto scene = Scene::create();
    if (node)
        scene->addChild(node);
    Director::getInstance()->replaceScene(scene);
    GoldenRunner::runFrames(1);
    return scene;
}

Vec2 center()
{
    auto director = Director::getInstance();
    return director->getVisibleOrigin() + Vec2(director->getVisibleSize()) / 2;
}

// ---- Property checks -------------------------------------------------------------------------------

struct Property
{
    const char* name;
    int values; ///< The setter accepts 0..values-1.
    std::function<void(Node*, int)> set;
};

struct Subject
{
    const char* name;
    std::function<Node*()> create;
    std::vector<Property> properties;
    int tolerance = 0; ///< By how much a color channel may differ.
    int settlingFrames = 0; ///< After so many without a change there must not be any difference.
};

// Written as numbers: the constants of Color3B may not be initialized yet when this array is.
const Color3B COLORS[] = {Color3B(255, 255, 255), Color3B(255, 0, 0), Color3B(40, 200, 90), Color3B(255, 128, 0)};
const uint8_t OPACITIES[] = {255, 128, 40};

template <typename T>
Property property(const char* name, int values, std::function<void(T*, int)> set)
{
    return {name, values, [set](Node* node, int value) { set(static_cast<T*>(node), value); }};
}

std::vector<Property> join(std::vector<Property> first, const std::vector<Property>& second)
{
    first.insert(first.end(), second.begin(), second.end());
    return first;
}

std::vector<Property> nodeProperties()
{
    return {
        {"color", 4, [](Node* node, int value) { node->setColor(COLORS[value]); }},
        {"opacity", 3, [](Node* node, int value) { node->setOpacity(OPACITIES[value]); }},
        {"scale", 3, [](Node* node, int value) { node->setScale(1.0f - value * 0.3f, 1.0f - value * 0.2f); }},
        {"rotation", 3, [](Node* node, int value) { node->setRotation(value * 33.0f); }},
        {"visible", 5, [](Node* node, int value) { node->setVisible(value != 4); }},
        {"position", 3, [](Node* node, int value) { node->setPosition(center() + Vec2(value * 17.5f, value * -9.0f)); }},
    };
}

const char* TEXTS[] = {"Hello cocos", "AVAVA fi 0123456789", "", "two\nlines of text", "The quick brown fox jumps over the lazy dog"};

std::vector<Property> labelProperties()
{
    return join(nodeProperties(), {
        property<Label>("string", 5, [](Label* label, int value) { label->setString(TEXTS[value]); }),
        property<Label>("shadow", 3, [](Label* label, int value) {
            label->disableEffect(LabelEffect::SHADOW);
            if (value)
                label->enableShadow(value == 1 ? Color4B::RED : Color4B(0, 255, 255, 120), Size(3.0f * value, -4));
        }),
        property<Label>("alignment", 3, [](Label* label, int value) { label->setHorizontalAlignment(static_cast<TextHAlignment>(value)); }),
        property<Label>("dimensions", 3, [](Label* label, int value) { label->setDimensions(value * 90.0f, value * 45.0f); }),
        property<Label>("spacing", 2, [](Label* label, int value) { label->setAdditionalKerning(value * 4.0f); }),
        property<Label>("blend", 2, [](Label* label, int value) { label->setBlendFunc(value ? BlendFunc::ADDITIVE : BlendFunc::ALPHA_NON_PREMULTIPLIED); }),
    });
}

Property labelFont()
{
    return property<Label>("font", 4, [](Label* label, int value) {
        auto config = label->getTTFConfig(); // keeps the size of the outline
        config.fontFilePath = value & 1 ? "fonts/Marker Felt.ttf" : "fonts/arial.ttf";
        config.fontSize = value & 2 ? 36.0f : 20.0f;
        label->setTTFConfig(config);
    });
}

Property labelEffect()
{
    return property<Label>("effect", 5, [](Label* label, int value) {
        label->disableEffect(LabelEffect::OUTLINE);
        label->disableEffect(LabelEffect::GLOW);
        label->disableEffect(LabelEffect::UNDERLINE);
        if (value == 1)
            label->enableOutline(Color4B::BLUE, 2);
        else if (value == 2)
            label->enableOutline(Color4B(255, 255, 0, 160), 3);
        else if (value == 3)
            label->enableUnderline();
        label->setTextColor(value == 4 ? Color4B::ORANGE : Color4B::WHITE);
    });
}

std::vector<Property> spriteProperties()
{
    return join(nodeProperties(), {
        property<Sprite>("image", 6, [](Sprite* sprite, int value) {
            const char* files[] = {"Images/grossini.png", "Images/blocks9.png", "Images/r1.png"};
            sprite->setCenterRectNormalized(Rect(0, 0, 1, 1));
            sprite->setTexture(files[value % 3]); // also chooses the blend function that fits the image
            if (value > 2)
                sprite->setBlendFunc(BlendFunc::ADDITIVE);
        }),
        property<Sprite>("flipX", 2, [](Sprite* sprite, int value) { sprite->setFlippedX(value != 0); }),
        property<Sprite>("flipY", 2, [](Sprite* sprite, int value) { sprite->setFlippedY(value != 0); }),
        property<Sprite>("skew", 2, [](Sprite* sprite, int value) { sprite->setSkewX(value * 20.0f); }),
    });
}

Property spriteShader()
{
    return property<Sprite>("shader", 2, [](Sprite* sprite, int value) {
        auto program = backend::Program::getBuiltinProgram(value ? backend::ProgramType::GRAY_SCALE : backend::ProgramType::POSITION_TEXTURE_COLOR);
        auto programState = new backend::ProgramState(program);
        sprite->setProgramState(programState);
        programState->release();
    });
}

Property spriteSlices()
{
    return property<Sprite>("slices", 3, [](Sprite* sprite, int value) {
        sprite->setTexture("Images/blocks9.png");
        sprite->setTextureRect(Rect(Vec2::ZERO, sprite->getTexture()->getContentSize()));
        sprite->setCenterRectNormalized(value == 1 ? Rect(1 / 3.f, 1 / 3.f, 1 / 3.f, 1 / 3.f) : Rect(0, 0, 1, 1));
        sprite->setContentSize(value ? Size(220, 130) : sprite->getTexture()->getContentSize());
    });
}

// The check changes a node inside a parent that matters for how it is drawn.
const int FIRST_CHILD = 77;

/** The child with the tag above. Without one the first child, which can be another one after sorting. */
Node* firstChild(Node* node)
{
    auto child = node->getChildByTag(FIRST_CHILD);
    return child ? child : node->getChildren().front();
}

Property onChild(const Property& property)
{
    return {property.name, property.values, [property](Node* node, int value) { property.set(firstChild(node), value); }};
}

std::vector<Property> onChild(std::vector<Property> properties)
{
    for (auto& item : properties)
        item = onChild(item);
    return properties;
}

Node* clippedContent()
{
    auto content = Sprite::create("Images/background3.png");
    content->setScale(0.8f);
    return content;
}

Layout* layout(Layout::ClippingType type)
{
    auto node = Layout::create();
    node->setContentSize(Size(200, 140));
    node->setAnchorPoint(Vec2::ANCHOR_MIDDLE);
    node->setClippingType(type);
    node->setClippingEnabled(true);
    auto content = clippedContent();
    content->setPosition(100, 70);
    node->addChild(content);
    return node;
}

std::vector<Property> layoutProperties()
{
    return join(nodeProperties(), {
        property<Layout>("clipping", 2, [](Layout* node, int value) { node->setClippingEnabled(value == 0); }),
        property<Layout>("clippingType", 2, [](Layout* node, int value) { node->setClippingType(value ? Layout::ClippingType::SCISSOR : Layout::ClippingType::STENCIL); }),
        property<Layout>("size", 3, [](Layout* node, int value) { node->setContentSize(Size(200 - value * 50, 140 + value * 20)); }),
        property<Layout>("background", 3, [](Layout* node, int value) {
            node->setBackGroundColorType(static_cast<Layout::BackGroundColorType>(value));
            node->setBackGroundColor(Color3B::BLUE);
            node->setBackGroundColor(Color3B::GREEN, Color3B::RED);
        }),
        property<Layout>("backgroundOpacity", 3, [](Layout* node, int value) { node->setBackGroundColorOpacity(OPACITIES[value]); }),
    });
}

std::vector<Subject> subjects()
{
    std::vector<Subject> list;
    list.push_back({"LabelTTF", [] { return Label::createWithTTF("text", "fonts/arial.ttf", 20); }, join(labelProperties(), {labelFont(), labelEffect()})});
    list.push_back({"LabelDistanceField", [] {
        TTFConfig config("fonts/arial.ttf", 28, GlyphCollection::DYNAMIC, nullptr, true);
        return Label::createWithTTF(config, "text");
    }, join(labelProperties(), {property<Label>("glow", 3, [](Label* label, int value) {
        label->disableEffect(LabelEffect::GLOW);
        if (value)
            label->enableGlow(value == 1 ? Color4B::YELLOW : Color4B::MAGENTA);
    })})});
    list.push_back({"LabelBMFont", [] { return Label::createWithBMFont("fonts/bitmapFontTest2.fnt", "text"); }, labelProperties()});
    list.push_back({"LabelSystemFont", [] { return Label::createWithSystemFont("text", "Arial", 24); }, join(nodeProperties(), {
        property<Label>("string", 5, [](Label* label, int value) { label->setString(TEXTS[value]); }),
        property<Label>("size", 2, [](Label* label, int value) { label->setSystemFontSize(24.0f + value * 12); }),
    })});
    list.push_back({"LabelCharMap", [] { return Label::createWithCharMap("fonts/tuffy_bold_italic-charmap.plist"); }, join(nodeProperties(), {
        property<Label>("string", 3, [](Label* label, int value) { label->setString(value == 0 ? "123 Test" : value == 1 ? "0987654321" : "x"); }),
    })});
    list.push_back({"LabelAtlas", [] { return LabelAtlas::create("123", "fonts/tuffy_bold_italic-charmap.plist"); }, join(nodeProperties(), {
        property<LabelAtlas>("string", 3, [](LabelAtlas* label, int value) { label->setString(value == 0 ? "123 Test" : value == 1 ? "0987654321" : "x"); }),
    })});
    list.push_back({"Sprite", [] { return Sprite::create("Images/grossini.png"); }, join(spriteProperties(), {spriteShader()})});
    list.push_back({"SpriteSlices", [] { return Sprite::create("Images/blocks9.png"); }, join(nodeProperties(), {
        spriteSlices(),
        property<Sprite>("flipX", 2, [](Sprite* sprite, int value) { sprite->setFlippedX(value != 0); }),
    })});
    list.push_back({"SpriteInBatchNode", [] {
        auto batch = SpriteBatchNode::create("Images/grossini_dance_atlas.png");
        batch->setContentSize(Size(center() * 2)); // so that the middle of the screen is the same for the sprite
        batch->setAnchorPoint(Vec2::ANCHOR_MIDDLE);
        batch->addChild(Sprite::createWithTexture(batch->getTexture(), Rect(0, 0, 85, 121)));
        return batch;
    }, onChild(join(nodeProperties(), {
        property<Sprite>("rect", 4, [](Sprite* sprite, int value) { sprite->setTextureRect(Rect(85 * value, 121 * (value & 1), 85, 121)); }),
        property<Sprite>("flipX", 2, [](Sprite* sprite, int value) { sprite->setFlippedX(value != 0); }),
    }))});
    // So many quads that they stay in a buffer of their own while they do not change.
    list.push_back({"SpriteInBigBatchNode", [] {
        auto batch = SpriteBatchNode::create("Images/grossini_dance_atlas.png");
        batch->addChild(Sprite::createWithTexture(batch->getTexture(), Rect(0, 0, 85, 121)), 0, FIRST_CHILD);
        for (int i = 0; i < 320; ++i)
        {
            auto sprite = Sprite::createWithTexture(batch->getTexture(), Rect(85 * (i % 5), 121 * (i % 3), 85, 121));
            sprite->setScale(0.2f);
            sprite->setPosition(i % 32 * 14.0f - 200.0f, i / 32 * 26.0f - 120.0f);
            batch->addChild(sprite, i % 7 ? 1 : -1);
        }
        return batch;
    }, join(onChild(join(nodeProperties(), {
        property<Sprite>("rect", 4, [](Sprite* sprite, int value) { sprite->setTextureRect(Rect(85 * value, 121 * (value & 1), 85, 121)); }),
        property<Sprite>("flipX", 2, [](Sprite* sprite, int value) { sprite->setFlippedX(value != 0); }),
        {"order", 3, [](Node* node, int value) { node->getParent()->reorderChild(node, value * 2 - 2); }},
    })), {
        {"moved", 3, [](Node* node, int value) { node->setPosition(center() + Vec2(value * 31.3f, value * 17.7f)); }},
        {"turned", 3, [](Node* node, int value) { node->setRotation(value * 21.0f); }},
        {"more", 3, [](Node* node, int value) {
            auto batch = static_cast<SpriteBatchNode*>(node);
            for (auto child : std::vector<Node*>(batch->getChildren().begin(), batch->getChildren().end()))
                if (child->getTag() == 99)
                    batch->removeChild(child, true);
            for (int i = 0; i < value * 60; ++i)
            {
                auto sprite = Sprite::createWithTexture(batch->getTexture(), Rect(170, 121, 85, 121));
                sprite->setScale(0.15f);
                sprite->setPosition(i % 20 * 20.0f - 190.0f, i / 20 * 20.0f + 130.0f);
                batch->addChild(sprite, 3, 99);
            }
        }},
    }), 4, 10}); // The GPU transforms what does not change and the CPU the rest, which rounds differently.
    list.push_back({"SpriteWithChildren", [] {
        auto sprite = Sprite::create("Images/grossini.png");
        sprite->setCascadeColorEnabled(true);
        sprite->setCascadeOpacityEnabled(true);
        for (int i = 0; i < 6; ++i)
        {
            auto child = Sprite::create(i & 1 ? "Images/r1.png" : "Images/b1.png");
            child->setPosition(i * 22.0f, 40.0f);
            sprite->addChild(child, i % 3 - 1);
        }
        return sprite;
    }, join(nodeProperties(), {
        {"order", 3, [](Node* node, int value) { node->getChildren().front()->setGlobalZOrder(value - 1.0f); }},
    })});
    list.push_back({"DrawNode", [] { return DrawNode::create(); }, {
        property<DrawNode>("shapes", 6, [](DrawNode* node, int value) {
            node->clear();
            node->setLineWidth(1.0f);
            const auto at = center();
            if (value == 0)
                node->drawDot(at, 30, Color4F::RED);
            if (value == 1 || value == 5)
                node->drawSolidRect(at, at + Vec2(80, 50), Color4F(0, 1, 0, 0.5f));
            if (value == 2 || value == 5)
                node->drawLine(at, at + Vec2(-90, 70), Color4F::YELLOW);
            if (value == 3 || value == 5)
                node->drawPoint(at + Vec2(-20, -20), 12, Color4F::MAGENTA);
            if (value == 4 || value == 5)
                node->drawCircle(at, 60, 0, 24, true, Color4F::WHITE);
        }),
        {"position", 3, [](Node* node, int value) { node->setPosition(value * 21.0f, value * 13.0f); }},
    }});
    list.push_back({"ProgressTimer", [] { return ProgressTimer::create(Sprite::create("Images/blocks9.png")); }, join(nodeProperties(), {
        property<ProgressTimer>("percentage", 6, [](ProgressTimer* timer, int value) { timer->setPercentage(value * 20.0f + 7); }),
        property<ProgressTimer>("type", 2, [](ProgressTimer* timer, int value) { timer->setType(value ? ProgressTimer::Type::BAR : ProgressTimer::Type::RADIAL); }),
        property<ProgressTimer>("reverse", 2, [](ProgressTimer* timer, int value) { timer->setReverseDirection(value != 0); }),
        property<ProgressTimer>("midpoint", 3, [](ProgressTimer* timer, int value) { timer->setMidpoint(Vec2(value * 0.5f, 0.5f)); }),
        property<ProgressTimer>("change", 2, [](ProgressTimer* timer, int value) { timer->setBarChangeRate(value ? Vec2(1, 0) : Vec2(0, 1)); }),
    })});
    list.push_back({"ClippingNode", [] {
        auto node = ClippingNode::create(Sprite::create("Images/grossini.png"));
        node->addChild(clippedContent());
        return node;
    }, join(nodeProperties(), {
        property<ClippingNode>("inverted", 2, [](ClippingNode* node, int value) { node->setInverted(value != 0); }),
        property<ClippingNode>("alphaThreshold", 3, [](ClippingNode* node, int value) { node->setAlphaThreshold(value == 0 ? 1.0f : value == 1 ? 0.05f : 0.6f); }),
        property<ClippingNode>("stencil", 3, [](ClippingNode* node, int value) {
            node->setStencil(value == 0 ? Sprite::create("Images/grossini.png") : value == 1 ? Sprite::create("Images/r1.png") : Sprite::create("Images/ball.png"));
            node->getStencil()->setScale(2.0f);
        }),
    })});
    list.push_back({"Layout", [] { return layout(Layout::ClippingType::STENCIL); }, layoutProperties()});
    list.push_back({"NestedClipping", [] {
        auto outer = layout(Layout::ClippingType::SCISSOR);
        auto inner = layout(Layout::ClippingType::STENCIL);
        inner->setPosition(Vec2(150, 90));
        outer->removeAllChildren();
        outer->addChild(inner);
        return outer;
    }, join(layoutProperties(), {
        {"innerType", 2, [](Node* node, int value) {
            static_cast<Layout*>(node->getChildren().front())->setClippingType(value ? Layout::ClippingType::SCISSOR : Layout::ClippingType::STENCIL);
        }},
        {"innerClipping", 2, [](Node* node, int value) { static_cast<Layout*>(node->getChildren().front())->setClippingEnabled(value == 0); }},
    })});
    list.push_back({"LayerGradient", [] { return LayerGradient::create(Color4B::RED, Color4B::BLUE); }, {
        {"size", 3, [](Node* node, int value) { node->setContentSize(Size(300 - value * 60, 100 + value * 60)); }},
        {"opacity", 3, [](Node* node, int value) { node->setOpacity(OPACITIES[value]); }},
        property<LayerGradient>("start", 4, [](LayerGradient* layer, int value) { layer->setStartColor(COLORS[value]); }),
        property<LayerGradient>("vector", 3, [](LayerGradient* layer, int value) { layer->setVector(Vec2(value - 1.0f, 1.0f)); }),
    }});
    list.push_back({"LayerRadialGradient", [] { return LayerRadialGradient::create(Color4B::RED, Color4B::BLUE, 120, center(), 0.2f); }, {
        property<LayerRadialGradient>("radius", 3, [](LayerRadialGradient* layer, int value) { layer->setRadius(60.0f + value * 50); }),
        property<LayerRadialGradient>("start", 4, [](LayerRadialGradient* layer, int value) { layer->setStartColor(COLORS[value]); }),
        property<LayerRadialGradient>("expand", 3, [](LayerRadialGradient* layer, int value) { layer->setExpand(value * 0.3f); }),
    }});
    list.push_back({"TMXTiledMap", [] { return TMXTiledMap::create("TileMaps/orthogonal-test2.tmx"); }, {
        {"position", 4, [](Node* node, int value) { node->setPosition(value * -37.0f, value * -21.0f); }},
        {"scale", 3, [](Node* node, int value) { node->setScale(1.0f - value * 0.25f); }},
        {"tile", 4, [](Node* node, int value) {
            auto layer = static_cast<TMXTiledMap*>(node)->getLayer("Layer 0");
            layer->setTileGID(1 + value * 3, Vec2(3, layer->getLayerSize().height - 4));
        }},
    }});
    list.push_back({"FastTMXTiledMap", [] { return FastTMXTiledMap::create("TileMaps/orthogonal-test2.tmx"); }, {
        {"position", 4, [](Node* node, int value) { node->setPosition(value * -37.0f, value * -21.0f); }},
        {"scale", 3, [](Node* node, int value) { node->setScale(1.0f - value * 0.25f); }},
        {"tile", 4, [](Node* node, int value) {
            auto layer = static_cast<FastTMXTiledMap*>(node)->getLayer("Layer 0");
            layer->setTileGID(1 + value * 3, Vec2(3, layer->getLayerSize().height - 4));
        }},
    }});
    list.push_back({"Sprite3D", [] {
        auto sprite = Sprite3D::create("Sprite3DTest/boss1.obj");
        sprite->setTexture("Sprite3DTest/boss.png");
        return sprite;
    }, {
        {"color", 4, [](Node* node, int value) { node->setColor(COLORS[value]); }},
        {"opacity", 3, [](Node* node, int value) { node->setOpacity(OPACITIES[value]); }},
        {"position", 3, [](Node* node, int value) { node->setPosition(center() + Vec2(value * 17.5f, value * -9.0f)); }},
        {"scale", 3, [](Node* node, int value) { node->setScale(3.0f + value * 2); }},
        {"rotation", 4, [](Node* node, int value) { node->setRotation3D(Vec3(value * 20.0f, value * 45.0f, 0)); }},
        property<Sprite3D>("cull", 2, [](Sprite3D* sprite, int value) { sprite->setCullFaceEnabled(value == 0); }),
    }});

    const auto widget = nodeProperties();
    list.push_back({"UIButton", [] {
        auto button = Button::create("cocosui/animationbuttonnormal.png", "cocosui/animationbuttonpressed.png", "cocosui/buttonHighlighted.png");
        button->setTitleText("Title");
        return button;
    }, join(widget, {
        property<Button>("title", 3, [](Button* button, int value) { button->setTitleText(TEXTS[value]); }),
        property<Button>("titleColor", 4, [](Button* button, int value) { button->setTitleColor(COLORS[value]); }),
        property<Button>("titleSize", 2, [](Button* button, int value) { button->setTitleFontSize(14.0f + value * 10); }),
        // The last call decides, so these are one property.
        property<Button>("state", 3, [](Button* button, int value) {
            button->setHighlighted(value == 1);
            button->setBright(value != 2);
        }),
        property<Button>("size", 3, [](Button* button, int value) {
            button->setScale9Enabled(value != 0);
            button->ignoreContentAdaptWithSize(value == 0);
            if (value)
                button->setContentSize(Size(120 + value * 40, 50 + value * 10));
        }),
    })});
    list.push_back({"UICheckBox", [] {
        return CheckBox::create("cocosui/check_box_normal.png", "cocosui/check_box_normal_press.png", "cocosui/check_box_active.png", "cocosui/check_box_normal_disable.png", "cocosui/check_box_active_disable.png");
    }, join(widget, {
        property<CheckBox>("selected", 2, [](CheckBox* box, int value) { box->setSelected(value != 0); }),
        property<CheckBox>("bright", 2, [](CheckBox* box, int value) { box->setBright(value == 0); }),
    })});
    list.push_back({"UISlider", [] {
        auto slider = Slider::create();
        slider->loadBarTexture("cocosui/sliderTrack.png");
        slider->loadSlidBallTextures("cocosui/sliderThumb.png", "cocosui/sliderThumb.png", "");
        slider->loadProgressBarTexture("cocosui/sliderProgress.png");
        return slider;
    }, join(widget, {
        property<Slider>("percent", 6, [](Slider* slider, int value) { slider->setPercent(value * 20); }),
        property<Slider>("size", 2, [](Slider* slider, int value) {
            slider->setScale9Enabled(true);
            slider->setContentSize(Size(200 + value * 60, 19));
        }),
    })});
    list.push_back({"UILoadingBar", [] { return LoadingBar::create("cocosui/sliderProgress.png"); }, join(widget, {
        property<LoadingBar>("percent", 6, [](LoadingBar* bar, int value) { bar->setPercent(value * 20.0f); }),
        property<LoadingBar>("direction", 2, [](LoadingBar* bar, int value) { bar->setDirection(value ? LoadingBar::Direction::RIGHT : LoadingBar::Direction::LEFT); }),
    })});
    list.push_back({"UIImageView", [] { return ImageView::create("cocosui/ccicon.png"); }, join(widget, {
        property<ImageView>("image", 2, [](ImageView* image, int value) { image->loadTexture(value ? "cocosui/buttonHighlighted.png" : "cocosui/ccicon.png"); }),
        property<ImageView>("size", 3, [](ImageView* image, int value) {
            image->setScale9Enabled(value == 1);
            image->ignoreContentAdaptWithSize(value == 0);
            if (value)
                image->setContentSize(Size(140, 90));
        }),
    })});
    list.push_back({"UIText", [] { return Text::create("text", "fonts/arial.ttf", 24); }, join(widget, {
        property<Text>("string", 5, [](Text* text, int value) { text->setString(TEXTS[value]); }),
        property<Text>("size", 2, [](Text* text, int value) { text->setFontSize(20.0f + value * 14); }),
        property<Text>("textColor", 3, [](Text* text, int value) { text->setTextColor(value == 0 ? Color4B::WHITE : value == 1 ? Color4B::GREEN : Color4B(255, 0, 0, 90)); }),
        property<Text>("shadow", 2, [](Text* text, int value) { value ? text->enableShadow(Color4B::BLUE, Size(4, -4)) : text->disableEffect(LabelEffect::SHADOW); }),
        property<Text>("outline", 2, [](Text* text, int value) { value ? text->enableOutline(Color4B::RED, 2) : text->disableEffect(LabelEffect::OUTLINE); }),
    })});
    list.push_back({"UITextField", [] { return TextField::create("placeholder", "fonts/arial.ttf", 24); }, join(widget, {
        property<TextField>("string", 3, [](TextField* field, int value) { field->setString(value == 0 ? "" : value == 1 ? "typed text" : "secret"); }),
        property<TextField>("password", 2, [](TextField* field, int value) { field->setPasswordEnabled(value != 0); }),
        property<TextField>("placeHolderColor", 4, [](TextField* field, int value) { field->setPlaceHolderColor(COLORS[value]); }),
    })});
    list.push_back({"UITextAtlas", [] { return TextAtlas::create("1234", "cocosui/labelatlas.png", 17, 22, "0"); }, join(widget, {
        property<TextAtlas>("string", 3, [](TextAtlas* text, int value) { text->setString(value == 0 ? "1234" : value == 1 ? "0987654321" : "5"); }),
    })});
    list.push_back({"UITextBMFont", [] { return TextBMFont::create("BMFont", "fonts/bitmapFontTest2.fnt"); }, join(widget, {
        property<TextBMFont>("string", 5, [](TextBMFont* text, int value) { text->setString(TEXTS[value]); }),
    })});
    list.push_back({"UIRichText", [] {
        auto text = RichText::create();
        text->ignoreContentAdaptWithSize(false);
        text->setContentSize(Size(200, 120));
        return text;
    }, {
        {"position", 3, [](Node* node, int value) { node->setPosition(center() + Vec2(value * 17.5f, value * -9.0f)); }},
        {"opacity", 3, [](Node* node, int value) { node->setOpacity(OPACITIES[value]); }},
        property<RichText>("content", 3, [](RichText* text, int value) {
            // The tag counts the elements, which RichText does not tell.
            for (int i = text->getTag(); i > 0; --i)
                text->removeElement(0);
            Vector<RichElement*> elements;
            if (value == 0)
                elements.pushBack(RichElementText::create(1, Color3B::RED, 255, "red text that needs more than one line", "fonts/arial.ttf", 18));
            if (value == 1)
                elements.pushBack(RichElementImage::create(2, Color3B::WHITE, 255, "cocosui/ccicon.png"));
            if (value == 1)
                elements.pushBack(RichElementNewLine::create(3, Color3B::WHITE, 255));
            elements.pushBack(RichElementText::create(4, Color3B::GREEN, 180, "tail", "fonts/Marker Felt.ttf", 24));
            for (auto element : elements)
                text->pushBackElement(element);
            text->setTag(static_cast<int>(elements.size()));
            text->formatText();
        }),
    }});
    list.push_back({"UIScrollView", [] {
        auto view = ScrollView::create();
        view->setAnchorPoint(Vec2::ANCHOR_MIDDLE);
        view->setContentSize(Size(200, 140));
        view->setInnerContainerSize(Size(480, 320));
        view->setDirection(ScrollView::Direction::BOTH);
        view->setScrollBarEnabled(false);
        auto content = Sprite::create("Images/background3.png");
        content->setAnchorPoint(Vec2::ZERO);
        view->addChild(content);
        return view;
    }, join(widget, {
        // A new size scrolls back to the start, so these are one property.
        property<ScrollView>("offset", 8, [](ScrollView* view, int value) {
            view->setContentSize(Size(200 + value % 2 * 40, 140));
            view->setInnerContainerPosition(Vec2(-30.0f * value, -20.0f * value));
        }),
        property<ScrollView>("clippingType", 2, [](ScrollView* view, int value) { view->setClippingType(value ? Layout::ClippingType::SCISSOR : Layout::ClippingType::STENCIL); }),
    })});
    return list;
}

std::string checkSubject(const Subject& subject)
{
    std::mt19937 random(1);
    std::set<size_t> pictures;
    const int rounds = 12, changes = 6;
    const bool losesContext = GoldenRunner::option("CC_GOLDEN_LOSE_CONTEXT", "0") == "1";
    for (int round = 0; round < rounds; ++round)
    {
        std::vector<int> values;
        for (const auto& item : subject.properties)
            values.push_back(random() % item.values);
        auto build = [&] {
            auto node = subject.create();
            node->setPosition(center());
            for (size_t i = 0; i < values.size(); ++i)
                subject.properties[i].set(node, values[i]);
            return node;
        };
        auto node = build();
        show(node);
        std::string history;
        for (int i = 0; i < changes; ++i)
        {
            const auto index = random() % values.size();
            values[index] = random() % subject.properties[index].values;
            subject.properties[index].set(node, values[index]);
            history += std::string(" ") + subject.properties[index].name + "=" + std::to_string(values[index]);
            if (random() % 3)
                GoldenRunner::runFrames(1);
        }
        const auto changed = takePicture();
        GoldenRunner::runFrames(subject.settlingFrames);
        const auto settled = takePicture();
        if (losesContext)
        {
            RenderRegression::loseContext();
            GoldenRunner::runFrames(3);
            // The glyphs get new places in their texture, which can round differently.
            const auto difference = compare(takePicture(), changed, std::string(subject.name) + "_context" + std::to_string(round), std::max(2, subject.tolerance));
            if (!difference.empty())
                return "round " + std::to_string(round) + ": " + difference + " after the context was lost";
        }
        show(build());
        const auto fresh = takePicture();
        auto difference = compare(changed, fresh, std::string(subject.name) + "_" + std::to_string(round), losesContext ? std::max(2, subject.tolerance) : subject.tolerance);
        GoldenRunner::runFrames(subject.settlingFrames);
        if (difference.empty() && !losesContext)
            difference = compare(settled, takePicture(), std::string(subject.name) + "_settled" + std::to_string(round));
        if (!difference.empty())
        {
            std::string state;
            for (size_t i = 0; i < values.size(); ++i)
                state += std::string(" ") + subject.properties[i].name + "=" + std::to_string(values[i]);
            return "round " + std::to_string(round) + ": " + difference + " after" + history + "; final" + state;
        }
        pictures.insert(std::hash<std::string>()(std::string(fresh.pixels.begin(), fresh.pixels.end())));
    }
    // A subject that never draws, or always the same, would pass without checking anything.
    return pictures.size() < 4 ? "only " + std::to_string(pictures.size()) + " different pictures" : "";
}

// ---- Single defects --------------------------------------------------------------------------------

const char* PAGE_FILLER = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

Label* bigLabel(const std::string& text)
{
    auto label = Label::createWithTTF(text, "fonts/arial.ttf", 110);
    label->setPosition(center());
    return label;
}

std::string labelUsesOnlyALaterPage()
{
    show(bigLabel("258"));
    const auto expected = takePicture();
    show(nullptr);
    FontAtlasCache::purgeCachedData();
    auto filler = bigLabel(PAGE_FILLER);
    filler->retain();
    filler->getContentSize(); // lays out the text, which puts its letters into the atlas
    auto label = bigLabel("258");
    show(label);
    const auto actual = takePicture();
    const auto pages = FontAtlasCache::getFontAtlasTTF(&label->getTTFConfig())->getTextures().size();
    filler->release();
    if (expected.isBlank())
        return "the reference is blank";
    // The letters are elsewhere in the texture now, so a GPU may round what lies between two texels the other way.
    return pages < 2 ? "the text did not reach a second page" : compare(actual, expected, "labelUsesOnlyALaterPage", 1);
}

std::string labelGrowsToMorePages()
{
    FontAtlasCache::purgeCachedData();
    auto label = bigLabel("AB");
    show(label);
    label->setString(PAGE_FILLER);
    GoldenRunner::runFrames(2);
    label->setString("AB258");
    GoldenRunner::runFrames(1);
    const auto actual = takePicture();
    show(bigLabel("AB258"));
    return compare(actual, takePicture(), "labelGrowsToMorePages");
}

std::string clearIgnoresLeftoverScissor()
{
    auto white = LayerColor::create(Color4B::WHITE);
    show(white);
    auto clipped = layout(Layout::ClippingType::SCISSOR);
    clipped->setPosition(center());
    show(clipped);
    GoldenRunner::runFrames(1);
    const auto picture = takePicture();
    if (picture.at(2, 2) != Color3B::BLACK || picture.at(picture.width - 3, picture.height - 3) != Color3B::BLACK)
        return "the area outside the clipped node kept the previous frame";
    return picture.isBlank() ? "the clipped node is missing" : "";
}

std::string bonesAreDrawnWhereTheyAre()
{
    using namespace cocostudio::timeline;
    const auto origin = center();
    auto single = BoneNode::create(80);
    single->setDebugDrawEnabled(true);
    single->setDebugDrawColor(Color4F::GREEN);
    single->setPosition(origin - Vec2(150, 0));
    auto skeleton = SkeletonNode::create();
    skeleton->setPosition(origin);
    for (int i = 0; i < 5; ++i)
    {
        auto bone = BoneNode::create(80);
        bone->setDebugDrawColor(Color4F::RED);
        bone->setPosition(0, i * 24.0f);
        skeleton->addChild(bone);
    }
    skeleton->setDebugDrawEnabled(true);
    for (auto bone : skeleton->getAllSubBones())
        bone->setDebugDrawEnabled(true);
    auto root = Node::create();
    root->addChild(single);
    root->addChild(skeleton);
    show(root);
    const auto picture = takePicture();
    if (picture.at(origin + Vec2(-120, 0)) != Color3B::GREEN || picture.at(origin + Vec2(-120, 14)) != Color3B::BLACK)
    {
        savePicture(picture, "bonesAreDrawnWhereTheyAre");
        return "the bone is not where its node is";
    }
    for (int i = 0; i < 5; ++i)
        if (picture.at(origin + Vec2(30, i * 24.0f)) != Color3B::RED)
            return "bone " + std::to_string(i) + " of the skeleton is missing";
    return "";
}

/** Creates spine nodes that use the images of spineboy. It has to outlive the nodes. */
class SpineFactory
{
public:
    spine::SkeletonAnimation* create(const std::string& json)
    {
        spine::SkeletonJson reader(&_attachments);
        return create(reader.readSkeletonData(json.c_str()), reader.getError());
    }

    spine::SkeletonAnimation* create(const std::vector<unsigned char>& binary)
    {
        spine::SkeletonBinary reader(&_attachments);
        return create(reader.readSkeletonData(binary.data(), static_cast<int>(binary.size())), reader.getError());
    }

private:
    static spine::SkeletonAnimation* create(spine::SkeletonData* data, const spine::String& error)
    {
        CCASSERT(data, error.buffer());
        auto node = spine::SkeletonAnimation::createWithData(data, true);
        node->setPosition(center());
        return node;
    }

    spine::Cocos2dTextureLoader _textures;
    spine::Atlas _atlas{"spine/spineboy.atlas", &_textures};
    spine::Cocos2dAtlasAttachmentLoader _attachments{&_atlas};
};

const float UPPER_ARM = 100;
const float LOWER_ARM = 80;

/** An upper and a lower arm that reach for a target by inverse kinematics. */
const char* const SPINE_ARM = R"({
"skeleton": { "spine": "3.8.55" },
"bones": [
    { "name": "root" },
    { "name": "upper", "parent": "root", "length": 100 },
    { "name": "lower", "parent": "upper", "length": 80, "x": 100 },
    { "name": "target", "parent": "root" }
],
"slots": [
    { "name": "upper", "bone": "upper", "attachment": "front-thigh" },
    { "name": "lower", "bone": "lower", "attachment": "front-upper-arm" }
],
"ik": [{ "name": "reach", "bones": ["upper", "lower"], "target": "target" }],
"skins": [{ "name": "default", "attachments": {
    "upper": { "front-thigh": { "x": 50, "rotation": 90, "width": 46, "height": 100 } },
    "lower": { "front-upper-arm": { "x": 40, "rotation": 90, "width": 40, "height": 80 } }
} }],
"animations": {}
})";

/**
 * The hand has to be at every target the arm can reach. If the arm is straight or folded for that, the solution is at the edge of what
 * exists: whether the processor rounds a product before it subtracts it must not decide about it. An arm without a solution disappears.
 */
std::string spineArmsReachTheirTargets()
{
    SpineFactory factory;
    auto arm = factory.create(SPINE_ARM);
    show(arm);
    auto upper = arm->findBone("upper");
    auto lower = arm->findBone("lower");
    auto target = arm->findBone("target");
    auto reach = arm->getSkeleton()->findIkConstraint("reach");

    struct Pose
    {
        float scaleX;
        float scaleY;
        float angle;
        Vec2 target;
    };
    const auto scale = [&](const Pose& pose) {
        arm->setToSetupPose();
        upper->setScaleX(pose.scaleX);
        upper->setScaleY(pose.scaleY);
    };
    int missed = 0;
    Pose shown{1.5f, 1, 30, Vec2()}; // the first pose that is wrong, otherwise a straight arm
    shown.target = Vec2::forAngle(CC_DEGREES_TO_RADIANS(shown.angle)) * (UPPER_ARM + LOWER_ARM) * shown.scaleX;
    for (const auto& size : {Vec2(1, 1), Vec2(1, 0.7f), Vec2(1, 1.3f), Vec2(1.5f, 1)})
        for (const float distance : {UPPER_ARM + LOWER_ARM, UPPER_ARM, UPPER_ARM - LOWER_ARM})
            for (int step = 0; step < 360 * 7; ++step)
            {
                float length = distance * size.x;
                for (int i = 0; i < std::abs(step % 7 - 3); ++i)
                    length = std::nextafter(length, step % 7 < 3 ? 0.0f : FLT_MAX);
                const float angle = step / 7 + 0.5f;
                const Pose pose{size.x, size.y, angle, Vec2::forAngle(CC_DEGREES_TO_RADIANS(angle)) * length};
                scale(pose);
                reach->setBendDirection(step % 2 ? 1 : -1);
                target->setX(pose.target.x);
                target->setY(pose.target.y);
                arm->updateWorldTransform();
                Vec2 hand;
                lower->localToWorld(LOWER_ARM, 0, hand.x, hand.y);
                if (hand.distance(pose.target) <= 0.01f) // false if it is not a number
                    continue;
                if (distance > UPPER_ARM && missed == 0)
                    shown = pose;
                ++missed;
            }

    // A straight arm looks like one that is turned by hand.
    scale(shown);
    target->setX(shown.target.x);
    target->setY(shown.target.y);
    arm->updateWorldTransform();
    const auto actual = takePicture();
    scale(shown);
    reach->setMix(0);
    upper->setRotation(shown.angle);
    arm->updateWorldTransform();
    const auto expected = takePicture();
    show(nullptr);
    if (expected.isBlank())
        return "the reference is blank";
    const auto difference = compare(actual, expected, "spineArmsReachTheirTargets", 1);
    if (missed == 0)
        return difference;
    return StringUtils::format("the hand misses %d targets, for example (%a, %a) with the scale %g, %g; %s", missed, shown.target.x, shown.target.y, shown.scaleX, shown.scaleY,
        difference.empty() ? "the picture is right" : difference.c_str());
}

/** A row of three images. `slots` and `attachments` are drawn before them. */
std::string spineRow(const std::string& slots = "", const std::string& attachments = "")
{
    return R"({
"skeleton": { "spine": "3.8.55" },
"bones": [
    { "name": "root" },
    { "name": "left", "parent": "root", "x": -130 },
    { "name": "middle", "parent": "root" },
    { "name": "right", "parent": "root", "x": 130 },
    { "name": "unused", "parent": "root" }
],
"slots": [)" + slots + R"(
    { "name": "left", "bone": "left", "attachment": "gun" },
    { "name": "middle", "bone": "middle", "attachment": "head" },
    { "name": "right", "bone": "right", "attachment": "gun" }
],
"skins": [{ "name": "default", "attachments": {)" + attachments + R"(
    "left": { "gun": { "width": 105, "height": 102 } },
    "middle": { "head": { "type": "mesh", "uvs": [1, 1, 0, 1, 0, 0, 1, 0], "triangles": [1, 2, 3, 1, 3, 0], "vertices": [60, -60, -60, -60, -60, 60, 60, 60], "hull": 8, "width": 120, "height": 120 } },
    "right": { "gun": { "width": 105, "height": 102 } }
} }],
"animations": {}
})";
}

/** What a node looks like once nothing changes anymore. */
Picture pictureOf(Node* node)
{
    show(node);
    GoldenRunner::runFrames(3);
    const auto picture = takePicture();
    show(nullptr);
    return picture;
}

/** An image that is not drawn must not change where the images after it are. */
std::string spineImagesStayWithTheirSlots()
{
    struct Hidden
    {
        const char* name;
        const char* slot;
        const char* attachment;
    };
    const Hidden all[] = {
        {"transparent image", R"({ "name": "hidden", "bone": "root", "attachment": "gun" },)", R"("hidden": { "gun": { "y": 100, "width": 105, "height": 102, "color": "ffffff00" } },)"},
        {"transparent slot", R"({ "name": "hidden", "bone": "root", "attachment": "gun", "color": "ffffff00" },)", R"("hidden": { "gun": { "y": 100, "width": 105, "height": 102 } },)"},
        {"inactive bone", R"({ "name": "hidden", "bone": "unused", "attachment": "gun" },)", R"("hidden": { "gun": { "y": 100, "width": 105, "height": 102 } },)"},
    };
    SpineFactory factory;
    std::string result;
    for (const bool isTwoColorTint : {false, true})
    {
        auto expectedNode = factory.create(spineRow());
        expectedNode->setTwoColorTint(isTwoColorTint);
        const auto box = expectedNode->getBoundingBox();
        const auto expected = pictureOf(expectedNode);
        if (expected.isBlank())
            return "the reference is blank";
        for (const auto& hidden : all)
        {
            auto node = factory.create(spineRow(hidden.slot, hidden.attachment));
            node->setTwoColorTint(isTwoColorTint);
            node->findBone("unused")->setActive(false); // like a bone of a skin that is not shown
            if (!node->getBoundingBox().equals(box))
                result += std::string(hidden.name) + ": it counts for the bounding box; ";
            const auto difference = compare(pictureOf(node), expected, "spineImagesStayWithTheirSlots");
            if (!difference.empty())
                result += std::string(hidden.name) + (isTwoColorTint ? ", two colors: " : ": ") + difference + "; ";
        }
    }
    return result;
}

/** Bones and constraints that belong to a skin do nothing while another skin is shown. */
std::string spineSkinsHaveTheirOwnBones()
{
    const auto json = [](bool isArmed) {
        const std::string own = isArmed ? "" : R"(, "skin": true)";
        return R"({
"skeleton": { "spine": "3.8.55" },
"bones": [
    { "name": "root" },
    { "name": "head", "parent": "root" },
    { "name": "hand", "parent": "root", "x": -150)" + own + R"( },
    { "name": "place", "parent": "root", "x": 200 }
],
"slots": [
    { "name": "head", "bone": "head", "attachment": "head" },
    { "name": "hand", "bone": "hand", "attachment": "gun" }
],
"transform": [{ "name": "push", "bones": ["head"], "target": "place", "rotateMix": 0, "translateMix": 0.5, "scaleMix": 0, "shearMix": 0)" + own + R"( }],
"skins": [
    { "name": "default", "attachments": {
        "head": { "head": { "width": 136, "height": 149 } },
        "hand": { "gun": { "width": 105, "height": 102 } }
    } },
    { "name": "armed", "bones": ["hand"], "transform": ["push"], "attachments": {} }
],
"animations": {}
})";
    };
    SpineFactory factory;
    // Without skins, a slot that has no attachment and a constraint that has no weight do the same.
    const auto armed = pictureOf(factory.create(json(true)));
    auto expectedNode = factory.create(json(true));
    expectedNode->findSlot("hand")->setAttachment(nullptr);
    expectedNode->getSkeleton()->findTransformConstraint("push")->setTranslateMix(0);
    expectedNode->updateWorldTransform();
    const auto unarmed = pictureOf(expectedNode);
    if (unarmed.isBlank() || unarmed == armed)
        return "the references are wrong";

    std::string result = compare(pictureOf(factory.create(json(false))), unarmed, "spineSkinsHaveTheirOwnBones_unarmed");
    if (!result.empty())
        result = "without the skin " + result + "; ";
    auto node = factory.create(json(false));
    node->setSkin("armed");
    node->updateWorldTransform();
    const auto difference = compare(pictureOf(node), armed, "spineSkinsHaveTheirOwnBones_armed");
    return difference.empty() ? result : result + "with the skin " + difference;
}

const char* const SPINE_CLIP = R"("clip": { "clip": { "type": "clipping", "end": "right", "vertexCount": 4, "vertices": [-150, -30, 110, -30, 150, 30, -150, 30] } },)";

/** A slot that only clips has nothing to show, so its color has no meaning. */
std::string spineClippingIgnoresTheSlotColor()
{
    SpineFactory factory;
    const auto everything = pictureOf(factory.create(spineRow()));
    const auto expected = pictureOf(factory.create(spineRow(R"({ "name": "clip", "bone": "root", "attachment": "clip" },)", SPINE_CLIP)));
    if (expected.isBlank() || expected == everything)
        return "the reference is not clipped";
    const auto actual = pictureOf(factory.create(spineRow(R"({ "name": "clip", "bone": "root", "attachment": "clip", "color": "ffffff00" },)", SPINE_CLIP)));
    return compare(actual, expected, "spineClippingIgnoresTheSlotColor");
}

/** The shader of a node draws all its slots, with the values the node has in this frame. Other nodes can use the same program with other values. */
std::string spineNodesCanHaveAShader()
{
    SpineFactory factory;
    auto program = backend::Device::getInstance()->newProgram(positionTextureColor_vert, FileUtils::getInstance()->getStringFromFile("Shaders/regression_Tint.frag"));
    const auto setTint = [](Node* node, const Color3B& color) {
        const Vec4 tint(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, 1);
        auto state = node->getProgramState();
        state->setUniform(state->getUniformLocation("u_tint"), &tint, sizeof(tint));
    };
    // A row that is clipped above one that is not. Without a shader, the color of the node does the same.
    const auto create = [&](bool isTwoColorTint, bool hasShader, const Color3B& upper, const Color3B& lower) {
        auto root = Node::create();
        for (int i = 0; i < 2; ++i)
        {
            auto node = factory.create(i ? spineRow() : spineRow(R"({ "name": "clip", "bone": "root", "attachment": "clip" },)", SPINE_CLIP));
            node->setPosition(center() + Vec2(0, i ? -80 : 80));
            node->setTwoColorTint(isTwoColorTint);
            root->addChild(node, 0, i);
            if (hasShader)
            {
                auto state = new backend::ProgramState(program);
                node->setProgramState(state);
                state->release();
                setTint(node, i ? lower : upper);
            }
            else
                node->setColor(i ? lower : upper);
        }
        return root;
    };
    const Color3B red(255, 64, 32);
    const Color3B green(64, 255, 128);
    const Color3B blue(32, 128, 255);
    std::string result;
    for (const bool isTwoColorTint : {false, true})
    {
        const auto expected = pictureOf(create(false, false, red, green));
        const auto changed = pictureOf(create(false, false, blue, green));
        const auto plain = pictureOf(create(false, false, Color3B::WHITE, green));
        if (expected.isBlank())
            return "the reference is blank";
        auto root = create(isTwoColorTint, true, red, green);
        show(root);
        GoldenRunner::runFrames(2);
        const std::string name = isTwoColorTint ? "two colors" : "one color";
        const auto check = [&](const Picture& picture, const char* when) {
            const auto difference = compare(takePicture(), picture, "spineNodesCanHaveAShader_" + std::to_string(isTwoColorTint) + when, 2);
            if (!difference.empty())
                result += name + ", " + when + ": " + difference + "; ";
        };
        check(expected, "with a shader");
        setTint(root->getChildByTag(0), blue);
        check(changed, "after a change");
        root->getChildByTag(0)->setProgramState(nullptr);
        check(plain, "without it again");
        show(nullptr);
    }

    // Nodes with one and with two colors can use the same state, although their vertices are different.
    const auto expected = pictureOf(create(false, false, red, red));
    auto root = create(false, true, red, red);
    auto upper = dynamic_cast<spine::SkeletonRenderer*>(root->getChildByTag(0));
    upper->setTwoColorTint(true);
    upper->setProgramState(root->getChildByTag(1)->getProgramState());
    show(root);
    GoldenRunner::runFrames(2);
    const auto difference = compare(takePicture(), expected, "spineNodesCanHaveAShader_shared", 2);
    if (!difference.empty())
        result += "one state for both: " + difference + "; ";
    show(nullptr);

    program->release();
    return result;
}

/** With two colors, a frame has to show what is set in this frame. If the second one is black, it looks like it does with a single color. */
std::string spineTwoColorsAreUpToDate()
{
    const auto change = [](spine::SkeletonAnimation* node) {
        node->findSlot("left")->getColor().set(1, 0.5f, 0.25f, 1);
        node->findSlot("middle")->getColor().set(0.25f, 1, 0.5f, 1);
        node->findBone("right")->setRotation(40);
        node->findBone("root")->setRotation(10);
        node->updateWorldTransform();
    };
    spine::PowInterpolation interpolation(2);
    spine::SwirlVertexEffect swirl(200, interpolation);
    swirl.setAngle(60);
    SpineFactory factory;
    std::string result;
    for (int i = 0; i < 4; ++i)
    {
        const bool isClipped = i % 2;
        const bool isSwirled = i / 2;
        const auto json = isClipped ? spineRow(R"({ "name": "clip", "bone": "root", "attachment": "clip" },)", SPINE_CLIP) : spineRow();
        auto plain = factory.create(json);
        plain->setVertexEffect(isSwirled ? &swirl : nullptr);
        change(plain);
        const auto expected = pictureOf(plain);
        auto node = factory.create(json);
        node->setVertexEffect(isSwirled ? &swirl : nullptr);
        node->setTwoColorTint(true);
        show(node);
        GoldenRunner::runFrames(3);
        change(node);
        const auto actual = takePicture();
        show(nullptr);
        if (expected.isBlank())
            return "the reference is blank";
        const auto name = std::string(isClipped ? "clipped" : "whole") + (isSwirled ? " and swirled" : "");
        const auto difference = compare(actual, expected, "spineTwoColorsAreUpToDate_" + std::to_string(i), 1);
        if (!difference.empty())
            result += name + ": " + difference + "; ";
    }
    return result;
}

/** One image with the light color 808080 and the dark color ff4000. The animation changes both, but not before its first key. */
const char* const SPINE_TWO_COLORS = R"({
"skeleton": { "spine": "3.8.55" },
"bones": [{ "name": "root" }],
"slots": [{ "name": "gun", "bone": "root", "attachment": "gun", "color": "808080ff", "dark": "ff4000" }],
"skins": [{ "name": "default", "attachments": { "gun": { "gun": { "width": 210, "height": 204 } } } }],
"animations": { "flash": { "slots": { "gun": { "twoColor": [
    { "time": 1, "light": "ffffffff", "dark": "00c0ff" },
    { "time": 2, "light": "ffffffff", "dark": "00c0ff" }
] } } } }
})";

/** SPINE_TWO_COLORS as the editor exports it to the binary format, without the animation. */
std::vector<unsigned char> spineTwoColorsInBinary()
{
    std::vector<unsigned char> data;
    const auto bytes = [&](std::initializer_list<int> values) {
        for (const int value : values)
            data.push_back(static_cast<unsigned char>(value));
    };
    const auto text = [&](const std::string& value) {
        data.push_back(static_cast<unsigned char>(value.size() + 1));
        data.insert(data.end(), value.begin(), value.end());
    };
    const auto numbers = [&](std::initializer_list<float> values) {
        for (const float value : values)
        {
            uint32_t bits;
            memcpy(&bits, &value, sizeof(bits));
            for (int shift = 24; shift >= 0; shift -= 8)
                data.push_back(static_cast<unsigned char>(bits >> shift));
        }
    };
    text("hash");
    text("3.8.55");
    numbers({0, 0, 210, 204}); // the area
    bytes({0});                // nothing only the editor needs
    bytes({1});                // one text that is referenced below by its number
    text("gun");
    bytes({1}); // bones
    text("root");
    numbers({0, 0, 0, 1, 1, 0, 0, 0});
    bytes({0, 0});
    bytes({1}); // slots
    text("gun");
    bytes({0, 0x80, 0x80, 0x80, 0xff, 0x00, 0xff, 0x40, 0x00, 1, 0}); // bone, color, dark color as 00rrggbb, attachment, blend mode
    bytes({0, 0, 0});                                                 // constraints
    bytes({1, 0, 1, 1, 0, 0, 0});                                     // the default skin with one image
    numbers({0, 0, 0, 1, 1, 210, 204});
    bytes({0xff, 0xff, 0xff, 0xff});
    bytes({0, 0, 0}); // skins, events, animations
    return data;
}

std::string checkSpineColors(spine::SkeletonAnimation* node, const std::string& when)
{
    const auto& light = node->findSlot("gun")->getColor();
    const auto& dark = node->findSlot("gun")->getDarkColor();
    const auto isNear = [](float value, int expected) { return std::abs(value * 255 - expected) < 0.01f; };
    if (isNear(light.r, 0x80) && isNear(light.g, 0x80) && isNear(light.b, 0x80) && isNear(light.a, 0xff) && isNear(dark.r, 0xff) && isNear(dark.g, 0x40) && isNear(dark.b, 0))
        return "";
    return StringUtils::format("%s the colors are %.0f %.0f %.0f %.0f and %.0f %.0f %.0f instead of 128 128 128 255 and 255 64 0; ", when.c_str(), light.r * 255, light.g * 255, light.b * 255, light.a * 255,
        dark.r * 255, dark.g * 255, dark.b * 255);
}

/** The setup pose includes the dark color. */
std::string spineSetupPoseHasTwoColors()
{
    SpineFactory factory;
    auto single = factory.create(SPINE_TWO_COLORS);
    single->findSlot("gun")->getColor().set(1, 1, 1, 1);
    const auto image = pictureOf(single);

    auto node = factory.create(SPINE_TWO_COLORS);
    node->setTwoColorTint(true);
    auto result = checkSpineColors(node, "In the beginning");
    const auto actual = pictureOf(node);
    // An opaque pixel of the image becomes light * image + dark * (1 - image).
    const auto position = center() + Vec2(0, 20);
    const auto color = image.at(position);
    const auto shown = actual.at(position);
    const auto mix = [](int value, int light, int dark) { return (value * light + (255 - value) * dark) / 255; };
    const Color3B expected(mix(color.r, 0x80, 0xff), mix(color.g, 0x80, 0x40), mix(color.b, 0x80, 0));
    if (std::abs(shown.r - expected.r) > 2 || std::abs(shown.g - expected.g) > 2 || std::abs(shown.b - expected.b) > 2)
    {
        savePicture(actual, "spineSetupPoseHasTwoColors");
        result += StringUtils::format("%d %d %d is shown instead of %d %d %d; ", shown.r, shown.g, shown.b, expected.r, expected.g, expected.b);
    }

    auto binary = factory.create(spineTwoColorsInBinary());
    binary->setTwoColorTint(true);
    result += checkSpineColors(binary, "From the binary format");
    const auto difference = compare(pictureOf(binary), actual, "spineSetupPoseHasTwoColors_binary");
    if (!difference.empty())
        result += "from the binary format " + difference + "; ";

    auto changed = factory.create(SPINE_TWO_COLORS);
    changed->findSlot("gun")->getColor().set(0, 0, 0, 1);
    changed->findSlot("gun")->getDarkColor().set(0, 0, 1, 1);
    changed->setToSetupPose();
    return result + checkSpineColors(changed, "After a change");
}

/** Before the first key of a timeline the colors are those of the setup pose, also when the animation starts again. */
std::string spineColorsReturnWhenAnimationsRepeat()
{
    SpineFactory factory;
    auto node = factory.create(SPINE_TWO_COLORS);
    node->setTwoColorTint(true);
    node->setAnimation(0, "flash", true);
    show(node);
    node->pause(); // the time only advances here
    std::string result;
    node->update(1.5f);
    const auto& light = node->findSlot("gun")->getColor();
    if (light.r != 1 || light.g != 1 || light.b != 1)
        return "the animation did not change the color";
    for (int i = 0; i < 4 && result.empty(); ++i)
    {
        node->update(i == 0 ? 0.6f : 0.1f);
        result = checkSpineColors(node, StringUtils::format("%d frames after the start", i + 1));
    }
    const auto actual = takePicture();
    show(nullptr);
    auto still = factory.create(SPINE_TWO_COLORS);
    still->setTwoColorTint(true);
    still->findSlot("gun")->getDarkColor().set(1, 0x40 / 255.0f, 0, 1);
    const auto difference = compare(actual, pictureOf(still), "spineColorsReturnWhenAnimationsRepeat");
    return difference.empty() ? result : result + difference;
}

/** A constraint changes how a bone is shown, not the bone itself, so it does the same thing in every frame. */
std::string spineConstraintsShearOnlyOnce()
{
    const auto json = R"({
"skeleton": { "spine": "3.8.55" },
"bones": [
    { "name": "root" },
    { "name": "bone", "parent": "root" },
    { "name": "target", "parent": "root", "shearY": 40 }
],
"slots": [{ "name": "gun", "bone": "bone", "attachment": "gun" }],
"transform": [{ "name": "shear", "bones": ["bone"], "target": "target", "local": true, "rotateMix": 0, "translateMix": 0, "scaleMix": 0, "shearMix": 0.5 }],
"skins": [{ "name": "default", "attachments": { "gun": { "gun": { "width": 210, "height": 204 } } } }],
"animations": {}
})";
    SpineFactory factory;
    auto expectedNode = factory.create(json);
    expectedNode->getSkeleton()->findTransformConstraint("shear")->setShearMix(0);
    auto expected = expectedNode->findBone("bone");
    expected->setShearY(20);
    expectedNode->updateWorldTransform();
    const float matrix[] = {expected->getA(), expected->getB(), expected->getC(), expected->getD()};
    const auto expectedPicture = pictureOf(expectedNode);

    auto node = factory.create(json);
    auto bone = node->findBone("bone");
    std::string result;
    for (int i = 1; i <= 5; ++i)
    {
        node->updateWorldTransform();
        const float actual[] = {bone->getA(), bone->getB(), bone->getC(), bone->getD()};
        for (int k = 0; k < 4; ++k)
            if (result.empty() && std::abs(actual[k] - matrix[k]) > 1e-5f)
                result = StringUtils::format("in frame %d the bone has %g %g %g %g instead of %g %g %g %g; ", i, actual[0], actual[1], actual[2], actual[3], matrix[0], matrix[1], matrix[2], matrix[3]);
    }
    if (bone->getShearY() != 0)
        result += StringUtils::format("the bone itself is sheared by %g; ", bone->getShearY());
    return result + compare(pictureOf(node), expectedPicture, "spineConstraintsShearOnlyOnce");
}

/** Skeleton data that several nodes share, or their animations are not cached. It has to outlive the nodes. */
class SharedSpine
{
public:
    /** The images of the atlas are in `directory`. */
    SharedSpine(const std::string& json, const std::string& atlas, const std::string& directory)
    : _atlas(atlas.c_str(), static_cast<int>(atlas.size()), directory.c_str(), &_textures)
    {
        spine::SkeletonJson reader(&_attachments);
        _data.reset(reader.readSkeletonData(json.c_str()));
        CCASSERT(_data, reader.getError().buffer());
    }

    /** The animation stays at `time`. */
    spine::SkeletonAnimation* create(const std::string& animation, float time, const std::string& skin = "")
    {
        auto node = spine::SkeletonAnimation::createWithData(_data.get());
        if (!skin.empty())
        {
            node->setSkin(skin);
            node->setSlotsToSetupPose();
        }
        node->setAnimation(0, animation, true);
        node->update(time);
        node->setTimeScale(0);
        return node;
    }

private:
    spine::Cocos2dTextureLoader _textures;
    spine::Atlas _atlas;
    spine::Cocos2dAtlasAttachmentLoader _attachments{&_atlas};
    std::unique_ptr<spine::SkeletonData> _data;
};

std::string nameOf(spine::PlayMode mode)
{
    const char* names[] = {"Exact", "Cached", "GpuSkinned", "GpuInstanced", "Original"};
    return names[static_cast<int>(mode)];
}

/** What a mode is drawn with on this device. Both modes that use the GPU need shaders which are compiled at run time. */
spine::PlayStatus expectedStatus(spine::PlayMode mode)
{
    bool isSupported = true;
#ifdef CC_USE_VULKAN
    isSupported = Renderer::getActiveRenderBackend() != RenderBackend::VULKAN;
#endif
    if (mode == spine::PlayMode::GpuSkinned && !isSupported)
        return {mode, spine::PlayMode::Exact, spine::PlayReason::DeviceUnsupported};
    // OpenGL ES 2.0 allows devices not to read textures in the vertex shader.
    const int version = Configuration::getInstance()->getGLESVersion();
    if (mode == spine::PlayMode::GpuInstanced && (!isSupported || (version && version < 30)))
        return {mode, spine::PlayMode::Cached, spine::PlayReason::DeviceUnsupported};
    return {mode, mode, spine::PlayReason::None};
}

/** Returns when all nodes are drawn in a mode. A cache is prepared during many frames, until then they are drawn in another one. */
std::string setSpineMode(const std::vector<spine::SkeletonAnimation*>& nodes, spine::PlayMode mode)
{
    const auto expected = expectedStatus(mode);
    for (auto node : nodes)
        node->setPlayMode(mode);
    const auto isWrong = [&expected](spine::SkeletonAnimation* node) {
        const auto status = node->getPlayStatus();
        return node->isVisible() && (status.active != expected.active || status.reason != expected.reason);
    };
    auto wrong = nodes.end();
    for (int i = 0; i < 1000; ++i)
    {
        GoldenRunner::runFrames(1);
        wrong = std::find_if(nodes.begin(), nodes.end(), isWrong);
        if (wrong == nodes.end())
            return "";
    }
    const auto status = (*wrong)->getPlayStatus();
    return StringUtils::format("skeleton %d is drawn as %s for reason %d instead of %s for reason %d", static_cast<int>(wrong - nodes.begin()), nameOf(status.active).c_str(),
        static_cast<int>(status.reason), nameOf(expected.active).c_str(), static_cast<int>(expected.reason));
}

/** Skeletons that cover each other, with something else in between. Drawing several at once must not change what covers what. */
struct SpineCrowd
{
    SpineCrowd(SharedSpine& spine, const std::string& animation, const std::string& skin = "", bool isTwoColorTint = false)
    : root(Node::create())
    {
        root->setPosition(center());
        root->setRotation(5);
        for (int i = 0; i < 24; ++i)
        {
            auto node = spine.create(animation, i * 0.09f, skin);
            node->setTwoColorTint(isTwoColorTint);
            const auto box = node->getBoundingBox();
            const float scale = (i == 18 ? 180 : 100) / std::max(box.size.width, box.size.height);
            node->setScale(scale);
            node->setPosition(Vec2((i % 8 - 3.5f) * 50, (i / 8 - 1) * 85) - Vec2(box.getMidX(), box.getMidY()) * scale);
            node->setColor(Color3B(static_cast<uint8_t>(255 - i * 5), static_cast<uint8_t>(i * 37 + 90), static_cast<uint8_t>(i * 91 + 60)));
            if (i % 2)
                node->setOpacity(static_cast<uint8_t>(i * 7 + 80));
            node->setVisible(i != 5);
            node->setGlobalZOrder(i == 16 ? 0.5f : 0);
            root->addChild(node, i < 3 ? -1 : i < 21 ? 0 : 1);
            nodes.push_back(node);
            if (i == 9 || i == 12)
            {
                auto sprite = Sprite::create("Images/grossini.png");
                sprite->setScale(i == 9 ? 0.4f : 0.4f / scale);
                sprite->setPosition(i == 9 ? node->getPosition() + Vec2(25, 25) : Vec2::ZERO);
                (i == 9 ? root : node)->addChild(sprite);
            }
        }
    }

    Node* root;
    std::vector<spine::SkeletonAnimation*> nodes;
};

/**
 * Where a processor and a GPU round a position differently, a pixel at an edge can change completely, so there is no tolerance that fits.
 * `moved` is the expected picture with everything moved by as much as positions may differ. More differences than that causes are wrong.
 */
std::string compareRounded(const Picture& actual, const Picture& expected, const Picture& moved, const std::string& name)
{
    const auto count = [&expected](const Picture& picture, int tolerance) {
        int different = 0;
        for (size_t i = 0; i < expected.pixels.size(); i += 4)
        {
            const auto difference = [&](int channel) { return std::abs(picture.pixels[i + channel] - expected.pixels[i + channel]); };
            different += std::max({difference(0), difference(1), difference(2)}) > tolerance;
        }
        return different;
    };
    for (const int tolerance : {0, 3, 30})
    {
        const int different = count(actual, tolerance);
        const int allowed = count(moved, tolerance) + 10; // whether a few single pixels change is left to chance
        if (different <= allowed)
            continue;
        savePicture(actual, name + "_actual");
        savePicture(expected, name + "_expected");
        return StringUtils::format("%d pixels differ by more than %d, but rounding only explains %d", different, tolerance, allowed);
    }
    return "";
}

/** Another way to draw the same, and how far positions may be from there, in pixels of the screen. */
struct SpineReference
{
    spine::PlayMode mode;
    float distance;
};

std::string compareSpineModes(SpineCrowd crowd, spine::PlayMode mode, const std::vector<SpineReference>& references, const std::string& name)
{
    show(crowd.root);
    auto result = setSpineMode(crowd.nodes, mode);
    const auto actual = takePicture();
    const auto draws = Director::getInstance()->getRenderer()->getDrawnBatches();
    if (result.empty() && expectedStatus(mode).active == spine::PlayMode::GpuInstanced && draws >= static_cast<ssize_t>(crowd.nodes.size()))
        result = StringUtils::format("%d draw calls are used for %d skeletons", static_cast<int>(draws), static_cast<int>(crowd.nodes.size()));
    for (const auto& reference : references)
    {
        if (!result.empty())
            break;
        result = setSpineMode(crowd.nodes, reference.mode);
        const auto expected = takePicture();
        const auto view = Director::getInstance()->getOpenGLView();
        crowd.root->setPosition(center() + Vec2(reference.distance / view->getScaleX(), reference.distance / view->getScaleY()));
        const auto moved = takePicture();
        crowd.root->setPosition(center());
        if (expected.isBlank())
            result = "the reference is blank";
        if (result.empty())
            result = compareRounded(actual, expected, moved, name + "_" + nameOf(reference.mode));
        if (!result.empty())
            result = "compared with " + nameOf(reference.mode) + ", " + result;
    }
    show(nullptr);
    return result.empty() ? "" : name + ": " + result + "; ";
}

std::string spineFile(const std::string& name)
{
    return FileUtils::getInstance()->getStringFromFile("spine/" + name);
}

const float ROUNDING = 0.0001f; ///< By how many pixels positions may differ that are computed in the same way.

/** Skinning on the GPU does not change the picture. */
std::string spineSkinningShowsTheSame()
{
    const std::vector<SpineReference> references = {{spine::PlayMode::Exact, ROUNDING}};
    SharedSpine spineboy(spineFile("spineboy-pro.json"), spineFile("spineboy.atlas"), "spine");
    SharedSpine raptor(spineFile("raptor-pro.json"), spineFile("raptor.atlas"), "spine");
    SharedSpine twoColors(SPINE_TWO_COLORS, spineFile("spineboy.atlas"), "spine");
    auto result = compareSpineModes({spineboy, "shoot"}, spine::PlayMode::GpuSkinned, references, "spineSkinningShowsTheSame_spineboy");
    result += compareSpineModes({raptor, "jump"}, spine::PlayMode::GpuSkinned, references, "spineSkinningShowsTheSame_raptor");
    return result + compareSpineModes({twoColors, "flash", "", true}, spine::PlayMode::GpuSkinned, references, "spineSkinningShowsTheSame_twoColors");
}

/** Instancing on the GPU shows what the cache shows, and that is as close to the default as SpineConfig::maxErrorPixels promises. */
std::string spineInstancingShowsTheSame()
{
    const std::vector<SpineReference> references = {{spine::PlayMode::Cached, ROUNDING}, {spine::PlayMode::Exact, spine::SpineConfig().maxErrorPixels}};
    SharedSpine spineboy(spineFile("spineboy-pro.json"), spineFile("spineboy.atlas"), "spine");
    SharedSpine raptor(spineFile("raptor-pro.json"), spineFile("raptor.atlas"), "spine");
    SharedSpine goblins(spineFile("goblins-pro.json"), spineFile("goblins.atlas"), "spine");
    auto result = compareSpineModes({spineboy, "run"}, spine::PlayMode::GpuInstanced, references, "spineInstancingShowsTheSame_spineboy");
    result += compareSpineModes({raptor, "walk"}, spine::PlayMode::GpuInstanced, references, "spineInstancingShowsTheSame_raptor");
    return result + compareSpineModes({goblins, "walk", "goblingirl"}, spine::PlayMode::GpuInstanced, references, "spineInstancingShowsTheSame_goblins");
}

/** White squares show the color itself. If it is computed on the GPU, it has to be the same as on the processor, not only a similar one. */
std::string spineColorsAreComputedExactly()
{
    const Color4B colors[] = {Color4B(255, 32, 64, 255), Color4B(16, 192, 240, 128)};
    const auto json = R"({
"skeleton": { "spine": "3.8.55" },
"bones": [{ "name": "root" }],
"slots": [{ "name": "square", "bone": "root", "attachment": "white" }],
"skins": [{ "name": "default", "attachments": { "square": { "white": { "width": 14, "height": 14 } } } }],
"animations": { "change": { "slots": { "square": { "color": [
    { "time": 0, "color": "ff2040ff" },
    { "time": 1, "color": "10c0f080" },
    { "time": 2, "color": "ff2040ff" }
] } } } }
})";
    // A part of the image that is white and opaque.
    const auto atlas = R"(
tank.png
size: 1024,1024
format: RGBA8888
filter: Linear,Linear
repeat: none
white
  rotate: false
  xy: 143, 147
  size: 32, 32
  orig: 32, 32
  offset: 0, 0
  index: -1
)";
    SharedSpine spine(json, atlas, "spine");
    auto root = Node::create();
    std::vector<spine::SkeletonAnimation*> nodes;
    std::vector<Vec4> expected;
    for (int i = 0; i < 300; ++i)
    {
        const float time = i * 0.00637f;
        auto node = spine.create("change", time);
        node->setPosition(center() + Vec2((i % 25 - 12) * 18.0f, (i / 25 - 5.5f) * 18));
        node->setColor(Color3B(static_cast<uint8_t>(255 - i % 97), static_cast<uint8_t>(i * 37 + 11), static_cast<uint8_t>(i * 91 + 60)));
        node->setOpacity(static_cast<uint8_t>(i % 2 ? 255 - i % 151 : 255));
        root->addChild(node);
        nodes.push_back(node);
        const float ratio = 1 - std::abs(1 - time);
        const auto mix = [&](uint8_t Color4B::*channel) { return colors[0].*channel + (colors[1].*channel - colors[0].*channel) * ratio; };
        const float alpha = mix(&Color4B::a) / 255 * node->getOpacity() / 255;
        const auto tint = node->getColor();
        expected.emplace_back(mix(&Color4B::r) * tint.r / 255 * alpha, mix(&Color4B::g) * tint.g / 255 * alpha, mix(&Color4B::b) * tint.b / 255 * alpha, 0);
    }
    show(root);
    std::string result;
    for (const auto& pair : {std::make_pair(spine::PlayMode::Exact, spine::PlayMode::GpuSkinned), std::make_pair(spine::PlayMode::Cached, spine::PlayMode::GpuInstanced)})
    {
        result += setSpineMode(nodes, pair.first);
        const auto reference = takePicture();
        result += setSpineMode(nodes, pair.second);
        const auto actual = takePicture();
        for (size_t i = 0; i < nodes.size() && result.empty(); ++i)
        {
            const auto position = nodes[i]->getPosition();
            const auto right = reference.at(position);
            const auto shown = actual.at(position);
            // Fractions are cut off, once for the color and once more when it is multiplied by the alpha.
            const auto isNear = [](int value, float wanted) { return value <= wanted + 0.6f && value >= wanted - 2.1f; };
            if (!isNear(right.r, expected[i].x) || !isNear(right.g, expected[i].y) || !isNear(right.b, expected[i].z))
                result = StringUtils::format("as %s square %d is %d %d %d instead of %.1f %.1f %.1f", nameOf(pair.first).c_str(), static_cast<int>(i), right.r, right.g, right.b, expected[i].x, expected[i].y, expected[i].z);
            else if (shown != right)
                result = StringUtils::format("as %s square %d is %d %d %d instead of %d %d %d", nameOf(pair.second).c_str(), static_cast<int>(i), shown.r, shown.g, shown.b, right.r, right.g, right.b);
        }
        if (!result.empty())
        {
            savePicture(actual, "spineColorsAreComputedExactly_actual");
            savePicture(reference, "spineColorsAreComputedExactly_expected");
            break;
        }
    }
    show(nullptr);
    return result;
}

#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
/** What these modes keep on the GPU is lost with the context and has to be made again. */
std::string spineMeshesReturnAfterContextLoss()
{
    SharedSpine raptor(spineFile("raptor-pro.json"), spineFile("raptor.atlas"), "spine");
    std::string result;
    for (const auto mode : {spine::PlayMode::GpuSkinned, spine::PlayMode::GpuInstanced})
    {
        SpineCrowd crowd(raptor, "jump");
        show(crowd.root);
        auto problem = setSpineMode(crowd.nodes, mode);
        const auto before = takePicture();
        if (before.isBlank())
            problem = "the reference is blank";
        for (int i = 0; i < 2 && problem.empty(); ++i)
        {
            RenderRegression::loseContext();
            GoldenRunner::runFrames(3);
            problem = compare(takePicture(), before, "spineMeshesReturnAfterContextLoss_" + nameOf(mode));
            if (problem.empty())
                problem = setSpineMode(crowd.nodes, mode);
        }
        show(nullptr);
        if (!problem.empty())
            result += nameOf(mode) + ": " + problem + "; ";
    }
    return result;
}
#endif

std::string commandCopiesShareBuffers()
{
    auto original = std::unique_ptr<CustomCommand>(new CustomCommand());
    original->createVertexBuffer(16, 4, CustomCommand::BufferUsage::DYNAMIC);
    auto buffer = original->getVertexBuffer();
    buffer->retain();
    std::string result;
    {
        CustomCommand copy(*original);
        CustomCommand assigned;
        assigned = copy;
        if (buffer->getReferenceCount() != 4)
            result = "expected 4 references, found " + std::to_string(buffer->getReferenceCount());
    }
    original.reset();
    if (result.empty() && buffer->getReferenceCount() != 1)
        result = "expected 1 reference after the commands were destroyed, found " + std::to_string(buffer->getReferenceCount());
    if (result.empty())
        buffer->release();
    return result;
}

class RadiusResolver : public backend::ProgramState::AutoBindingResolver
{
    bool resolveAutoBinding(backend::ProgramState* programState, const std::string& uniform, const std::string&) override
    {
        programState->setCallbackUniform(programState->getUniformLocation(uniform), [](backend::ProgramState*, const backend::UniformLocation&) {});
        return true;
    }
};

std::string materialClonesAreComplete()
{
    RadiusResolver resolver;
    auto material = Material::createWithFilename("Materials/auto_binding_test.material");
    if (!material)
        return "material not found";
    auto clone = material->clone();
    for (ssize_t t = 0; t < material->getTechniqueCount(); ++t)
    {
        auto from = material->getTechniqueByIndex(t), to = clone->getTechniqueByIndex(t);
        for (ssize_t p = 0; p < from->getPassCount(); ++p)
        {
            auto original = from->getPassByIndex(p)->getProgramState(), copy = to->getPassByIndex(p)->getProgramState();
            if (copy->getReferenceCount() != 1)
                return "a cloned pass holds " + std::to_string(copy->getReferenceCount()) + " references to its program state";
            if (copy->getCallbackUniforms().size() != original->getCallbackUniforms().size())
                return "the clone lost its uniform callbacks";
            if (copy->getFragmentTextureInfos().size() != original->getFragmentTextureInfos().size())
                return "the clone lost its textures";
        }
    }
    return "";
}

RenderTexture* renderedTexture()
{
    auto target = RenderTexture::create(128, 96, backend::PixelFormat::RGBA8888, backend::PixelFormat::D24S8);
    auto sprite = Sprite::create("Images/grossini.png");
    sprite->setPosition(64, 48);
    target->beginWithClear(0.2f, 0.4f, 0.6f, 1.0f);
    sprite->visit();
    target->end();
    Director::getInstance()->getRenderer()->render();
    return target;
}

std::string readbackSurvivesItsTarget()
{
    std::vector<unsigned char> expected, actual;
    renderedTexture()->newImage([&](Image* image) {
        expected = bytesOf(image);
        CC_SAFE_RELEASE(image);
    });
    if (expected.empty())
        return "newImage did not answer before it returned";
    int answers = 0;
#if HAS_RENDER_THREAD
    auto target = renderedTexture();
    target->retain();
    target->newImageAsync([&](Image* image) {
        actual = bytesOf(image);
        CC_SAFE_RELEASE(image);
        ++answers;
    });
    target->release(); // the pool holds the last reference and drops it at the end of this frame
#else
    actual = expected;
    answers = 1;
#endif
    GoldenRunner::runFrames(6);
    if (answers != 1)
        return std::to_string(answers) + " answers instead of one";
    return actual == expected ? "" : "newImageAsync returned other pixels than newImage";
}

std::string savedFileMatches()
{
    std::vector<unsigned char> expected;
    renderedTexture()->newImage([&](Image* image) {
        expected = bytesOf(image);
        CC_SAFE_RELEASE(image);
    });
    std::string path;
    int answers = 0;
    renderedTexture()->saveToFile(ownFile("regression_saved.png"), Image::Format::PNG, true, [&](RenderTexture* target, const std::string& file) {
        path = file;
        answers += target->getSprite() != nullptr;
    });
    GoldenRunner::runFrames(6);
    if (answers != 1)
        return std::to_string(answers) + " answers instead of one";
    auto image = new Image();
    image->initWithImageFile(path);
    const auto actual = bytesOf(image);
    image->release();
    FileUtils::getInstance()->removeFile(path);
    return actual == expected ? "" : "the file differs from the texture";
}

std::string screenshotsMatch()
{
    auto sprite = Sprite::create("Images/background3.png");
    sprite->setPosition(center());
    show(sprite);
    const auto expected = takePicture();
    std::string path;
    bool succeeded = false;
    utils::captureScreen([&](bool ok, const std::string& file) {
        succeeded = ok;
        path = file;
    }, ownFile("regression_screen.png"));
    for (int i = 0; i < 60 && path.empty(); ++i)
        GoldenRunner::runFrames(1), std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!succeeded)
        return "captureScreen failed";
    auto image = new Image();
    image->initWithImageFile(path);
    Picture actual;
    actual.width = image->getWidth();
    actual.height = image->getHeight();
    actual.pixels = bytesOf(image);
    image->release();
    FileUtils::getInstance()->removeFile(path);
    if (actual.pixels.size() * 4 == expected.pixels.size() * 3)
    {
        std::vector<unsigned char> opaque;
        for (size_t i = 0; i < actual.pixels.size(); i += 3)
            opaque.insert(opaque.end(), {actual.pixels[i], actual.pixels[i + 1], actual.pixels[i + 2], 255});
        actual.pixels.swap(opaque);
    }
    return compare(actual, expected, "screenshotsMatch");
}

std::string screenshotsShowTheScreen()
{
    // The last thing drawn in the frame goes to a texture.
    class Painter : public Sprite
    {
    public:
        CREATE_FUNC(Painter);
        void visit(Renderer* renderer, const Mat4& transform, uint32_t flags) override
        {
            Sprite::visit(renderer, transform, flags);
            if (!_target)
                _target = RenderTexture::create(64, 64);
            _target->beginWithClear(1.0f, 0.0f, 0.0f, 1.0f);
            _target->end();
        }

    private:
        RefPtr<RenderTexture> _target;
    };
    auto expected = Sprite::create();
    expected->setTexture("Images/background3.png");
    expected->setPosition(center());
    show(expected);
    const auto reference = takePicture();
    auto painter = Painter::create();
    painter->setTexture("Images/background3.png");
    painter->setPosition(center());
    show(painter);
    return compare(takePicture(), reference, "screenshotsShowTheScreen");
}

std::string screenshotsWorkAfterClearingDepth()
{
    // The last pass of the frame has no color output.
    class DepthCleaner : public Sprite
    {
    public:
        CREATE_FUNC(DepthCleaner);
        void visit(Renderer* renderer, const Mat4& transform, uint32_t flags) override
        {
            Sprite::visit(renderer, transform, flags);
            if (isCleaning)
                renderer->clear(ClearFlag::DEPTH, Color4F::BLACK, 1.0f, 0, 0.0f);
        }

        bool isCleaning = false;
    };
    auto sprite = DepthCleaner::create();
    sprite->setTexture("Images/background3.png");
    sprite->setPosition(center());
    show(sprite);
    const auto reference = takePicture();
    sprite->isCleaning = true;
    return compare(takePicture(), reference, "screenshotsWorkAfterClearingDepth");
}

std::string targetsSurviveReadbacks()
{
    auto imageOf = [](RenderTexture* target) {
        std::vector<unsigned char> pixels;
        target->newImage([&](Image* image) {
            pixels = bytesOf(image);
            CC_SAFE_RELEASE(image);
        });
        return pixels;
    };
    auto kept = renderedTexture();
    const auto expected = imageOf(kept);
    {
        AutoreleasePool pool;
        renderedTexture();
    }
    // The target drawn to last is gone, now a readback comes before the next target is made.
    if (imageOf(kept) != expected)
        return "a texture changed when another one was destroyed";
    return imageOf(renderedTexture()) == expected ? "" : "a target made after a readback was not drawn to";
}

std::string cachesCanBePurgedWhileShown()
{
    auto build = [] {
        auto root = Node::create();
        auto sprite = Sprite::create("Images/grossini.png");
        sprite->setPosition(center() - Vec2(100, 0));
        root->addChild(sprite);
        auto label = Label::createWithTTF("Purged text", "fonts/arial.ttf", 30);
        label->enableOutline(Color4B::RED, 2);
        label->setPosition(center() + Vec2(60, 0));
        root->addChild(label);
        return root;
    };
    show(build());
    FontAtlasCache::purgeCachedData();
    auto cache = Director::getInstance()->getTextureCache();
    cache->reloadTexture("Images/grossini.png");
    cache->removeAllTextures();
    GoldenRunner::runFrames(3);
    const auto actual = takePicture();
    show(build());
    return compare(actual, takePicture(), "cachesCanBePurgedWhileShown");
}

/** One of everything that is drawn in its own way. Nothing moves. */
Node* showcase()
{
    auto root = Node::create();
    const auto add = [&](Node* node, float x, float y) {
        node->setPosition(center() + Vec2(x, y));
        root->addChild(node);
    };
    root->addChild(LayerGradient::create(Color4B::BLUE, Color4B::ORANGE));
    add(Sprite::create("Images/grossini.png"), -180, 60);
    auto label = Label::createWithTTF("Context", "fonts/arial.ttf", 30);
    label->enableOutline(Color4B::RED, 2);
    add(label, 0, 100);
    add(Label::createWithSystemFont("System", "Arial", 26), 150, 100);
    add(Label::createWithBMFont("fonts/bitmapFontTest2.fnt", "Bitmap"), 0, 50);
    auto shapes = DrawNode::create();
    shapes->drawSolidCircle(Vec2::ZERO, 30, 0, 20, Color4F::GREEN);
    add(shapes, -100, -60);
    auto model = Sprite3D::create("Sprite3DTest/boss1.obj");
    model->setTexture("Sprite3DTest/boss.png");
    model->setScale(4);
    model->setForce2DQueue(true); // in front of the background
    add(model, 60, -40);
    auto clipped = layout(Layout::ClippingType::STENCIL);
    add(clipped, 160, -60);
    auto timer = ProgressTimer::create(Sprite::create("Images/blocks9.png"));
    timer->setPercentage(60);
    add(timer, -180, -80);
    return root;
}

std::string directorCanRestart()
{
    auto director = Director::getInstance();
    const auto searchPaths = FileUtils::getInstance()->getSearchPaths();
    // A restart empties the font atlases, so the first picture has to start with empty ones, too. Otherwise glyphs of earlier tests are in front,
    // the glyphs of this one are elsewhere in the atlas, and a filtered edge of a letter may be rounded to the next color.
    FontAtlasCache::purgeCachedData();
    show(showcase());
    GoldenRunner::runFrames(2);
    const auto before = takePicture();
    for (int i = 0; i < 3; ++i)
    {
        director->restart();
        GoldenRunner::runFrames(1);
        // From here on as an app starts.
        FileUtils::getInstance()->setSearchPaths(searchPaths);
        auto scene = Scene::create();
        scene->addChild(showcase());
        director->runWithScene(scene);
        GoldenRunner::runFrames(2);
        auto difference = compare(takePicture(), before, "directorCanRestart");
        if (!difference.empty())
            return difference + " after restart " + std::to_string(i + 1);
    }
#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
    // The restart removed event listeners. Those that restore resources must still be there.
    RenderRegression::loseContext();
    GoldenRunner::runFrames(3);
    auto difference = compare(takePicture(), before, "directorCanRestart_context");
    if (!difference.empty())
        return difference + " after the context was lost";
#endif
    return "";
}

#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
std::string everythingReturnsAfterContextLoss()
{
    show(showcase());
    GoldenRunner::runFrames(2);
    const auto before = takePicture();
    RenderRegression::loseContext();
    GoldenRunner::runFrames(3);
    auto difference = compare(takePicture(), before, "everythingReturnsAfterContextLoss");
    if (!difference.empty())
        return difference;
    show(showcase());
    return compare(takePicture(), before, "everythingReturnsAfterContextLoss_new");
}

std::string paintedTexturesReturnAfterContextLoss()
{
    auto root = Node::create();
    {
        AutoreleasePool pool;
        auto sprite = Sprite::createWithTexture(renderedTexture()->getSprite()->getTexture());
        sprite->setPosition(center());
        root->addChild(sprite);
    }
    // Only the texture is left of the target. It has to come back as often as the context is lost.
    show(root);
    const auto before = takePicture();
    for (int i = 0; i < 3; ++i)
    {
        RenderRegression::loseContext();
        GoldenRunner::runFrames(3);
        auto difference = compare(takePicture(), before, "paintedTexturesReturnAfterContextLoss");
        if (!difference.empty())
            return difference;
    }
    return "";
}
#endif

/** What a picture shows inside or outside of a rectangle of the scene. Everything else becomes black. */
Picture part(Picture picture, const Rect& area, bool isInside)
{
    auto view = Director::getInstance()->getOpenGLView();
    const auto& viewport = view->getViewPortRect();
    const int left = static_cast<int>(area.getMinX() * view->getScaleX() + viewport.origin.x), right = static_cast<int>(area.getMaxX() * view->getScaleX() + viewport.origin.x);
    const int bottom = static_cast<int>(area.getMinY() * view->getScaleY() + viewport.origin.y), top = static_cast<int>(area.getMaxY() * view->getScaleY() + viewport.origin.y);
    for (int y = 0; y < picture.height; ++y)
        for (int x = 0; x < picture.width; ++x)
        {
            const int up = picture.height - 1 - y;
            if ((x >= left && x < right && up >= bottom && up < top) != isInside)
                std::fill_n(&picture.pixels[(y * picture.width + x) * 4], 3, static_cast<unsigned char>(0));
        }
    return picture;
}

std::string modelsStayInTheirGroup()
{
    const auto model = [] {
        auto sprite = Sprite3D::create("Sprite3DTest/boss1.obj");
        sprite->setTexture("Sprite3DTest/boss.png");
        sprite->setScale(12);
        return sprite;
    };
    // 3D commands are rendered before the others of a group, so what sets up the group must come even earlier.
    const Rect area(center() - Vec2(30, 30), Size(60, 60));
    auto rectangle = ClippingRectangleNode::create(area);
    auto clipped = model();
    clipped->setPosition(center());
    rectangle->addChild(clipped);
    show(rectangle);
    auto picture = takePicture();
    if (part(picture, area, true).isBlank())
        return "a model in a ClippingRectangleNode is missing";
    if (!part(picture, Rect(area.origin - Vec2(1, 1), area.size + Size(2, 2)), false).isBlank())
        return "a model is drawn outside of its ClippingRectangleNode";

    auto shape = DrawNode::create();
    shape->drawSolidRect(area.origin, Vec2(area.getMaxX(), area.getMaxY()), Color4F::WHITE);
    auto clipper = ClippingNode::create(shape);
    clipped = model();
    clipped->setPosition(center());
    clipper->addChild(clipped);
    show(clipper);
    picture = takePicture();
    if (part(picture, area, true).isBlank())
        return "a model in a ClippingNode is missing";
    if (!part(picture, Rect(area.origin - Vec2(1, 1), area.size + Size(2, 2)), false).isBlank())
        return "a model is drawn outside of its ClippingNode";

    auto target = RenderTexture::create(128, 96, backend::PixelFormat::RGBA8888, backend::PixelFormat::D24S8);
    auto root = Node::create();
    target->setPosition(-500, -500); // not on the screen
    target->setAutoDraw(true);
    target->setClearFlags(ClearFlag::ALL);
    target->setClearColor(Color4F::BLACK);
    target->setClearDepth(1);
    auto drawn = model();
    drawn->setPosition(center());
    target->addChild(drawn);
    root->addChild(target);
    show(root);
    GoldenRunner::runFrames(1);
    return takePicture().isBlank() ? "" : "a model for a render target is drawn to the screen";
}

std::string nodesCanGoAwayBeforeTheyAreRendered()
{
    // Visiting outside of a scene draws at once, so neither the node nor its other uses in the frame matter afterwards.
    const auto paint = [](bool destroysEarly) {
        RefPtr<RenderTexture> target = RenderTexture::create(128, 96, backend::PixelFormat::RGBA8888, backend::PixelFormat::D24S8);
        auto sprite = new Sprite();
        sprite->initWithFile("Images/grossini.png");
        sprite->setPosition(40, 48);
        target->beginWithClear(0, 0, 0.4f, 1);
        sprite->visit();
        target->end();
        sprite->setPosition(90, 48);
        target->begin();
        sprite->visit();
        target->end();
        if (destroysEarly)
        {
            sprite->release();
            GoldenRunner::runFrames(1);
        }
        else
        {
            Director::getInstance()->getRenderer()->render();
            GoldenRunner::runFrames(1);
            sprite->release();
        }
        std::vector<unsigned char> pixels;
        target->newImage([&](Image* image) {
            pixels = bytesOf(image);
            CC_SAFE_RELEASE(image);
        });
        return pixels;
    };
    show(nullptr);
    const auto expected = paint(false), actual = paint(true);
    if (expected.empty() || std::all_of(expected.begin(), expected.end(), [&](unsigned char value) { return value == expected[0]; }))
        return "nothing was drawn";
    if (actual != expected)
        return "a node that is destroyed early is drawn differently";

    // Removing a node while the frame is recorded takes its commands along.
    auto root = Node::create();
    auto sprite = Sprite::create("Images/grossini.png");
    sprite->setPosition(center());
    root->addChild(sprite);
    show(root);
    auto listener = Director::getInstance()->getEventDispatcher()->addCustomEventListener(Director::EVENT_AFTER_VISIT, [root](EventCustom*) { root->removeAllChildren(); });
    GoldenRunner::runFrames(1);
    Director::getInstance()->getEventDispatcher()->removeEventListener(listener);
    const auto picture = takePicture();
    return picture.isBlank() ? "" : "a removed node is still drawn";
}

std::string imagesArriveInOrder()
{
    // Several threads load them, some more than once, and the callbacks still come as if there was only one.
    show(nullptr);
    auto cache = Director::getInstance()->getTextureCache();
    const char* files[] = {"Images/background1.png", "Images/r1.png", "Images/background2.png", "Images/ball.png", "Images/background3.png", "Images/missing.png", "Images/grossini.png", "Images/HelloWorld.png"};
    for (auto file : files)
        cache->removeTextureForKey(file);
    std::vector<int> order;
    std::vector<Texture2D*> textures;
    const int count = 48;
    for (int i = 0; i < count; ++i)
        cache->addImageAsync(files[i * 5 % 8], [&, i](Texture2D* texture) {
            order.push_back(i);
            textures.push_back(texture);
            if (i % 7 == 3)
                cache->removeTextureForKey(files[i * 5 % 8]); // the next one wants it again
        }, i % 11 == 5 ? "forget" : "keep");
    cache->unbindImageAsync("forget");
    for (int i = 0; i < 400 && (order.empty() || order.back() != count - 1); ++i)
        GoldenRunner::runFrames(1), std::this_thread::sleep_for(std::chrono::milliseconds(2));
    std::vector<int> expected;
    for (int i = 0; i < count; ++i)
        if (i % 11 != 5 && std::string(files[i * 5 % 8]) != "Images/missing.png")
            expected.push_back(i);
    // A missing file is answered at once.
    order.erase(std::remove_if(order.begin(), order.end(), [&](int i) { return std::string(files[i * 5 % 8]) == "Images/missing.png"; }), order.end());
    if (order != expected)
        return std::to_string(order.size()) + " of " + std::to_string(expected.size()) + " callbacks came, or in another order";
    const auto failed = std::count(textures.begin(), textures.end(), nullptr);
    if (failed != count / 8)
        return std::to_string(failed) + " images could not be loaded";

    // Leaving in the middle.
    for (auto file : files)
        cache->removeTextureForKey(file);
    for (int i = 0; i < count; ++i)
        cache->addImageAsync(files[i % 8], [](Texture2D*) {});
    cache->unbindAllImageAsync();
    GoldenRunner::runFrames(60);
    return "";
}

std::string repeatedRequestsShareTheTexture()
{
    // The cache forgets the texture between the answers. Loading the image again would stop the game, because it would
    // happen on this thread.
    show(nullptr);
    auto cache = Director::getInstance()->getTextureCache();
    const std::string file = "Images/texture2048x2048.png";
    cache->removeTextureForKey(file);
    RefPtr<Texture2D> textures[3];
    int answers = 0;
    for (auto& result : textures)
        cache->addImageAsync(file, [&](Texture2D* texture) {
            result = texture;
            ++answers;
            if (answers < 3)
                cache->removeTextureForKey(file);
        });
    for (int i = 0; i < 400 && answers < 3; ++i)
        GoldenRunner::runFrames(1), std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (answers != 3 || !textures[0])
        return std::to_string(answers) + " of 3 callbacks came";
    if (textures[1] != textures[0] || textures[2] != textures[0])
        return "the image was loaded more than once";
    if (cache->getTextureForKey(file) != textures[0])
        return "the cache does not have the texture";
    cache->removeTextureForKey(file);
    return "";
}

#if HAS_RENDER_THREAD
std::string compressedImagesAreShown()
{
    // Files with four squares of one color each are made here, so the exact colors are known.
    const uint8_t colors[4][4] = {{0x77 + 2, 0x33 + 2, 0xbb + 2, 255}, {0x22 + 2, 0xaa + 2, 0x44 + 2, 255}, {0x99 + 2, 0x99 + 2, 0x11 + 2, 255}, {0x55 + 2, 0x66 + 2, 0xcc + 2, 255}};
    const int size = 120; // a multiple of all block sizes
    const auto colorAt = [&](int x, int y, int block) { return colors[(x * block * 2 >= size) + (y * block * 2 >= size) * 2]; };
    struct Variant
    {
        const char* name;
        bool isSupported;
        int block;
        bool isETC, hasAlpha;
    };
    const auto configuration = Configuration::getInstance();
    const Variant variants[] = {{"ETC2 RGB", configuration->supportsETC2(), 4, true, false}, {"ETC2 RGBA", configuration->supportsETC2(), 4, true, true}, {"ASTC 4x4", configuration->supportsASTC(), 4, false, true},
        {"ASTC 5x5", configuration->supportsASTC(), 5, false, true}, {"ASTC 6x6", configuration->supportsASTC(), 6, false, true}, {"ASTC 8x8", configuration->supportsASTC(), 8, false, true}};
    for (const auto& variant : variants)
    {
        std::vector<uint8_t> file;
        if (variant.isETC)
            file = {'P', 'K', 'M', ' ', '2', '0', 0, static_cast<uint8_t>(variant.hasAlpha ? 3 : 1), 0, size, 0, size, 0, size, 0, size};
        else
            file = {0x13, 0xab, 0xa1, 0x5c, static_cast<uint8_t>(variant.block), static_cast<uint8_t>(variant.block), 1, size, 0, 0, size, 0, 0, 1, 0, 0};
        for (int y = 0; y < size / variant.block; ++y)
            for (int x = 0; x < size / variant.block; ++x)
            {
                const auto color = colorAt(x, y, variant.block);
                if (variant.isETC)
                {
                    if (variant.hasAlpha)
                        file.insert(file.end(), {255, 0, 0, 0, 0, 0, 0, 0}); // the same alpha everywhere
                    for (int channel = 0; channel < 3; ++channel)
                        file.push_back(static_cast<uint8_t>((color[channel] - 2) / 17 * 17)); // both halves
                    file.insert(file.end(), {0, 0, 0, 0, 0}); // the smallest correction, + 2
                }
                else
                {
                    file.insert(file.end(), {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}); // one color for the block
                    for (int channel = 0; channel < 4; ++channel)
                        file.insert(file.end(), {color[channel], color[channel]});
                }
            }
        RefPtr<Image> image = new Image();
        image->release();
        const bool isLoaded = image->initWithImageData(file.data(), file.size());
        if (isLoaded != variant.isSupported)
            return std::string(variant.name) + (isLoaded ? " was loaded although it is not supported" : " could not be loaded");
        RefPtr<Image> incomplete = new Image();
        incomplete->release();
        if (incomplete->initWithImageData(file.data(), file.size() - 1))
            return std::string(variant.name) + ": an incomplete file was loaded";
        if (!isLoaded)
            continue;
        auto texture = new Texture2D();
        texture->initWithImage(image);
        texture->setAliasTexParameters();
        auto sprite = Sprite::createWithTexture(texture);
        texture->release();
        sprite->setPosition(center());
        show(sprite);
        const auto picture = takePicture();
        const auto quarter = sprite->getContentSize() / 4;
        for (int i = 0; i < 4; ++i)
        {
            const auto actual = picture.at(center() + Vec2(i % 2 ? quarter.width : -quarter.width, i / 2 ? -quarter.height : quarter.height));
            if (actual != Color3B(colors[i][0], colors[i][1], colors[i][2]))
                return std::string(variant.name) + StringUtils::format(": square %d is (%d, %d, %d) instead of (%d, %d, %d)", i, actual.r, actual.g, actual.b, colors[i][0], colors[i][1], colors[i][2]);
        }
    }
    return "";
}

std::string bigImagesArriveComplete()
{
    // They are uploaded in several frames. Nobody may see that, not even when the graphics context is lost meanwhile.
    const std::string file = "Images/texture2048x2048.png";
    auto cache = Director::getInstance()->getTextureCache();
    const auto showImage = [](Texture2D* texture) {
        auto sprite = Sprite::createWithTexture(texture);
        sprite->setScale(Director::getInstance()->getVisibleSize().height / sprite->getContentSize().height);
        sprite->setPosition(center());
        show(sprite);
        return takePicture();
    };
    cache->removeTextureForKey(file);
    const auto expected = showImage(cache->addImage(file));
    for (int losesContext = 0; losesContext < 2; ++losesContext)
    {
        show(nullptr);
        cache->removeTextureForKey(file);
        GoldenRunner::runFrames(3); // until the old one is gone
        Texture2D* texture = nullptr;
        cache->addImageAsync(file, [&](Texture2D* loaded) { texture = loaded; });
        const auto countTextures = [] { return RenderRegression::countResources(); };
        const auto before = countTextures();
        int frames = 0;
        for (; frames < 1000 && countTextures() == before && !texture; ++frames)
            GoldenRunner::runFrames(1), std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (texture)
            return "the image was uploaded in a single frame";
        if (losesContext)
            RenderRegression::loseContext(); // does nothing where that is not supported
        for (frames = 0; frames < 100 && !texture; ++frames)
            GoldenRunner::runFrames(1);
        if (!texture)
            return "the image did not arrive";
        const auto difference = compare(showImage(texture), expected, "bigImagesArriveComplete");
        if (!difference.empty())
            return std::string(losesContext ? "context lost: " : "") + difference;
    }
    show(nullptr);
    cache->removeTextureForKey(file);
    return expected.isBlank() ? "nothing was drawn" : "";
}
#endif

std::string nodesCanChangeBeforeTheyAreRendered()
{
    // Everything here gets new memory for its vertices after it was visited, while its commands wait for being rendered.
    auto root = Node::create();
    const auto add = [&](Node* node, float x, float y) {
        node->setPosition(center() + Vec2(x, y));
        root->addChild(node);
    };
    auto text = Label::createWithBMFont("fonts/futura-48.fnt", "ab");
    add(text, 0, 80);
    auto polygon = Sprite::create(AutoPolygon::generatePolygon("Images/grossini.png"));
    add(polygon, -120, 0);
    auto stretched = Sprite::create("Images/blocks9.png");
    stretched->setCenterRectNormalized(Rect(0.3f, 0.3f, 0.4f, 0.4f));
    stretched->setContentSize(Size(120, 70));
    add(stretched, 0, 0);
    auto batch = SpriteBatchNode::create("Images/ball.png", 1);
    batch->addChild(Sprite::createWithTexture(batch->getTexture()));
    add(batch, 100, 0);
    auto particles = ParticleFire::createWithTotalParticles(20);
    particles->setTexture(Director::getInstance()->getTextureCache()->addImage("Images/fire.png"));
    add(particles, 0, -80);
    show(root);
    GoldenRunner::runFrames(5);
    int step = 0;
    auto listener = Director::getInstance()->getEventDispatcher()->addCustomEventListener(Director::EVENT_AFTER_VISIT, [&](EventCustom*) {
        ++step;
        text->setString(std::string(step * 40, 'x'));
        text->updateContent();
        polygon->setPolygonInfo(AutoPolygon::generatePolygon(step % 2 ? "Images/grossinis_sister1.png" : "Images/grossini.png"));
        stretched->setCenterRectNormalized(step % 2 ? Rect(0, 0, 1, 1) : Rect(0.2f, 0.2f, 0.5f, 0.5f));
        for (int i = 0; i < 40; ++i)
            batch->addChild(Sprite::createWithTexture(batch->getTexture()));
        particles->setTotalParticles(20 + step * 50);
    });
    GoldenRunner::runFrames(6);
    Director::getInstance()->getEventDispatcher()->removeEventListener(listener);
    return takePicture().isBlank() ? "nothing was drawn" : "";
}

std::string capturedNodesCanBeRemoved()
{
    auto root = Node::create();
    auto sprite = Sprite::create("Images/grossini.png");
    sprite->setPosition(center());
    root->addChild(sprite);
    show(root);
    int answers = 0;
    std::vector<unsigned char> pixels;
    utils::captureNode(sprite, [&](Image* image) {
        pixels = bytesOf(image);
        CC_SAFE_RELEASE(image);
        ++answers;
    });
    sprite->removeFromParent();
    GoldenRunner::runFrames(5);
    if (answers != 1)
        return std::to_string(answers) + " answers instead of one";
    return std::any_of(pixels.begin(), pixels.end(), [](unsigned char value) { return value != 0; }) ? "" : "the picture is empty";
}

std::string thresholdsWorkForAllStencils()
{
    // Every stencil must cut out its shape, not its rectangle, and follow the threshold.
    const std::pair<const char*, std::function<Node*()>> stencils[] = {
        {"sprite", [] { return Sprite::create("Images/grossini.png"); }},
        {"label", [] { return Label::createWithTTF("Agx", "fonts/arial.ttf", 70); }},
        {"system font", [] { return Label::createWithSystemFont("Agx", "Arial", 70); }},
        {"bitmap font", [] { return Label::createWithBMFont("fonts/futura-48.fnt", "Agx"); }},
    };
    const auto color = [](const Picture& picture) {
        int covered = 0;
        for (size_t i = 0; i < picture.pixels.size(); i += 4)
            covered += picture.pixels[i] || picture.pixels[i + 1] || picture.pixels[i + 2];
        return covered;
    };
    for (const auto& stencil : stencils)
    {
        const auto create = [&](float threshold) {
            auto node = stencil.second();
            node->setPosition(center());
            auto clipper = ClippingNode::create(node);
            clipper->setAlphaThreshold(threshold);
            clipper->addChild(LayerColor::create(Color4B::GREEN));
            return clipper;
        };
        show(create(1));
        const auto rectangle = takePicture();
        auto clipper = create(0.05f);
        show(clipper);
        const auto shape = takePicture();
        if (color(shape) == 0)
            return std::string(stencil.first) + ": everything is cut away";
        if (color(shape) >= color(rectangle))
            return std::string(stencil.first) + ": the threshold has no effect";
        clipper->setAlphaThreshold(0.9f);
        GoldenRunner::runFrames(1);
        const auto smaller = takePicture();
        show(create(0.9f));
        auto difference = compare(smaller, takePicture(), "thresholdsWorkForAllStencils");
        if (!difference.empty())
            return std::string(stencil.first) + ", changed threshold: " + difference;
        if (color(smaller) == 0 || color(smaller) > color(shape))
            return std::string(stencil.first) + ": a higher threshold does not cut away more";

        // The node looks as before when it is shown elsewhere.
        clipper = create(0.5f);
        show(clipper);
        RefPtr<Node> node = clipper->getStencil();
        clipper->setStencil(DrawNode::create());
        auto root = Node::create();
        root->addChild(node);
        show(root);
        const auto actual = takePicture();
        auto fresh = stencil.second();
        fresh->setPosition(center());
        show(fresh);
        difference = compare(actual, takePicture(), "thresholdsWorkForAllStencils_released");
        if (!difference.empty())
            return std::string(stencil.first) + ", used as a stencil before: " + difference;
    }
    return "";
}

std::string batchesShowWhatIsWrittenDirectly()
{
    // A batch that does not change is kept on the GPU. That must not hide changes through a pointer someone kept.
    const auto create = [] {
        auto batch = SpriteBatchNode::create("Images/blocks9.png", 400);
        for (int i = 0; i < 400; ++i)
        {
            auto sprite = Sprite::createWithTexture(batch->getTexture());
            sprite->setScale(0.1f);
            sprite->setPosition(20 + i % 25 * 15, 20 + i / 25 * 15);
            batch->addChild(sprite);
        }
        return batch;
    };
    const int changed = 207; // in the middle, wide screens do not show the top and the bottom
    const auto paint = [](V3F_C4B_T2F_Quad& quad) { quad.tl.colors = quad.tr.colors = quad.bl.colors = quad.br.colors = Color4B::RED; };
    auto batch = create();
    show(batch);
    GoldenRunner::runFrames(3);
    auto quads = batch->getTextureAtlas()->getQuads();
    GoldenRunner::runFrames(3);
    paint(quads[changed]);
    GoldenRunner::runFrames(1);
    const auto actual = takePicture();
    batch = create();
    show(batch);
    const auto unpainted = takePicture();
    paint(batch->getTextureAtlas()->getQuads()[changed]);
    GoldenRunner::runFrames(1);
    const auto expected = takePicture();
    if (expected == unpainted)
        return "the change is not visible at all";
    auto difference = compare(actual, expected, "batchesShowWhatIsWrittenDirectly");
    if (!difference.empty())
        return difference;

    // Moving the whole batch and showing it twice in a frame, once while it changes.
    batch = create();
    auto root = Node::create();
    root->addChild(batch);
    show(root);
    GoldenRunner::runFrames(3);
    batch->setPosition(10, 6);
    GoldenRunner::runFrames(2);
    const auto moved = takePicture();
    auto fresh = create();
    fresh->setPosition(10, 6);
    show(fresh);
    return compare(moved, takePicture(), "batchesShowWhatIsWrittenDirectly_moved");
}

#if HAS_RENDER_THREAD
/** Draws triangles from memory everyone can write to. */
class OpenTriangles : public Node
{
public:
    static OpenTriangles* create()
    {
        auto node = new OpenTriangles();
        node->autorelease();
        for (int i = 0; i < 40; ++i)
        {
            const float x = 200.0f + i % 10 * 12, y = 20.0f + i / 10 * 12;
            const Vec2 corners[] = {{0, 1}, {0, 0}, {1, 1}, {1, 0}};
            for (const auto& corner : corners)
                node->vertices.push_back({Vec3(x + corner.x * 10, y + corner.y * 10, 0), Color4B::WHITE, Tex2F(corner.x, 1 - corner.y)});
            for (int corner : {0, 1, 2, 3, 2, 1})
                node->indices.push_back(static_cast<unsigned short>(i * 4 + corner));
        }
        node->_texture = Director::getInstance()->getTextureCache()->addImage("Images/grossini.png");
        return node;
    }
    void draw(Renderer* renderer, const Mat4& transform, uint32_t flags) override
    {
        _command.setProgramState(_texture->getSpriteProgramState());
        _command.init(_globalZOrder, _texture, BlendFunc::ALPHA_PREMULTIPLIED, {vertices.data(), indices.data(), static_cast<unsigned int>(vertices.size()), static_cast<unsigned int>(indices.size())}, transform, flags);
        renderer->addCommand(&_command);
    }

    std::vector<V3F_C4B_T2F> vertices;
    std::vector<unsigned short> indices;

private:
    TrianglesCommand _command;
    RefPtr<Texture2D> _texture;
};

/** Writes to the vertices it inherits, as subclasses can. */
class OpenSprite : public Sprite
{
public:
    static OpenSprite* create(const std::string& file)
    {
        auto sprite = new OpenSprite();
        sprite->autorelease();
        sprite->initWithFile(file);
        return sprite;
    }
    void paint(const Color4B& color) { _quad.tl.colors = _quad.bl.colors = color; }
};

struct StillLife
{
    Node* root = Node::create();
    std::vector<Sprite*> sprites;
    std::vector<Label*> labels;
    OpenTriangles* open = OpenTriangles::create();
    OpenSprite* openSprite = OpenSprite::create("Images/grossini.png");

    StillLife()
    {
        openSprite->setPosition(400, 45);
        openSprite->setScale(0.5f);
        root->addChild(openSprite, 4);
        for (int i = 0; i < 600; ++i)
        {
            auto sprite = Sprite::create(i % 2 ? "Images/grossini.png" : "Images/blocks9.png");
            sprite->setScale(0.1f);
            sprite->setPosition(20 + i % 40 * 11, 70 + i / 40 * 10);
            root->addChild(sprite, 1);
            sprites.push_back(sprite);
        }
        // Its position does not depend on its size.
        sprites[21]->setAnchorPoint(Vec2::ZERO);
        for (int i = 0; i < 20; ++i)
        {
            auto label = Label::createWithTTF("Text " + std::to_string(i), "fonts/arial.ttf", 14);
            label->setPosition(50 + i % 5 * 90, 230 + i / 5 * 20);
            root->addChild(label, 2);
            labels.push_back(label);
        }
        root->addChild(open, 3);
    }
};

/** How many bytes of vertices and indices the next frame uploads. */
int uploadOfNextFrame()
{
    auto director = Director::getInstance();
    if (director->getRenderer()->getActiveRenderThreadMode() != RenderThreadMode::MULTI_THREADED)
        return 0; // The commands are executed before they could be looked at.
    std::string packet;
    auto listener = director->getEventDispatcher()->addCustomEventListener(Director::EVENT_AFTER_DRAW, [&packet](EventCustom*) { packet = RenderRegression::describePacket(); });
    GoldenRunner::runFrames(1);
    director->getEventDispatcher()->removeEventListener(listener);
    int bytes = 0;
    const std::string size = "data=";
    for (auto upload = packet.find("UpdateBuffer"); upload != std::string::npos; upload = packet.find("UpdateBuffer", upload + 1))
        bytes += atoi(packet.c_str() + packet.find(size, upload) + size.size());
    return bytes;
}

std::string checkStillTriangles()
{
    // Triangles that did not change stay on the GPU. Whatever changes afterwards has to look as if it had always been so.
    using Change = std::function<void(StillLife&)>;
    const std::vector<std::pair<std::string, Change>> changes = {
        {"nothing", [](StillLife&) {}},
        {"position", [](StillLife& life) { life.sprites[60]->setPosition(200, 300); }},
        {"position of all", [](StillLife& life) { life.root->setPosition(5, 7); }},
        {"rotation", [](StillLife& life) { life.labels[3]->setRotation(30); }},
        {"color", [](StillLife& life) { life.sprites[10]->setColor(Color3B::RED); }},
        {"opacity", [](StillLife& life) { life.sprites[11]->setOpacity(90); }},
        {"flip", [](StillLife& life) { life.sprites[13]->setFlippedX(true); }},
        {"area", [](StillLife& life) { life.sprites[12]->setTextureRect(Rect(0, 0, 40, 40)); }},
        {"area of the same size", [](StillLife& life) { life.sprites[22]->setTextureRect(Rect(Vec2(20, 20), life.sprites[22]->getContentSize())); }},
        {"size", [](StillLife& life) { life.sprites[21]->setContentSize(Size(150, 90)); }},
        {"texture", [](StillLife& life) { life.sprites[14]->setTexture("Images/grossinis_sister1.png"); }},
        {"blending", [](StillLife& life) { life.sprites[15]->setBlendFunc(BlendFunc::ADDITIVE); }},
        {"order", [](StillLife& life) { life.sprites[16]->setLocalZOrder(5), life.sprites[16]->setPosition(230, 40); }},
        {"visibility", [](StillLife& life) { life.sprites[17]->setVisible(false); }},
        {"one more", [](StillLife& life) { life.root->addChild(Sprite::create("Images/grossini.png"), 1); }},
        {"one less", [](StillLife& life) { life.sprites[18]->removeFromParent(); }},
        {"text", [](StillLife& life) { life.labels[4]->setString("Other"); }},
        {"color of a text", [](StillLife& life) { life.labels[5]->setTextColor(Color4B::GREEN); }},
        {"opacity of a text", [](StillLife& life) { life.labels[6]->setOpacity(100); }},
        {"shadow", [](StillLife& life) { life.labels[7]->enableShadow(Color4B::BLUE, Size(2, -2)); }},
        {"written directly", [](StillLife& life) { life.open->vertices[9].colors = Color4B::MAGENTA; }},
        {"index written directly", [](StillLife& life) { life.open->indices[30] = life.open->indices[31]; }},
        {"written by a subclass", [](StillLife& life) { life.openSprite->paint(Color4B::GREEN); }},
        {"written through a pointer", [](StillLife& life) { life.sprites[19]->getPolygonInfo().triangles.verts[1].colors = Color4B::ORANGE; }},
        {"moved directly", [](StillLife& life) { life.open->vertices[0].vertices.y += 9; }},
    };
    // What changed often before is only kept after a while. That is about speed, not about what is checked here.
    auto renderer = Director::getInstance()->getRenderer();
    renderer->setStillTrianglesKept(false);
    renderer->setStillTrianglesKept(true);
    for (const auto& change : changes)
    {
        StillLife life;
        show(life.root);
        GoldenRunner::runFrames(5);
        const auto upload = uploadOfNextFrame();
        if (upload)
            return change.first + ": a still picture is uploaded again, " + std::to_string(upload) + " bytes";
        change.second(life);
        GoldenRunner::runFrames(1);
        const auto actual = takePicture();
        // Drawn once more, now that it stands still again.
        GoldenRunner::runFrames(4);
        const auto later = takePicture();

        StillLife fresh;
        change.second(fresh);
        show(fresh.root);
        const auto expected = takePicture();
        for (const auto& picture : {&actual, &later})
        {
            const auto difference = compare(*picture, expected, "stillTrianglesAreKept");
            if (!difference.empty())
                return change.first + (picture == &actual ? ": " : ", later: ") + difference;
        }
    }

    // What moves in every frame does not make the renderer upload what stands still before and behind it.
    StillLife life;
    show(life.root);
    const auto firstUpload = uploadOfNextFrame();
    for (int i = 0; i < 20; ++i)
    {
        life.sprites[300]->setRotation(i * 9);
        GoldenRunner::runFrames(1);
    }
    life.sprites[300]->setRotation(180);
    const auto movingUpload = uploadOfNextFrame();
    log("StillTrianglesAreKept: %d bytes are uploaded in the first frame, %d while one sprite moves", firstUpload, movingUpload);
    if (movingUpload > 200)
        return "one sprite moves, but so many bytes are uploaded: " + std::to_string(movingUpload);
    const auto moving = takePicture();
    StillLife rotated;
    rotated.sprites[300]->setRotation(180);
    show(rotated.root);
    auto difference = compare(moving, takePicture(), "stillTrianglesAreKept_moving");
    if (!difference.empty())
        return "while something moves: " + difference;

    // Something fades while nothing moves, and stops.
    life = StillLife();
    show(life.root);
    for (int i = 0; i < 40; ++i)
    {
        life.sprites[20]->setOpacity(static_cast<uint8_t>(255 - i * 5));
        life.open->vertices[0].colors.g = static_cast<uint8_t>(i * 3);
        GoldenRunner::runFrames(1);
    }
    const auto faded = takePicture();
    GoldenRunner::runFrames(40);
    const auto upload = uploadOfNextFrame();
    if (upload)
        return "what faded is still uploaded, " + std::to_string(upload) + " bytes";
    difference = compare(takePicture(), faded, "stillTrianglesAreKept_faded");
    if (!difference.empty())
        return "after fading: " + difference;

    // The buffers are gone with the graphics context, or given back when memory is low.
    Director::getInstance()->freeUnusedMemory();
    GoldenRunner::runFrames(1);
    difference = compare(takePicture(), faded, "stillTrianglesAreKept_freed");
    if (!difference.empty())
        return "after freeing memory: " + difference;
    GoldenRunner::runFrames(5);
    if (RenderRegression::loseContext())
    {
        GoldenRunner::runFrames(3);
        difference = compare(takePicture(), faded, "stillTrianglesAreKept_lost");
        if (!difference.empty())
            return "after the graphics context was lost: " + difference;
    }

    // It can be switched off at any time.
    GoldenRunner::runFrames(5);
    renderer->setStillTrianglesKept(false);
    difference = compare(takePicture(), faded, "stillTrianglesAreKept_off");
    if (!difference.empty())
        return "after switching it off: " + difference;
    GoldenRunner::runFrames(5);
    if (renderer->getActiveRenderThreadMode() == RenderThreadMode::MULTI_THREADED && !uploadOfNextFrame())
        return "nothing is uploaded although it is switched off";
    return "";
}

std::string stillTrianglesAreKept()
{
    auto renderer = Director::getInstance()->getRenderer();
    const bool wasKept = renderer->areStillTrianglesKept();
    renderer->setStillTrianglesKept(true);
    const auto problem = checkStillTriangles();
    renderer->setStillTrianglesKept(wasKept);
    return problem;
}
#endif

std::string customProgramsAreUsed()
{
    // A program that is set must be the one that is used, for every node that has one.
    const auto fragment = FileUtils::getInstance()->getStringFromFile("Shaders/regression_Magenta.frag");
    const std::pair<const char*, std::function<Node*()>> nodes[] = {
        {"Sprite", [] { return Sprite::create("Images/grossini.png"); }},
        {"LayerColor", [] { return LayerColor::create(Color4B::GREEN, 80, 60); }},
        {"ProgressTimer", [] {
            auto timer = ProgressTimer::create(Sprite::create("Images/grossini.png"));
            timer->setPercentage(70);
            return timer;
        }},
        {"SpriteBatchNode", [] {
            auto batch = SpriteBatchNode::create("Images/grossini.png", 4);
            batch->addChild(Sprite::createWithTexture(batch->getTexture()));
            return batch;
        }},
        {"Label", [] { return Label::createWithTTF("Agx", "fonts/arial.ttf", 60); }},
        {"system Label", [] { return Label::createWithSystemFont("Agx", "Arial", 60); }},
    };
    for (const auto& item : nodes)
    {
        auto node = item.second();
        node->setPosition(center());
        const bool isLayer = std::string(item.first) == "LayerColor";
        auto program = backend::Device::getInstance()->newProgram(isLayer ? positionColor_vert : positionTextureColor_vert, fragment);
        auto state = new backend::ProgramState(program);
        CC_SAFE_RELEASE(program);
        node->setProgramState(state);
        CC_SAFE_RELEASE(state);
        show(node);
        GoldenRunner::runFrames(1);
        const auto picture = takePicture();
        if (picture.isBlank())
            return std::string(item.first) + " is not drawn";
        for (size_t i = 0; i < picture.pixels.size(); i += 4)
            if (picture.pixels[i + 1])
                return std::string(item.first) + " does not use the program";
    }
    return "";
}

#if HAS_RENDER_THREAD
/** By how much a color channel may differ if the shader for different textures draws something instead of the usual one. */
int toleranceOfMerging()
{
#if defined(CC_USE_VULKAN) && CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    // Shaders for phones calculate colors with less precision, and the driver decides for every shader with how much. With
    // full precision in both there is no difference. The OpenGL ES of emulators always uses that.
    if (Renderer::getActiveRenderBackend() == RenderBackend::VULKAN)
        return 4; // Several layers lie on top of each other.
#endif
    return 0;
}

/**
 * Draws nodes with and without merging different textures and compares. That happens in a texture: in a window the shader
 * may also do part of the blending, which rounds once more. textIsBlendedExactly() is about that.
 */
std::string compareMerging(const std::function<Node*()>& create, ssize_t (&draws)[2], const std::string& name = {},
                           const Size* orthoSize = nullptr)
{
    auto director = Director::getInstance();
    auto renderer = director->getRenderer();
    const int tolerance = toleranceOfMerging();
    const auto size = orthoSize ? *orthoSize : director->getVisibleSize();
    Picture pictures[2];
    show(nullptr);
    for (int together = 0; together < 2; ++together)
    {
        renderer->setMultiTextureBatchingEnabled(together != 0);
        RefPtr<Node> root = create();
        RefPtr<RenderTexture> target = RenderTexture::create(static_cast<int>(size.width), static_cast<int>(size.height), backend::PixelFormat::RGBA8888, backend::PixelFormat::D24S8);
        if (!target)
        {
            renderer->setMultiTextureBatchingEnabled(true);
            return "could not create the comparison target";
        }
        if (orthoSize)
        {
            Mat4 projection;
            Mat4::createOrthographicOffCenter(0, size.width, 0, size.height, -1024, 1024, &projection);
            director->pushMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION, projection);
            target->setKeepMatrix(true);
        }
        const auto before = renderer->getDrawnBatches();
        target->beginWithClear(0.2f, 0.3f, 0.4f, 1, 1, 0);
        root->visit();
        target->end();
        if (orthoSize)
            director->popMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
        draws[together] = renderer->getDrawnBatches() - before;
        target->newImage([&](Image* image) {
            if (image)
            {
                auto& picture = pictures[together];
                picture.width = image->getWidth();
                picture.height = image->getHeight();
                picture.pixels = bytesOf(image);
            }
            CC_SAFE_RELEASE(image);
        });
        GoldenRunner::runFrames(1);
    }
    renderer->setMultiTextureBatchingEnabled(true);
    const auto& separate = pictures[0].pixels;
    const auto& merged = pictures[1].pixels;
    if (pictures[0].width != pictures[1].width || pictures[0].height != pictures[1].height)
        return "different target sizes";
    if (separate.empty() || separate.size() != merged.size() || separate.size() != size_t(pictures[0].width) * pictures[0].height * 4)
        return "incomplete RGBA readback";
    if (std::equal(separate.begin() + 4, separate.end(), separate.begin()))
        return "nothing was drawn";
    int different = 0, most = 0;
    for (size_t i = 0; i < separate.size(); ++i)
    {
        most = std::max(most, std::abs(separate[i] - merged[i]));
        different += i % 4 == 0 && memcmp(&separate[i], &merged[i], 4) != 0;
    }
    if (most <= tolerance)
        return "";
    if (!name.empty())
    {
        savePicture(pictures[0], name + "_separate");
        savePicture(pictures[1], name + "_merged");
    }
    const auto first = std::mismatch(separate.begin(), separate.end(), merged.begin()).first - separate.begin();
    return std::to_string(different) + " pixels differ by up to " + std::to_string(most)
        + ", first difference at pixel " + std::to_string(first / 4) + " channel " + "RGBA"[first % 4]
        + ": separate " + std::to_string(separate[first]) + ", merged " + std::to_string(merged[first]);
}

// Compare each glyph operation independently. An extra layer of text or a sprite can hide a wrong pixel.
std::string glyphsMergeExactly(const Size* orthoSize = nullptr)
{
    std::string problems;
    // A displaced shadow uses the same shader without overlapping the glyphs.
    enum class Style { PLAIN, OUTLINE, SHADOW, DETACHED };
    for (const auto style : {Style::PLAIN, Style::OUTLINE, Style::SHADOW, Style::DETACHED})
    {
        const char* kind = style == Style::PLAIN ? "plain" : style == Style::OUTLINE ? "outline" : style == Style::SHADOW ? "shadow" : "detached";
        for (const auto color : {Color4B::WHITE, Color4B(40, 200, 90, 128)})
        {
            auto name = std::string(kind) + (color == Color4B::WHITE ? "_white" : "_tinted");
            if (orthoSize)
                name += "_ortho_" + std::to_string(static_cast<int>(orthoSize->width)) + "x" + std::to_string(static_cast<int>(orthoSize->height));
            ssize_t draws[2] = {};
            const auto difference = compareMerging([&] {
                auto root = Node::create();
                for (int i = 0; i < 3; ++i)
                {
                    auto label = Label::createWithTTF("Abc 123", "fonts/arial.ttf", 14.0f + i * 6);
                    label->setAnchorPoint(Vec2::ZERO);
                    label->setPosition(10.0f, 10.0f + i * 50);
                    label->setTextColor(color);
                    if (style == Style::OUTLINE)
                        label->enableOutline(Color4B::RED, 2);
                    if (style == Style::SHADOW || style == Style::DETACHED)
                        label->enableShadow(Color4B::BLACK, Size(style == Style::SHADOW ? 2 : 150, -2));
                    root->addChild(label);
                }
                return root;
            }, draws, name, orthoSize);
            if (!difference.empty())
                problems += name + ": " + difference + "; ";
            if (draws[1] >= draws[0])
                problems += name + ": no merge, draws " + std::to_string(draws[0]) + " to " + std::to_string(draws[1]) + "; ";
        }
    }
    return problems;
}

std::string textIsDrawnWithImages()
{
    // Text in every variant between images, on top of each other, and at whole pixels, where no position is rounded.
    const auto create = [](unsigned int seed) {
        std::mt19937 random(seed);
        const auto below = [&random](int limit) { return static_cast<int>(random() % limit); };
        const char* files[] = {"Images/grossini.png", "Images/blocks9.png", "Images/r1.png", "Images/ball.png", "Images/close.png"};
        auto root = Node::create();
        for (int i = 0; i < 120; ++i)
        {
            Node* node = nullptr;
            if (below(2))
            {
                node = Sprite::create(files[below(5)]);
                node->setScale(0.5f);
                node->setColor(COLORS[below(4)]);
            }
            else
            {
                auto label = Label::createWithTTF(TEXTS[below(5)], "fonts/arial.ttf", 14.0f + below(3) * 6);
                label->setTextColor(Color4B(COLORS[below(4)]));
                if (below(3) == 0)
                    label->enableOutline(Color4B(COLORS[below(4)]), 1 + below(2));
                if (below(3) == 0)
                    label->enableShadow(Color4B::BLACK, Size(2, -2));
                if (below(4) == 0)
                    label->setColor(COLORS[below(4)]);
                if (below(4) == 0)
                    label->setOpacity(OPACITIES[below(3)]);
                node = label;
            }
            node->setAnchorPoint(Vec2::ZERO);
            node->setPosition(static_cast<float>(below(300)), static_cast<float>(below(200)));
            root->addChild(node);
        }
        return root;
    };
    for (unsigned int seed = 0; seed < 6; ++seed)
    {
        ssize_t draws[2] = {0};
        const auto difference = compareMerging([&] { return create(seed); }, draws, "textWithImages_" + std::to_string(seed));
        if (!difference.empty())
            return "seed " + std::to_string(seed) + ": " + difference;
        if (draws[1] >= draws[0])
            return "seed " + std::to_string(seed) + ": " + std::to_string(draws[1]) + " draws instead of " + std::to_string(draws[0]);
    }
    return "";
}

std::string textIsBlendedExactly()
{
    // White text on black shows how much of a pixel a letter covers. From that follows what any other color must look like.
    // A pixel is right if no other value is closer than the next one. This needs texels that are not mixed with their
    // neighbours: a picture holds whole numbers only, so it does not show how much a pixel in between is covered.
    const auto draw = [](const Color3B& background, const Color4B& color, bool together) {
        auto root = Node::create();
        root->addChild(LayerColor::create(Color4B(background)));
        const auto add = [&](Node* node, float x, float y) {
            node->setAnchorPoint(Vec2::ZERO);
            node->setPosition(x, y);
            root->addChild(node);
        };
        for (int i = 0; i < 6; ++i)
        {
            add(Sprite::create(i % 2 ? "Images/grossini.png" : "Images/r1.png"), 10 + i * 40.0f, 200); // to be drawn together with
            auto label = Label::createWithTTF("Blending @#&% 0123", "fonts/arial.ttf", 22);
            label->setTextColor(color);
            label->getFontAtlas()->setAliasTexParameters();
            add(label, 20, 20 + i * 28.0f);
        }
        Director::getInstance()->getRenderer()->setMultiTextureBatchingEnabled(together);
        show(root);
        GoldenRunner::runFrames(1);
        auto picture = takePicture();
        Director::getInstance()->getRenderer()->setMultiTextureBatchingEnabled(true);
        Label::createWithTTF("", "fonts/arial.ttf", 22)->getFontAtlas()->setAntiAliasTexParameters();
        return part(picture, Rect(0, 0, 400, 190), true);
    };
    std::string result, report;
    for (const bool together : {false, true})
    {
        const auto coverage = draw(Color3B(0, 0, 0), Color4B(255, 255, 255, 255), together);
        double largest = 0;
        int inexact = 0, edges = 0;
        const std::pair<Color3B, Color4B> colors[] = {{Color3B(200, 30, 90), Color4B(10, 240, 160, 255)}, {Color3B(17, 99, 251), Color4B(255, 128, 0, 255)}, {Color3B(255, 255, 255), Color4B(70, 70, 70, 255)}};
        for (const auto& color : colors)
        {
            const auto picture = draw(color.first, color.second, together);
            for (size_t i = 0; i < picture.pixels.size(); i += 4)
            {
                const double alpha = coverage.pixels[i] / 255.0;
                if (alpha == 0 || alpha == 1)
                    continue;
                const uint8_t background[] = {color.first.r, color.first.g, color.first.b}, text[] = {color.second.r, color.second.g, color.second.b};
                for (int channel = 0; channel < 3; ++channel)
                {
                    const double error = std::abs(picture.pixels[i + channel] - (text[channel] * alpha + background[channel] * (1 - alpha)));
                    largest = std::max(largest, error);
                    inexact += error > 0.5 + 1e-9;
                    ++edges;
                }
            }
        }
        if (edges == 0)
            return "there are no edges to check";
        report += StringUtils::format("%s: %d values, %d not the closest one, largest error %.3f\n", together ? "together" : "alone", edges, inexact, largest);
        if (largest >= 1)
            result += StringUtils::format("%s: an error of %.3f ", together ? "together" : "alone", largest);
    }
    FileUtils::getInstance()->writeStringToFile(report, GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/blending.txt");
    return result;
}

std::string drawCallsAreSaved()
{
    // Every image has a texture of its own, as if each came from another atlas. Text is blended in another way than images
    // whose color is multiplied with the alpha already. It must not keep them apart, however few of them there are.
    const auto createTexture = [](int index, bool isPremultiplied) {
        std::vector<unsigned char> pixels(16 * 16 * 4);
        for (size_t i = 0; i < pixels.size(); i += 4)
        {
            const int alpha = i / 4 % 16 < 4 ? 120 : 255;
            const int color[] = {index * 37 % 200 + 50, index * 71 % 200 + 50, index * 113 % 200 + 50};
            for (int channel = 0; channel < 3; ++channel)
                pixels[i + channel] = static_cast<unsigned char>(isPremultiplied ? color[channel] * alpha / 255 : color[channel]);
            pixels[i + 3] = static_cast<unsigned char>(alpha);
        }
        auto image = new Image();
        image->initWithRawData(pixels.data(), pixels.size(), 16, 16, 8, isPremultiplied);
        auto texture = new Texture2D();
        texture->initWithImage(image);
        texture->autorelease();
        image->release();
        return texture;
    };
    // P is an image whose color is multiplied with the alpha already, I is any other image, B is 500 images with the same
    // texture, and T is a text on top of the image before.
    const auto create = [&](const std::string& order) {
        auto root = Node::create();
        for (int i = 0; i < static_cast<int>(order.size()); ++i)
        {
            const bool isText = order[i] == 'T';
            Node* node = nullptr;
            if (isText)
            {
                node = Label::createWithTTF(std::to_string(i), "fonts/arial.ttf", 16);
            }
            else
            {
                auto texture = createTexture(i, order[i] != 'I');
                node = Sprite::createWithTexture(texture);
                for (int k = 1; order[i] == 'B' && k < 500; ++k)
                    node->addChild(Sprite::createWithTexture(texture));
            }
            const int place = isText ? i - 1 : i;
            node->setPosition(center() + Vec2(place % 8 * 30.0f - 90, place / 8 * 30.0f - 45));
            root->addChild(node);
        }
        return root;
    };
    const std::pair<std::string, ssize_t> arrangements[] = {
        {"PPPPPPPTPPPPPPPTPPPPPPPTPPPPPPPT", 4}, // as many textures at once as possible
        {"PPPPPPPPP", 2},
        {"PT", 1},
        {"PP", 1},
        {"IPI", 3},  // P and I are never drawn together
        {"PTIT", 2}, // but both with text
        {"BTPP", 2}, // so many vertices are not worth it, but they do not keep the others apart
    };
    auto renderer = Director::getInstance()->getRenderer();
    show(nullptr);
    const auto otherDraws = renderer->getDrawnBatches();
    for (const auto& arrangement : arrangements)
    {
        const auto name = arrangement.first + ": ";
        Picture pictures[2];
        ssize_t draws[2] = {0};
        for (int together = 0; together < 2; ++together)
        {
            renderer->setMultiTextureBatchingEnabled(together != 0);
            show(create(arrangement.first));
            draws[together] = renderer->getDrawnBatches() - otherDraws;
            pictures[together] = takePicture();
        }
        const auto separate = static_cast<ssize_t>(arrangement.first.size());
        if (draws[0] != separate)
            return name + std::to_string(draws[0]) + " draws instead of " + std::to_string(separate) + " without merging";
        if (draws[1] != arrangement.second)
            return name + std::to_string(draws[1]) + " draws instead of " + std::to_string(arrangement.second);
        const auto difference = compare(pictures[1], pictures[0], "drawCallsAreSaved", 1 + toleranceOfMerging());
        if (!difference.empty())
            return name + difference;
    }
    return "";
}

std::string gpuObjectsDoNotPileUp()
{
    // What changes in every frame needs a few objects that are used again and again, no matter who shows the frames.
    const auto countObjects = [] {
        std::map<std::string, int> counts;
#ifdef CC_USE_VULKAN
        counts = VKChecker::countObjects();
        counts.erase("Vulkan DescriptorSet"); // Another one is made when the GPU still uses the free ones.
#endif
#ifndef CC_USE_METAL
        if (Renderer::getActiveRenderBackend() == RenderBackend::OPENGL)
        {
            backend::Device::getInstance()->scheduler().runOnExecutor([&counts] {
                for (GLuint name = 1; name < 20000; ++name)
                {
                    counts["buffers"] += glIsBuffer(name) ? 1 : 0;
                    counts["textures"] += glIsTexture(name) ? 1 : 0;
                    counts["framebuffers"] += glIsFramebuffer(name) ? 1 : 0;
                }
            });
        }
#endif
        return counts;
    };

    auto root = Node::create();
    auto streak = MotionStreak::create(1, 1, 20, Color3B::WHITE, "Images/streak.png");
    streak->runAction(RepeatForever::create(Sequence::create(MoveTo::create(0.5f, center() + Vec2(150, 80)), MoveTo::create(0.5f, center() - Vec2(150, 80)), nullptr)));
    root->addChild(streak);
    auto fire = ParticleFire::create();
    fire->setPosition(center());
    root->addChild(fire);
    auto label = Label::createWithTTF("", "fonts/arial.ttf", 20);
    label->setPosition(center() + Vec2(0, 100));
    int frame = 0;
    label->schedule([label, &frame](float) { label->setString(std::to_string(++frame)); }, "count");
    root->addChild(label);
    show(root);

    const int frames = 130; // Until what is not needed any more has been freed.
    const int fluctuation = 10; // A frame that takes longer than others can need one more. A leak has at least one in every frame.
    GoldenRunner::runFrames(frames);
    const auto before = countObjects();
    GoldenRunner::runFrames(frames);
    auto after = countObjects();
    show(nullptr);
#ifndef CC_USE_METAL
    if (Renderer::getActiveRenderBackend() == RenderBackend::OPENGL && !after["buffers"])
        return "the driver has other names for its buffers, they cannot be counted";
#endif
    for (const auto& item : after)
    {
        const auto old = before.find(item.first);
        const int growth = item.second - (old == before.end() ? 0 : old->second);
        if (growth > fluctuation)
            return std::to_string(growth) + " more " + item.first + " after " + std::to_string(frames) + " frames";
    }
    return "";
}

#ifndef CC_USE_METAL
std::string vertexArraysAreReused()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32 || CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    // A model has an index buffer for every part, and all of them share the vertices. Nothing may be created again and again.
    static decltype(glGenVertexArrays) original;
    static std::atomic<int> created;
    if (Renderer::getActiveRenderBackend() != RenderBackend::OPENGL || !glGenVertexArrays)
        return "";
    auto root = Node::create();
    for (int i = 0; i < 2; ++i)
    {
        auto sprite = Sprite3D::create("Sprite3DTest/ReskinGirl.c3b");
        if (sprite->getMeshCount() < 6)
            return "the model has only " + std::to_string(sprite->getMeshCount()) + " parts";
        sprite->setPosition(center() + Vec2(i * 80.0f - 40, -60));
        root->addChild(sprite);
        auto image = Sprite::create("Images/grossini.png"); // so that something else is bound in between
        image->setPosition(center() + Vec2(i * 80.0f - 40, 100));
        root->addChild(image);
    }
    show(root);
    // If the default vertex array happened to have the vertices of the model, the parts would be drawn with that one.
    auto& scheduler = backend::Device::getInstance()->scheduler();
    scheduler.runOnExecutor([&] { scheduler.executor().forgetState(); });
    GoldenRunner::runFrames(20);
    scheduler.runOnExecutor([] {
        original = glGenVertexArrays;
        created = 0;
        glGenVertexArrays = [](GLsizei count, GLuint* arrays) {
            created += count;
            original(count, arrays);
        };
    });
    GoldenRunner::runFrames(10);
    scheduler.runOnExecutor([] { glGenVertexArrays = original; });
    if (created)
        return std::to_string(created) + " vertex arrays were created in 10 frames";
#endif
    return "";
}
#endif

std::string readbacksAreAnsweredBeforeTheBackground()
{
    show(nullptr);
    int answers = 0;
    renderedTexture()->newImageAsync([&](Image* image) {
        answers += image != nullptr;
        CC_SAFE_RELEASE(image);
    });
    auto renderer = Director::getInstance()->getRenderer();
    renderer->prepareForBackground();
    if (answers != 1)
        return std::to_string(answers) + " answers instead of one";
    renderer->returnToForeground();
    GoldenRunner::runFrames(2);
    return answers == 1 ? "" : "answered twice";
}

std::string nodesCanBeCreatedInTheBackground()
{
    // A program is asked for its parameters although nothing can be executed.
    static int variant = 0;
    const auto create = [](const std::string& fragment) {
        auto sprite = Sprite::create("Images/grossini.png");
        sprite->setPosition(center());
        auto program = backend::Device::getInstance()->newProgram(positionTextureColor_vert, fragment);
        auto state = new backend::ProgramState(program);
        const Vec4 color(0.25f, 0.5f, 1, 1);
        state->setUniform(state->getUniformLocation("u_tint"), &color, sizeof(color));
        CC_SAFE_RELEASE(program);
        sprite->setProgramState(state);
        CC_SAFE_RELEASE(state);
        return sprite;
    };
    const auto source = [] { return "// " + std::to_string(++variant) + "\n" + FileUtils::getInstance()->getStringFromFile("Shaders/regression_Tint.frag"); };
    show(create(source()));
    const auto expected = takePicture();
    show(nullptr);
    auto& scheduler = backend::Device::getInstance()->scheduler();
    scheduler.suspend();
    auto sprite = create(source());
    RefPtr<Node> keeper = sprite;
    scheduler.resume();
    show(sprite);
    if (expected.isBlank())
        return "nothing was drawn";
    return compare(takePicture(), expected, "nodesCanBeCreatedInTheBackground");
}

std::string resourcesCanBeReleasedAnywhere()
{
    show(showcase());
    GoldenRunner::runFrames(2);
    const auto expected = takePicture();
    auto device = backend::Device::getInstance();
    for (int round = 0; round < 20; ++round)
    {
        std::vector<Ref*> resources;
        for (int i = 0; i < 20; ++i)
        {
            auto texture = new Texture2D();
            std::vector<unsigned char> pixels(16 * 16 * 4, static_cast<unsigned char>(i));
            texture->initWithData(pixels.data(), pixels.size(), backend::PixelFormat::RGBA8888, 16, 16, Size(16, 16));
            resources.push_back(texture->getBackendTexture());
            resources.back()->retain();
            texture->release();
            auto buffer = device->newBuffer(64, backend::BufferType::VERTEX, backend::BufferUsage::DYNAMIC);
            buffer->updateData(pixels.data(), 64);
            resources.push_back(buffer);
        }
        // The last reference of what an asynchronous task holds goes away on its thread.
        std::thread thread([&resources] {
            for (auto resource : resources)
                resource->release();
        });
        Sprite::create("Images/grossini.png"); // creating goes on meanwhile
        GoldenRunner::runFrames(1);
        thread.join();
    }
    GoldenRunner::runFrames(2);
    return compare(takePicture(), expected, "resourcesCanBeReleasedAnywhere");
}
#endif

#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
std::string mipmapsReturnAfterContextLoss()
{
    auto root = Node::create();
    auto texture = Director::getInstance()->getTextureCache()->addImage("Images/texture1024x1024.png");
    texture->generateMipmap();
    Texture2D::TexParams params(backend::SamplerFilter::LINEAR, backend::SamplerFilter::LINEAR_MIPMAP_LINEAR, backend::SamplerAddressMode::CLAMP_TO_EDGE, backend::SamplerAddressMode::CLAMP_TO_EDGE);
    texture->setTexParameters(params);
    auto sprite = Sprite::createWithTexture(texture);
    sprite->setScale(0.07f);
    sprite->setPosition(center());
    root->addChild(sprite);
    show(root);
    const auto before = takePicture();
    std::string difference;
    for (int i = 0; i < 2 && difference.empty(); ++i)
    {
        RenderRegression::loseContext();
        GoldenRunner::runFrames(3);
        difference = compare(takePicture(), before, "mipmapsReturnAfterContextLoss");
    }
    show(nullptr);
    Director::getInstance()->getTextureCache()->removeTexture(texture);
    return before.isBlank() ? "nothing was drawn" : difference;
}

std::string glyphsReturnToTheirPlaces()
{
    // Full pages are drawn again, and the labels are not laid out again.
    FontAtlasCache::purgeCachedData();
    auto root = Node::create();
    auto filler = bigLabel(PAGE_FILLER);
    root->addChild(filler);
    auto label = bigLabel("AB258");
    root->addChild(label);
    auto outlined = Label::createWithTTF("Outline", "fonts/arial.ttf", 40);
    outlined->enableOutline(Color4B::BLUE, 3);
    outlined->setPosition(center());
    root->addChild(outlined);
    TTFConfig config("fonts/arial.ttf", 40, GlyphCollection::DYNAMIC, nullptr, true);
    auto distanceField = Label::createWithTTF(config, "Distance");
    distanceField->setPosition(center() + Vec2(0, 60));
    root->addChild(distanceField);
    show(root);
    GoldenRunner::runFrames(1);
    const auto before = takePicture();
    for (int i = 0; i < 2; ++i)
    {
        RenderRegression::loseContext();
        GoldenRunner::runFrames(3);
        auto difference = compare(takePicture(), before, "glyphsReturnToTheirPlaces");
        if (!difference.empty())
            return difference;
    }
    outlined->setString("Outline and new letters");
    filler->setString("AB");
    GoldenRunner::runFrames(1);
    return before.isBlank() ? "nothing was drawn" : "";
}
#endif

std::string lifetimeStress()
{
    std::mt19937 random(7);
    auto scene = show(nullptr);
    auto cache = Director::getInstance()->getTextureCache();
    for (int frame = 0; frame < 300; ++frame)
    {
        for (int i = 0; i < 6; ++i)
        {
            Node* node = nullptr;
            switch (random() % 6)
            {
                case 0: node = Sprite::create("Images/grossini.png"); break;
                case 1: node = Label::createWithTTF(std::to_string(random() % 1000), "fonts/arial.ttf", 16.0f + random() % 3 * 10); break;
                case 2: node = layout(random() % 2 ? Layout::ClippingType::SCISSOR : Layout::ClippingType::STENCIL); break;
                case 3: node = renderedTexture(); break;
                case 4: node = ParticleFire::create(); break;
                default: node = Sprite3D::create("Sprite3DTest/boss1.obj"); break;
            }
            node->setPosition(random() % 480, random() % 320);
            scene->addChild(node);
        }
        while (scene->getChildrenCount() > 40)
            scene->removeChild(scene->getChildren().at(1 + random() % (scene->getChildrenCount() - 1)));
        if (random() % 20 == 0)
            cache->removeUnusedTextures();
        if (random() % 40 == 0)
            FontAtlasCache::purgeCachedData();
        GoldenRunner::runFrames(1);
    }
    auto sprite = Sprite::create("Images/grossini.png");
    sprite->setPosition(center());
    show(sprite);
    return takePicture().isBlank() ? "nothing is drawn after the stress" : "";
}

/** Sprites in every state that decides whether they are drawn together with their neighbours. */
Node* mixedSprites(unsigned int seed, bool hasText = true)
{
    const char* files[] = {"Images/grossini.png", "Images/blocks9.png", "Images/r1.png", "Images/b1.png", "Images/r2.png", "Images/b2.png",
        "Images/ball.png", "Images/close.png", "Images/fire.png", "Images/grossinis_sister1.png", "Images/grossinis_sister2.png", "Images/snow.png"};
    std::mt19937 random(seed);
    const auto below = [&random](int limit) { return static_cast<int>(random() % limit); };
    const auto size = Director::getInstance()->getVisibleSize();
    const int textures = seed % 3 == 0 ? 2 : seed % 3 == 1 ? 8 : 12;
    auto root = Node::create();
    for (int i = 0; i < 400; ++i)
    {
        Node* node = nullptr;
        const int kind = below(60);
        if (kind == 0 && hasText)
        {
            node = Label::createWithTTF("label", "fonts/arial.ttf", 18);
        }
        else if (kind == 1)
        {
            node = DrawNode::create();
            static_cast<DrawNode*>(node)->drawDot(Vec2::ZERO, 12, Color4F::MAGENTA);
        }
        else
        {
            auto sprite = Sprite::create(files[below(textures)]);
            if (kind == 2)
                sprite->setBlendFunc(BlendFunc::ADDITIVE);
            else if (kind == 3)
            {
                auto programState = new backend::ProgramState(backend::Program::getBuiltinProgram(backend::ProgramType::GRAY_SCALE));
                sprite->setProgramState(programState);
                programState->release();
            }
            else if (kind == 4)
                sprite->setCenterRectNormalized(Rect(0.3f, 0.3f, 0.4f, 0.4f));
            else if (kind == 5)
                sprite->setGlobalZOrder(1);
            else if (kind == 6)
                sprite->getTexture()->setAliasTexParameters();
            if (kind == 4)
                sprite->setContentSize(Size(120, 70));
            node = sprite;
        }
        node->setPosition(static_cast<float>(random() % 1000) * size.width / 1000, static_cast<float>(random() % 1000) * size.height / 1000);
        node->setScale(0.2f + below(8) * 0.1f, 0.2f + below(8) * 0.1f);
        node->setRotation(static_cast<float>(below(360)));
        node->setColor(COLORS[below(4)]);
        node->setOpacity(OPACITIES[below(3)]);
        if (below(10) == 0)
            node->setRotation3D(Vec3(static_cast<float>(below(50)), static_cast<float>(below(50)), 0));
        root->addChild(node);
    }
    return root;
}

#if HAS_RENDER_THREAD
std::string differentTexturesAreDrawnTogether()
{
    for (unsigned int seed = 0; seed < 9; ++seed)
    {
        ssize_t draws[2] = {0};
        const auto difference = compareMerging([seed] { return mixedSprites(seed, false); }, draws);
        if (!difference.empty())
            return "seed " + std::to_string(seed) + ": " + difference;
        if (draws[1] * 10 > draws[0] * 7)
            return "seed " + std::to_string(seed) + ": " + std::to_string(draws[1]) + " draws instead of " + std::to_string(draws[0]);
    }
    // Some of them do not smooth their texels any more.
    show(nullptr);
    Director::getInstance()->getTextureCache()->removeAllTextures();
    return "";
}

std::string mergedTexturesAreReleased()
{
    // Drawing a texture together with others must not keep it from being released.
    auto root = Node::create();
    std::vector<Texture2D*> textures;
    for (int i = 0; i < 24; ++i)
    {
        unsigned char pixels[4 * 4 * 4];
        std::fill(std::begin(pixels), std::end(pixels), static_cast<unsigned char>(i * 10 + 10));
        auto texture = new Texture2D();
        texture->initWithData(pixels, sizeof(pixels), backend::PixelFormat::RGBA8888, 4, 4, Size(4, 4));
        textures.push_back(texture);
        auto sprite = Sprite::createWithTexture(texture);
        sprite->setPosition(20.0f + i * 15, 100.0f);
        root->addChild(sprite);
    }
    show(root);
    GoldenRunner::runFrames(2);
    show(nullptr);
    GoldenRunner::runFrames(2);
    std::string result;
    for (auto texture : textures)
    {
        auto backendTexture = texture->getBackendTexture();
        backendTexture->retain();
        if (texture->getReferenceCount() != 1)
            result = "a texture still has " + std::to_string(texture->getReferenceCount()) + " references";
        texture->release();
        if (backendTexture->getReferenceCount() != 1)
            result = "a released texture still has " + std::to_string(backendTexture->getReferenceCount()) + " references";
        backendTexture->release();
    }
    return result;
}
#endif

std::string spritesDoNotShareWhatIsTheirs()
{
    // Plain sprites are drawn with one program state for all of them. Asking for it must give each its own.
    auto root = Node::create();
    std::vector<Sprite*> sprites;
    for (int i = 0; i < 3; ++i)
    {
        // The second one is not in a batch with the others, which would be drawn with the state of the last one.
        sprites.push_back(Sprite::create(i == 1 ? "Images/r1.png" : "Images/grossini.png"));
        sprites.back()->setPosition(center() + Vec2(i * 90.0f - 90, 0));
        root->addChild(sprites.back());
    }
    auto scene = show(root);
    GoldenRunner::runFrames(1);
    const auto before = takePicture();
    auto first = sprites[0]->getProgramState(), second = sprites[1]->getProgramState();
    if (!first || !second || first == second)
        return "two sprites have the same program state";
    GoldenRunner::runFrames(2);
    auto difference = compare(takePicture(), before, "spritesDoNotShareWhatIsTheirs");
    if (!difference.empty())
        return difference + " after asking for the program states";

    // The second one gets another texture behind the back of the sprite, the others stay as they are.
    auto other = Director::getInstance()->getTextureCache()->addImage("Images/blocks9.png");
    second->setTexture(second->getUniformLocation("u_texture"), 0, other->getBackendTexture());
    GoldenRunner::runFrames(1);
    const auto after = takePicture();
    if (after == before)
        return "a change of the program state has no effect";
    sprites[1]->setVisible(false);
    GoldenRunner::runFrames(1);
    const auto withoutSecond = takePicture();
    second->setTexture(second->getUniformLocation("u_texture"), 0, sprites[1]->getTexture()->getBackendTexture());
    GoldenRunner::runFrames(1);
    if (!(takePicture() == withoutSecond))
        return "a change of one program state shows in another sprite";
    sprites[1]->setVisible(true);
    GoldenRunner::runFrames(1);
    difference = compare(takePicture(), before, "spritesDoNotShareWhatIsTheirs_restored");

    // The same texture with two projections in one frame.
    auto target = RenderTexture::create(200, 120);
    scene->addChild(target);
    target->setPosition(center() + Vec2(0, -100));
    RefPtr<Sprite> inside = Sprite::create("Images/grossini.png"); // It is not in the scene, so nothing else keeps it.
    inside->setPosition(100, 60);
    const auto draw = [&] {
        target->beginWithClear(0, 0, 0, 0);
        inside->visit();
        target->end();
    };
    draw();
    GoldenRunner::runFrames(1);
    draw();
    GoldenRunner::runFrames(1);
    if (takePicture().at(sprites[0]->getPosition()) != before.at(sprites[0]->getPosition()))
        return "a sprite moved while another one with its texture was drawn into a texture";
    return difference;
}

std::string shapesCanBeAddedLater()
{
    // Only what is new is uploaded, so shapes of earlier frames must stay, also when the buffer grows or starts over.
    const auto draw = [](DrawNode* node, int from, int to) {
        for (int i = from; i < to; ++i)
        {
            const auto at = Vec2(20.0f + i % 40 * 10, 40.0f + i / 40 * 12);
            node->drawSegment(at, at + Vec2(7, 5), 1, Color4F(i % 3 * 0.5f, i % 5 * 0.25f, 1, 1));
            node->drawLine(at, at + Vec2(3, 9), Color4F::GREEN);
            node->drawPoint(at + Vec2(5, 0), 3, Color4F::RED);
        }
    };
    const std::vector<std::vector<int>> plans = {{1, 2, 3}, {5, 20, 21, 400, 401}, {300, 0, 4, 5, 60}, {40, 0, 40, 41}, {10, 0, 500, 0, 3, 200}};
    for (size_t i = 0; i < plans.size(); ++i)
    {
        auto node = DrawNode::create();
        show(node);
        int drawn = 0;
        for (int count : plans[i])
        {
            if (count == 0)
            {
                node->clear();
                drawn = 0;
            }
            else
            {
                draw(node, drawn, count);
                drawn = count;
            }
            GoldenRunner::runFrames(1);
        }
        const auto actual = takePicture();
        auto fresh = DrawNode::create();
        draw(fresh, 0, drawn);
        show(fresh);
        const auto difference = compare(actual, takePicture(), "shapesCanBeAddedLater" + std::to_string(i));
        if (!difference.empty())
            return "plan " + std::to_string(i) + ": " + difference;
        if (actual.isBlank())
            return "nothing was drawn";
    }
    return "";
}

/** Draws two squares with buffers that are replaced in different ways while it is shown. */
class ChangingBuffers : public Node
{
public:
    enum class Change
    {
        NOTHING,
        NEW_INDICES,
        NEW_VERTICES,
        NEW_BOTH,
        OTHER_CONTENT
    };

    static ChangingBuffers* create(Change change)
    {
        auto node = new ChangingBuffers();
        node->_change = change;
        node->initBuffers();
        node->autorelease();
        return node;
    }
    ~ChangingBuffers() override
    {
        for (auto& command : _commands)
            CC_SAFE_RELEASE(command.getPipelineDescriptor().programState);
    }
    void draw(Renderer* renderer, const Mat4& transform, uint32_t flags) override
    {
        const Mat4 mvp = Director::getInstance()->getMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION) * transform;
        for (int i = 0; i < 2; ++i)
        {
            auto& command = _commands[i];
            if (_change == Change::NEW_VERTICES || _change == Change::NEW_BOTH)
                createVertices(i);
            if (_change == Change::NEW_INDICES || _change == Change::NEW_BOTH)
                createIndices(i);
            if (_change == Change::OTHER_CONTENT)
            {
                updateVertices(i);
                updateIndices(i);
            }
            auto programState = command.getPipelineDescriptor().programState;
            programState->setUniform(programState->getUniformLocation("u_MVPMatrix"), mvp.m, sizeof(mvp.m));
            command.init(_globalZOrder, BlendFunc::DISABLE);
            renderer->addCommand(&command);
        }
    }

private:
    struct Vertex
    {
        Vec3 position;
        Color4B color;
    };

    void initBuffers()
    {
        for (int i = 0; i < 2; ++i)
        {
            auto programState = new backend::ProgramState(backend::Program::getBuiltinProgram(backend::ProgramType::POSITION_COLOR));
            auto layout = programState->getVertexLayout();
            layout->setAttribute("a_position", programState->getAttributeLocation("a_position"), backend::VertexFormat::FLOAT3, 0, false);
            layout->setAttribute("a_color", programState->getAttributeLocation("a_color"), backend::VertexFormat::UBYTE4, sizeof(Vec3), true);
            layout->setLayout(sizeof(Vertex));
            _commands[i].getPipelineDescriptor().programState = programState;
            _commands[i].setDrawType(CustomCommand::DrawType::ELEMENT);
            _commands[i].setPrimitiveType(CustomCommand::PrimitiveType::TRIANGLE);
            createVertices(i);
            createIndices(i);
        }
    }
    void createVertices(int i)
    {
        _commands[i].createVertexBuffer(sizeof(Vertex), 4, CustomCommand::BufferUsage::STATIC);
        updateVertices(i);
    }
    void createIndices(int i)
    {
        _commands[i].createIndexBuffer(CustomCommand::IndexFormat::U_SHORT, 6, CustomCommand::BufferUsage::STATIC);
        updateIndices(i);
    }
    void updateVertices(int i)
    {
        const float x = i * 150.0f, size = 90.0f;
        const Color4B color = i ? Color4B::GREEN : Color4B::RED;
        Vertex vertices[] = {{Vec3(x, 0, 0), color}, {Vec3(x + size, 0, 0), color}, {Vec3(x, size, 0), color}, {Vec3(x + size, size, 0), color}};
        _commands[i].updateVertexBuffer(vertices, sizeof(vertices));
    }
    void updateIndices(int i)
    {
        unsigned short indices[] = {0, 1, 2, 2, 1, 3};
        _commands[i].updateIndexBuffer(indices, sizeof(indices));
        _commands[i].setIndexDrawInfo(0, 6);
    }

    Change _change = Change::NOTHING;
    CustomCommand _commands[2];
};

/** Does something when it is drawn, which is between what the cameras before and after it render. */
class DrawCallback : public Node
{
public:
    static DrawCallback* create(const std::function<void()>& callback)
    {
        auto node = new DrawCallback();
        node->_callback = callback;
        node->init();
        node->autorelease();
        return node;
    }
    void draw(Renderer*, const Mat4&, uint32_t) override { _callback(); }

private:
    std::function<void()> _callback;
};

/** Draws one CustomCommand with a program of its own. */
class CustomShape : public Node
{
public:
    static CustomShape* create(const std::string& vertexFile, const std::string& fragmentFile)
    {
        auto files = FileUtils::getInstance();
        return createWithSource(files->getStringFromFile("Shaders/" + vertexFile), files->getStringFromFile("Shaders/" + fragmentFile));
    }
    static CustomShape* createWithSource(const std::string& vertex, const std::string& fragment)
    {
        auto node = new CustomShape();
        node->init();
        node->autorelease();
        auto program = backend::Device::getInstance()->newProgram(vertex, fragment);
        node->state.weakAssign(new backend::ProgramState(program));
        CC_SAFE_RELEASE(program);
        node->command.getPipelineDescriptor().programState = node->state;
        return node;
    }
    template <typename T>
    void set(const char* name, const T& value)
    {
        state->setUniform(state->getUniformLocation(name), &value, sizeof(value));
    }
    void draw(Renderer* renderer, const Mat4& transform, uint32_t) override
    {
        const Mat4 mvp = Director::getInstance()->getMatrix(MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION) * transform;
        state->setUniform(state->getUniformLocation("u_MVPMatrix"), mvp.m, sizeof(mvp.m));
        command.init(_globalZOrder, BlendFunc::DISABLE);
        renderer->addCommand(&command);
    }

    CustomCommand command;
    RefPtr<backend::ProgramState> state;
};

/** Compares a color with the expected one. Coordinates that are interpolated are not exact. */
std::string checkColor(const Picture& picture, const Vec2& position, const Color3B& expected, const std::string& what, int tolerance = 0)
{
    const auto color = picture.at(position);
    if (std::abs(color.r - expected.r) <= tolerance && std::abs(color.g - expected.g) <= tolerance && std::abs(color.b - expected.b) <= tolerance)
        return "";
    return what + ": " + StringUtils::format("%d,%d,%d instead of %d,%d,%d", color.r, color.g, color.b, expected.r, expected.g, expected.b);
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
/** The context has the newest version of OpenGL ES the device can give. Everything else has to know the version it really has. */
std::string contextIsTheNewest()
{
    // What is asked for: from new to old, and only one major version if the app wants that.
    for (const int wanted : {0, 2, 3})
    {
        int last = 100, count = 0;
        for (;; ++count)
        {
            const auto attributes = WindowSurface::getContextAttributes(wanted, count);
            if (attributes.empty())
                break;
            if (attributes.size() % 2 != 1 || attributes.back() != EGL_NONE || attributes[0] != EGL_CONTEXT_CLIENT_VERSION)
                return "the attributes are not valid";
            const int version = attributes[1] * 10 + (attributes.size() > 3 ? attributes[3] : 0);
            if (version >= last || (wanted && attributes[1] != wanted))
                return StringUtils::format("version %d is asked for after %d, the app wants %d", version, last, wanted);
            last = version;
        }
        if (!count || (wanted != 3 && last != 20) || (wanted == 3 && last != 30))
            return StringUtils::format("the last version is %d, the app wants %d", last, wanted);
    }

    // What the driver gives, tried without the engine. A thread that has no context must not disturb the others.
    int newest = 0, temporary = 0;
    std::thread([&] {
        const auto read = [] {
            int major = 0, minor = 0;
            const auto text = reinterpret_cast<const char*>(glGetString(GL_VERSION));
            return text && std::sscanf(text, "OpenGL ES %d.%d", &major, &minor) == 2 ? major * 10 + minor : 0;
        };
        const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        const EGLint configAttributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
        const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        eglChooseConfig(display, configAttributes, &config, 1, &count);
        const auto surface = eglCreatePbufferSurface(display, config, size);
        for (const auto& version : {std::make_pair(2, 0), std::make_pair(3, 0), std::make_pair(3, 1), std::make_pair(3, 2)})
        {
            const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, version.first, version.second ? 0x30FB : EGL_NONE, version.second, EGL_NONE}; // the minor version
            const auto context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
            if (context == EGL_NO_CONTEXT)
                continue;
            eglMakeCurrent(display, surface, surface, context);
            newest = std::max(newest, read());
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(display, context);
        }
        eglDestroySurface(display, surface);
        WindowSurface::runWithTemporaryContext([&] { temporary = read(); });
        eglReleaseThread();
    }).join();

    const auto configuration = Configuration::getInstance();
    const int used = configuration->getGLESVersion();
    if (configuration->getValue("gles_version").asInt() != used)
        return "getValue and getGLESVersion have different answers";
    if (temporary != newest)
        return StringUtils::format("a temporary context has version %d, the device can do %d", temporary, newest);
    const bool usesOpenGL = std::strstr(backend::Device::getInstance()->getDeviceInfo()->getVersion(), "OpenGL ES");
    if (used != (usesOpenGL ? newest : 0))
        return StringUtils::format("the engine uses version %d, the device can do %d", used, newest);
    return "";
}
#endif

#if HAS_RENDER_THREAD
/** Whether the system gets performance hints is up to the game: off by default, can be changed at any time, and the picture is the same. */
std::string performanceHintCanBeSwitched()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    const bool canBeSupported = android_get_device_api_level() >= 33;
#else
    const bool canBeSupported = false;
#endif
    const auto director = Director::getInstance();
    const auto renderer = director->getRenderer();
    const bool wasEnabled = renderer->isPerformanceHintEnabled();
    if (wasEnabled != (GoldenRunner::option("CC_GOLDEN_HINT", "0") == "1"))
        return "it is not off by default";

    const float interval = director->getAnimationInterval();
    show(LayerColor::create(Color4B(40, 200, 90, 255)));
    std::string problem;
    for (int i = 0; i < 20 && problem.empty(); ++i)
    {
        const bool enabled = i % 2 == 0;
        const bool isDone = renderer->setPerformanceHintEnabled(enabled);
        if (isDone != (renderer->isPerformanceHintEnabled() == enabled))
            problem = "the result is not what happened";
        else if (enabled ? isDone && !canBeSupported : !isDone)
            problem = enabled ? "a system that cannot do it accepts it" : "it cannot be switched off";
        director->setAnimationInterval(i % 3 ? interval : 1.0f / 30);
        GoldenRunner::runFrames(3);
        if (problem.empty())
            problem = checkColor(takePicture(), center(), Color3B(40, 200, 90), "the picture");
    }
    director->setAnimationInterval(interval);
    renderer->setPerformanceHintEnabled(wasEnabled);
    return problem;
}
#endif

/** All shaders of the engine have the precision it was built with. Otherwise the same image has other colors, depending on what draws it. */
std::string engineShadersHaveOnePrecision()
{
    const auto last = static_cast<int>(backend::ProgramType::CUSTOM_PROGRAM);
    for (int i = 0; i < last; ++i)
    {
        const auto type = static_cast<backend::ProgramType>(i);
        const auto program = backend::Program::getBuiltinProgram(type);
        if (!program)
            return StringUtils::format("the engine has no program %d", i);
        // The distances of this one always need highp.
        const bool needsHighp = type == backend::ProgramType::LAYER_RADIA_GRADIENT;
        if (program->getFragmentShader().find(needsHighp ? "precision highp float;" : CC_FRAGMENT_PRECISION) == std::string::npos)
            return StringUtils::format("program %d has another precision than %s", i, needsHighp ? "highp" : CC_SHADER_PRECISION);
    }
    return "";
}

/** If a shader asks for highp, its colors do not lose precision before they become pixels, whatever the backend is. */
std::string highpReachesTheScreen()
{
    const int version = Configuration::getInstance()->getGLESVersion();
    if (version && version < 30)
        return ""; // It has no highp output.
    // Values just above the middle between two colors, so the higher one is right. From 0.5 to 1, mediump only has multiples of 1 / 2048, and phones
    // take the next lower one for a mediump output. Those are chosen for which that is below the middle, so the lower color appears.
    // The nearest multiple has to be above the middle: some GPUs round every output to it, which nothing in a shader can change.
    const double ABOVE = 0.07, BELOW = 0.01;
    std::vector<int> colors;
    for (int color = 128; color < 255 && colors.size() < 12; ++color)
    {
        const double steps = (color + 0.5 + ABOVE) / 255 * 2048;
        if (std::floor(steps) / 2048 * 255 < color + 0.5 - BELOW && std::round(steps) > std::floor(steps))
            colors.push_back(color);
    }
    if (colors.empty())
        return "no value shows the difference";
    const auto positionOf = [&colors](std::size_t i) { return center() + Vec2((i - colors.size() / 2.0f) * 25, -10); };

    // The second shader is not valid in the language the first one needs on a phone. It has to work anyway, but may be rounded.
    for (const auto& item : {std::make_pair("regression_Highp.frag", 0), std::make_pair("regression_Reserved.frag", 1)})
    {
        auto program = backend::Device::getInstance()->newProgram(positionColor_vert, FileUtils::getInstance()->getStringFromFile(std::string("Shaders/") + item.first));
        auto row = Node::create();
        for (std::size_t i = 0; i < colors.size(); ++i)
        {
            auto layer = LayerColor::create(Color4B::WHITE, 20, 20);
            layer->setPosition(positionOf(i));
            auto state = new backend::ProgramState(program);
            const float value = static_cast<float>((colors[i] + 0.5 + ABOVE) / 255);
            const Vec4 tint(value, value, value, 1);
            state->setUniform(state->getUniformLocation("u_tint"), &tint, sizeof(tint));
            layer->setProgramState(state);
            state->release();
            row->addChild(layer);
        }
        CC_SAFE_RELEASE(program);
        show(row);
        const auto picture = takePicture();
        for (std::size_t i = 0; i < colors.size(); ++i)
        {
            const auto expected = static_cast<uint8_t>(colors[i] + 1);
            const auto problem = checkColor(picture, positionOf(i) + Vec2(10, 10), Color3B(expected, expected, expected), item.first, item.second);
            if (!problem.empty())
                return problem;
        }
    }
    return "";
}

std::string pointsHaveCoordinates()
{
    // gl_PointCoord starts at the top and gl_FragCoord at the bottom, in the window as well as in a texture.
    const float SIZE = 64, OFFSET = 20;
    const auto createPoint = [&](float middle) {
        auto point = CustomShape::create("regression_Point.vert", "regression_Point.frag");
        auto layout = point->state->getVertexLayout();
        layout->setAttribute("a_position", point->state->getAttributeLocation("a_position"), backend::VertexFormat::FLOAT3, 0, false);
        layout->setLayout(sizeof(Vec3));
        point->command.setDrawType(CustomCommand::DrawType::ARRAY);
        point->command.setPrimitiveType(CustomCommand::PrimitiveType::POINT);
        point->command.createVertexBuffer(sizeof(Vec3), 1, CustomCommand::BufferUsage::STATIC);
        Vec3 position;
        point->command.updateVertexBuffer(&position, sizeof(position));
        point->command.setVertexDrawInfo(0, 1);
        point->set("u_pointSize", SIZE);
        point->set("u_middle", middle);
        return point;
    };
    const auto view = Director::getInstance()->getOpenGLView();
    const float scale = view->getScaleX();
    const auto check = [&](const std::string& where) {
        const auto picture = takePicture();
        std::string problem;
        for (const float x : {-OFFSET, OFFSET})
        {
            for (const float y : {-OFFSET, OFFSET})
            {
                const auto position = center() + Vec2(x, y) / scale;
                const Color3B expected(static_cast<uint8_t>((0.5f + x / SIZE) * 255), static_cast<uint8_t>((0.5f - y / SIZE) * 255), y > 0 ? 255 : 0);
                const auto found = checkColor(picture, position, expected, StringUtils::format("%s at %.0f,%.0f", where.c_str(), x, y), 8);
                problem += (problem.empty() || found.empty() ? "" : "; ") + found;
            }
        }
        return problem;
    };

    auto point = createPoint(center().y * scale + view->getViewPortRect().origin.y);
#ifdef CC_USE_METAL
    point->set("u_targetHeight", view->getFrameSize().height);
#endif
    point->setPosition(center());
    show(point);
    auto problem = check("window");
    if (!problem.empty())
        return problem;

    // As many pixels as it has in the window.
    auto target = RenderTexture::create(static_cast<int>(100 / scale), static_cast<int>(100 / scale), backend::PixelFormat::RGBA8888);
    const auto pixels = target->getSprite()->getTexture()->getContentSizeInPixels();
    const RefPtr<CustomShape> inside = createPoint(pixels.height / 2);
#ifdef CC_USE_METAL
    inside->set("u_targetHeight", pixels.height);
#endif
    inside->set("u_pointSize", SIZE * pixels.height / 100);
    inside->setPosition(target->getSprite()->getContentSize() / 2);
    target->setPosition(center());
    show(target);
    target->beginWithClear(0, 0, 0, 1);
    inside->visit();
    target->end();
    GoldenRunner::runFrames(1);
    return check("texture");
}

/** Particles that stay where they are. Their positions are those of the scene. */
class RestingParticles : public ParticleSystem3D
{
public:
    static RestingParticles* create(PURender* render, unsigned int count, const std::function<void(PUParticle3D*, int)>& init)
    {
        auto system = new RestingParticles();
        system->autorelease();
        system->setParticleQuota(count);
        for (unsigned int i = 0; i < count; ++i)
        {
            auto particle = new PUParticle3D();
            init(particle, static_cast<int>(i));
            system->_particlePool.addData(particle);
            system->_particlePool.createData();
        }
        system->setRender(render);
        return system;
    }

    /** The last ones die, or come back. */
    void setAlive(int count)
    {
        while (getAliveParticleCount() > count)
            _particlePool.lockData(_particlePool.getActiveDataList().back());
        while (getAliveParticleCount() < count)
            _particlePool.createData();
    }

    int getAliveParticleCount() const override { return static_cast<int>(_particlePool.getActiveDataList().size()); }

private:
    ~RestingParticles() override { _particlePool.removeAllDatas(); }
};

std::string checkParticles(const char* name, PURender* render)
{
    // The indices of so many spheres cannot be counted with 16 bits.
    const int COLUMNS = 10, COUNT = COLUMNS * COLUMNS;
    const auto positionOf = [&](int i) { return center() + Vec2(i % COLUMNS - 4.5f, i / COLUMNS - 4.5f) * 24; };
    const auto colorOf = [&](int i) { return Color3B(static_cast<uint8_t>(50 + i % COLUMNS * 20), static_cast<uint8_t>(50 + i / COLUMNS * 20), 128); };
    auto particles = RestingParticles::create(render, COUNT, [&](PUParticle3D* particle, int i) {
        const auto position = positionOf(i);
        const Color4F color(colorOf(i));
        particle->position = Vec3(position.x, position.y, 0);
        particle->color = Vec4(color.r, color.g, color.b, 1);
        particle->width = particle->height = particle->depth = 16;
    });
    show(particles);
    for (const int alive : {COUNT, COUNT / 3, COUNT})
    {
        particles->setAlive(alive);
        GoldenRunner::runFrames(1);
        const auto picture = takePicture();
        for (int i = 0; i < COUNT; ++i)
        {
            const auto problem = checkColor(picture, positionOf(i), i < alive ? colorOf(i) : Color3B::BLACK, StringUtils::format("%s %d of %d", name, i, alive), 1);
            if (problem.empty())
                continue;
            savePicture(picture, std::string("particles_") + name);
            return problem + "; ";
        }
    }
    return "";
}

std::string boxesAndSpheresAreDrawn()
{
    auto problems = checkParticles("box", PUParticle3DBoxRender::create());
    problems += checkParticles("sphere", PUSphereRender::create());
    return problems + checkParticles("image", PUParticle3DQuadRender::create());
}

CustomShape* createSquare(const std::string& shaders, Texture2D* texture, bool paired = false)
{
    struct Vertex
    {
        Vec2 position, texCoord;
    };
    // A second sprite uses a different pipeline. Here both stages must read the same texture in one draw.
    static const char* pairedFragment = R"(
#ifdef GL_ES
precision mediump float;
#endif
varying vec4 v_color;
uniform sampler2D u_texture;
void main() { gl_FragColor = vec4(v_color.rg, texture2D(u_texture, vec2(0.5)).b, v_color.a); }
)";
    auto square = paired ? CustomShape::createWithSource(FileUtils::getInstance()->getStringFromFile("Shaders/" + shaders + ".vert"), pairedFragment)
                         : CustomShape::create(shaders + ".vert", shaders + ".frag");
    auto layout = square->state->getVertexLayout();
    layout->setAttribute("a_position", square->state->getAttributeLocation("a_position"), backend::VertexFormat::FLOAT2, 0, false);
    layout->setAttribute("a_texCoord", square->state->getAttributeLocation("a_texCoord"), backend::VertexFormat::FLOAT2, sizeof(Vec2), false);
    layout->setLayout(sizeof(Vertex));
    square->state->setTexture(square->state->getUniformLocation("u_texture"), 0, texture->getBackendTexture());
    square->command.setDrawType(CustomCommand::DrawType::ELEMENT);
    square->command.setPrimitiveType(CustomCommand::PrimitiveType::TRIANGLE);
    square->command.createVertexBuffer(sizeof(Vertex), 4, CustomCommand::BufferUsage::STATIC);
    square->command.createIndexBuffer(CustomCommand::IndexFormat::U_SHORT, 6, CustomCommand::BufferUsage::STATIC);
    Vertex vertices[] = {{Vec2(-40, -40), Vec2(0, 0)}, {Vec2(40, -40), Vec2(1, 0)}, {Vec2(-40, 40), Vec2(0, 1)}, {Vec2(40, 40), Vec2(1, 1)}};
    unsigned short indices[] = {0, 1, 2, 2, 1, 3};
    square->command.updateVertexBuffer(vertices, sizeof(vertices));
    square->command.updateIndexBuffer(indices, sizeof(indices));
    square->command.setIndexDrawInfo(0, 6);
    square->setPosition(center());
    return square;
}

/** Its program gets less than it asks for. */
CustomShape* createIncompleteSquare(Texture2D* texture)
{
    return createSquare("regression_Missing", texture);
}

RefPtr<Texture2D> createPlainTexture(const Color3B& color)
{
    std::vector<unsigned char> pixels;
    for (int i = 0; i < 16; ++i)
        pixels.insert(pixels.end(), {color.r, color.g, color.b, 255});
    RefPtr<Texture2D> texture;
    texture.weakAssign(new Texture2D());
    texture->initWithData(pixels.data(), pixels.size(), backend::PixelFormat::RGBA8888, 4, 4, Size(4, 4));
    return texture;
}

#ifdef CC_USE_METAL
// A user of the built-in shader outside Label supplies only the original MVP.
std::string labelProgramsAcceptMVP()
{
    const auto texture = createPlainTexture(Color3B::WHITE);
    auto root = Node::create();
    int offset = -40;
    for (const auto type : {backend::ProgramType::LABEL_NORMAL, backend::ProgramType::LABLE_OUTLINE})
    {
        auto sprite = Sprite::createWithTexture(texture);
        auto state = new backend::ProgramState(backend::Program::getBuiltinProgram(type));
        const Vec4 color = offset < 0 ? Vec4(1, 0, 0, 1) : Vec4(0, 1, 0, 1);
        state->setUniform(state->getUniformLocation(backend::Uniform::TEXT_COLOR), &color, sizeof(color));
        sprite->setProgramState(state);
        state->release();
        sprite->setPosition(center() + Vec2(offset, 0));
        sprite->setScale(8);
        root->addChild(sprite);
        offset += 80;
    }
    show(root);
    GoldenRunner::runFrames(1);
    const auto picture = takePicture();
    auto result = checkColor(picture, center() + Vec2(-40, 0), Color3B::RED, "label program");
    if (result.empty())
        result = checkColor(picture, center() + Vec2(40, 0), Color3B::GREEN, "outline program");
    return result;
}
#endif

/** A trail is seen from both sides, also if it belongs to a model. The models around it are still seen from one. */
std::string trailsHaveTwoSides()
{
    const auto texture = createPlainTexture(Color3B::WHITE);
    const Color3B colors[] = {Color3B(200, 60, 30), Color3B(30, 60, 200)};
    for (const bool inModel : {false, true})
    {
        auto parent = inModel ? static_cast<Node*>(Sprite3D::create()) : Node::create();
        for (int i = 0; i < 2; ++i)
        {
            const auto middle = center() + Vec2(0, i * 80 - 40), way = Vec2(i ? 40 : -40, 0);
            auto trail = MotionStreak3D::create(1, 1, 40, colors[i], texture);
            for (const auto& position : {middle - way, middle + way})
            {
                trail->setPosition3D(Vec3(position.x, position.y, 0));
                trail->update(0);
            }
            trail->unscheduleUpdate();
            parent->addChild(trail);
        }
        show(parent);
        GoldenRunner::runFrames(1);
        const auto picture = takePicture();
        for (int i = 0; i < 2; ++i)
        {
            const auto problem = checkColor(picture, center() + Vec2(0, i * 80 - 40), colors[i], StringUtils::format("the trail to the %s in a %s", i ? "right" : "left", inModel ? "model" : "node"));
            if (!problem.empty())
                return problem;
        }
        auto renderer = Director::getInstance()->getRenderer();
        if (renderer->getDepthTest() || renderer->getCullMode() != backend::CullMode::NONE)
            return "the state is not restored";
    }
    return "";
}

/** Changes vertices all the time and in every way. The picture may only depend on what they are now. */
std::string changingVerticesStayCorrect(CustomCommand::BufferUsage usage)
{
    struct Vertex
    {
        Vec3 position;
        Color4B color;
    };
    const bool isStream = usage == CustomCommand::BufferUsage::STREAM;
    constexpr int HALF = 6, SQUARE = 2 * HALF, MAX_SQUARES = 1500; // All of them are too many for a chunk of a packet.
    const auto create = [](float y) {
        auto shape = new CustomShape();
        shape->init();
        shape->autorelease();
        shape->state.weakAssign(new backend::ProgramState(backend::Program::getBuiltinProgram(backend::ProgramType::POSITION_COLOR)));
        auto layout = shape->state->getVertexLayout();
        layout->setAttribute("a_position", shape->state->getAttributeLocation("a_position"), backend::VertexFormat::FLOAT3, 0, false);
        layout->setAttribute("a_color", shape->state->getAttributeLocation("a_color"), backend::VertexFormat::UBYTE4, sizeof(Vec3), true);
        layout->setLayout(sizeof(Vertex));
        shape->command.getPipelineDescriptor().programState = shape->state;
        shape->command.setPrimitiveType(CustomCommand::PrimitiveType::TRIANGLE);
        shape->setPosition(center() + Vec2(0, y));
        return shape;
    };
    auto root = Node::create();
    auto shape = create(-40), other = create(40);
    shape->command.createVertexBuffer(sizeof(Vertex), SQUARE * MAX_SQUARES, usage);
    shape->command.createIndexBuffer(CustomCommand::IndexFormat::U_SHORT, SQUARE, usage);
    other->command.setVertexBuffer(shape->command.getVertexBuffer());
    other->command.setDrawType(CustomCommand::DrawType::ARRAY);

    std::mt19937 random(11);
    Color3B colors[2];
    int squares = 0;
    bool usesIndices = false;
    std::vector<Vertex> vertices;
    const auto storeIndices = [&] {
        unsigned short indices[SQUARE];
        for (int i = 0; i < SQUARE; ++i)
            indices[i] = static_cast<unsigned short>((squares - 1) * SQUARE + i);
        shape->command.updateIndexBuffer(indices, sizeof(indices));
    };
    // A stream needs its content in every frame. A node like this one gives it when it is drawn.
    auto writer = DrawCallback::create([&] {
        auto buffer = shape->command.getVertexBuffer();
        const auto size = vertices.size() * sizeof(Vertex);
        const auto way = random() % 4;
        if (way == 0)
        {
            buffer->updateData(vertices.data(), size);
        }
        else
        {
            if (way == 1)
                std::memset(buffer->replaceData(sizeof(Vertex) * HALF), 0, sizeof(Vertex) * HALF); // Nobody draws this.
            std::memcpy(buffer->replaceData(size, way == 2 ? sizeof(Vertex) : 4), vertices.data(), size);
        }
        if (usesIndices)
            storeIndices();
        if (random() % 4 == 0)
            backend::Device::getInstance()->scheduler().flush(); // The draws are in another packet then.
    });
    if (isStream)
        root->addChild(writer);
    root->addChild(other);
    root->addChild(shape);
    show(root);

    const auto fill = [&](Vertex* vertices, int half) {
        const auto& color = colors[half] = Color3B(random() % 256, random() % 256, random() % 256);
        const float left = half ? 0.0f : -40.0f;
        for (const auto& corner : {Vec2(0, -30), Vec2(40, -30), Vec2(0, 30), Vec2(0, 30), Vec2(40, -30), Vec2(40, 30)})
            *vertices++ = {Vec3(left + corner.x, corner.y, 0), Color4B(color)};
    };
    const auto replace = [&](int count) {
        // All squares are at the same place and the last one is on top.
        squares = count;
        vertices.resize(SQUARE * squares);
        for (int square = 0; square < squares; ++square)
            for (int half = 0; half < 2; ++half)
                fill(&vertices[square * SQUARE + half * HALF], half);
        if (!isStream)
            shape->command.updateVertexBuffer(vertices.data(), vertices.size() * sizeof(Vertex));
    };
    const auto change = [&] {
        const auto action = squares ? random() % 8 : 0;
        if (action < 4)
            replace(random() % 6 ? 1 : 1 + random() % MAX_SQUARES);
        else if (action == 4)
        {
            const int half = random() % 2, first = (squares - 1) * SQUARE + half * HALF;
            fill(&vertices[first], half);
            if (!isStream)
                shape->command.updateVertexBuffer(&vertices[first], first * sizeof(Vertex), HALF * sizeof(Vertex));
        }
        else if (action == 5)
            other->setVisible(!other->isVisible());
        else if (action == 6)
            usesIndices = !usesIndices;
    };
    for (int step = 0; step < 300; ++step)
    {
        for (int i = random() % 3; i >= 0; --i)
            change();
        for (auto each : {shape, other})
            each->command.setVertexDrawInfo(0, SQUARE * squares);
        shape->command.setDrawType(usesIndices ? CustomCommand::DrawType::ELEMENT : CustomCommand::DrawType::ARRAY);
        if (usesIndices)
        {
            if (!isStream)
                storeIndices();
            shape->command.setIndexDrawInfo(0, SQUARE);
        }
        if (random() % 3)
        {
            GoldenRunner::runFrames(1 + (random() % 4 == 0));
            continue;
        }

        const auto picture = takePicture();
        for (int i = 0; i < (other->isVisible() ? 4 : 2); ++i)
        {
            const auto problem = checkColor(picture, center() + Vec2(i % 2 ? 20 : -20, i < 2 ? -40 : 40), colors[i % 2], StringUtils::format("step %d, %d squares%s, half %d of the %s shape", step, squares, usesIndices ? " with indices" : "", i % 2, i < 2 ? "first" : "second"), 1);
            if (!problem.empty())
                return problem;
        }
    }
    if (!isStream)
        return "";

    // Without a content for the frame nothing is drawn, whatever is left of the one before.
    other->setVisible(true);
    writer->setVisible(false);
    GoldenRunner::runFrames(1);
    const auto picture = takePicture();
    for (int i = 0; i < 4; ++i)
    {
        const auto problem = checkColor(picture, center() + Vec2(i % 2 ? 20 : -20, i < 2 ? -40 : 40), Color3B::BLACK, "a stream of an earlier frame");
        if (!problem.empty())
            return problem;
    }
#ifndef CC_USE_METAL
    if (Renderer::getActiveRenderBackend() != RenderBackend::OPENGL)
        return "";
    // Other code cannot use what is in a stream, so it does not get the object that all of them share.
    std::atomic<unsigned int> names[2] = {{1}, {0}};
    std::atomic<int> calls{0};
    const RefPtr<CustomShape> ordinary = create(0); // The command does not keep its buffers alive.
    ordinary->command.createVertexBuffer(sizeof(Vertex), 1, CustomCommand::BufferUsage::DYNAMIC);
    NativeRenderCommand native;
    native.init(0, {}, {shape->command.getVertexBuffer(), ordinary->command.getVertexBuffer()}, [&](const backend::NativeRenderContext& context) {
        for (int i = 0; i < 2; ++i)
            names[i] = context.getGLBuffer(i);
        ++calls;
    });
    root->addChild(DrawCallback::create([&native] { Director::getInstance()->getRenderer()->addCommand(&native); }));
    writer->setVisible(true);
    takePicture(); // Waits until the calls are done.
    show(Node::create());
    GoldenRunner::runFrames(1);
    if (!calls || names[0] || !names[1])
        return StringUtils::format("%d calls of other code got the buffers %u and %u", calls.load(), names[0].load(), names[1].load());
#endif
    return "";
}

std::string missingInputsHaveDefaults()
{
    // An attribute nobody provides is 0,0,0,1 and a sampler nobody sets reads what the first one does.
    const Color3B color(30, 200, 90);
    const auto texture = createPlainTexture(color);
    show(createIncompleteSquare(texture));
    GoldenRunner::runFrames(1);
    return checkColor(takePicture(), center(), color, "the square");
}

enum class FragmentReader { NONE, SPRITE, SAME_DRAW };

std::string checkVertexTexture(FragmentReader reader, bool updates, bool nearest = false)
{
    // Distinguish sampling in a vertex shader from hazards introduced by a second reader or an upload.
    const Color3B colors[] = {Color3B(250, 120, 20), Color3B(20, 130, 240)};
    const auto texture = createPlainTexture(colors[0]);
    if (nearest)
        texture->setAliasTexParameters();
    auto root = Node::create();
    if (reader == FragmentReader::SPRITE)
    {
        auto sprite = Sprite::createWithTexture(texture);
        sprite->setScale(10);
        sprite->setPosition(center() + Vec2(150, 0));
        root->addChild(sprite);
    }
    show(root);
    GoldenRunner::runFrames(2);
    root->addChild(createSquare("regression_VertexTexture", texture, reader == FragmentReader::SAME_DRAW));
    for (const auto& color : colors)
    {
        if (updates)
        {
            std::vector<unsigned char> pixels;
            for (int i = 0; i < 16; ++i)
                pixels.insert(pixels.end(), {color.r, color.g, color.b, 255});
            texture->updateWithData(pixels.data(), 0, 0, 4, 4);
        }
        GoldenRunner::runFrames(1);
        const auto picture = takePicture();
        auto problem = checkColor(picture, center(), color, "the square");
        if (problem.empty() && reader == FragmentReader::SPRITE)
            problem = checkColor(picture, center() + Vec2(150, 0), color, "the sprite");
        if (!problem.empty() || !updates)
            return problem;
    }
    return "";
}

std::string mistakesStayHarmless()
{
    // What a game must not do has no defined result, but everything else has to be drawn as before.
    const Color3B color(200, 60, 250);
    const auto texture = createPlainTexture(color);
    const auto addNeighbor = [&](Node* root) {
        auto sprite = Sprite::createWithTexture(texture);
        sprite->setScale(10);
        sprite->setPosition(center() + Vec2(150, 0));
        root->addChild(sprite);
    };
    const auto check = [&](const char* mistake) {
        GoldenRunner::runFrames(3);
        return checkColor(takePicture(), center() + Vec2(150, 0), color, std::string("the neighbor of ") + mistake);
    };

    // Indices far behind the last vertex.
    auto root = Node::create();
    auto square = createIncompleteSquare(texture);
    unsigned short indices[] = {0, 1, 60000, 65535, 1, 3};
    square->command.updateIndexBuffer(indices, sizeof(indices));
    root->addChild(square);
    addNeighbor(root);
    show(root);
    auto problem = check("wild indices");
#ifdef CC_USE_VULKAN
    VKChecker::takeErrors(); // They reach into the memory of other buffers, which change meanwhile.
#endif
    if (!problem.empty())
        return problem;

    // More indices than the buffer has.
    root = Node::create();
    square = createIncompleteSquare(texture);
    square->command.setIndexDrawInfo(0, 600);
    root->addChild(square);
    addNeighbor(root);
    show(root);
    problem = check("too many indices");
    if (!problem.empty())
        return problem;

    // A texture that is read while it is drawn to.
    root = Node::create();
    auto target = RenderTexture::create(64, 64, backend::PixelFormat::RGBA8888);
    target->setPosition(center());
    root->addChild(target);
    addNeighbor(root);
    show(root);
    const RefPtr<Sprite> itself = Sprite::createWithTexture(target->getSprite()->getTexture());
    for (int i = 0; i < 3; ++i)
    {
        target->beginWithClear(0, 1, 0, 1);
        itself->visit();
        target->end();
        GoldenRunner::runFrames(1);
    }
    problem = check("a texture that reads itself");
#ifdef CC_USE_VULKAN
    if (!problem.empty() || Renderer::getActiveRenderBackend() != RenderBackend::VULKAN)
        return problem;

    // Code for OpenGL, which does not run.
    static std::atomic<int> calls;
    calls = 0;
    NativeRenderCommand native;
    native.init(0, {}, {}, [](const backend::NativeRenderContext&) { ++calls; });
    root = Node::create();
    root->addChild(DrawCallback::create([&native] { Director::getInstance()->getRenderer()->addCommand(&native); }));
    addNeighbor(root);
    show(root);
    problem = check("code for OpenGL");
    if (problem.empty() && calls)
        problem = "code for OpenGL was run with Vulkan";
    show(Node::create());
#endif
    return problem;
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
std::string windowCanChangeAtAnyTime()
{
    auto view = static_cast<GLViewImpl*>(Director::getInstance()->getOpenGLView());
    const auto size = view->getFrameSize();
    show(showcase());
    const auto expected = takePicture();
    std::mt19937 random(5);
    for (int i = 0; i < 60; ++i)
    {
        const int width = 60 + random() % 1200, height = 60 + random() % 800;
        view->setFrameSize(static_cast<float>(width), static_cast<float>(height));
        GoldenRunner::runFrames(random() % 3);
        if (i % 4)
            continue;
        GoldenRunner::runFrames(1);
        const auto picture = takePicture();
        // The system may not allow every size.
        if (picture.width != static_cast<int>(view->getFrameSize().width) || picture.height != static_cast<int>(view->getFrameSize().height) || picture.isBlank())
            return StringUtils::format("a picture of %dx%d%s for a window of %dx%d", picture.width, picture.height, picture.isBlank() ? " without content" : "", static_cast<int>(view->getFrameSize().width), static_cast<int>(view->getFrameSize().height));
    }

    // Minimized there is nothing to draw to. The window is far away and in no list while that happens, to disturb nobody.
    const auto window = view->getWin32Window();
    const auto style = GetWindowLongPtr(window, GWL_EXSTYLE);
    const bool wasVisible = IsWindowVisible(window) != FALSE;
    SetWindowLongPtr(window, GWL_EXSTYLE, style | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    SetWindowPos(window, nullptr, -20000, -20000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    for (int i = 0; i < 3; ++i)
    {
        ShowWindow(window, SW_SHOWMINNOACTIVE);
        view->pollEvents();
        GoldenRunner::runFrames(3);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        view->pollEvents();
        GoldenRunner::runFrames(2);
    }
    if (!wasVisible)
        ShowWindow(window, SW_HIDE);
    SetWindowLongPtr(window, GWL_EXSTYLE, style);
    SetWindowPos(window, nullptr, 100, 100, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    view->setFrameSize(size.width, size.height);
    GoldenRunner::runFrames(2);
    return compare(takePicture(), expected, "windowCanChangeAtAnyTime");
}

#if HAS_RENDER_THREAD
std::string driversCanAskTheWindow()
{
    // To show a frame, a driver may send messages to the window. The main thread has to answer while it waits.
    auto director = Director::getInstance();
    auto& scheduler = backend::Device::getInstance()->scheduler();
    if (!scheduler.isThreaded())
        return "";
    auto view = static_cast<GLViewImpl*>(director->getOpenGLView());
    const auto window = view->getWin32Window();
    const auto size = view->getFrameSize();
    show(showcase());
    const auto expected = takePicture();
    int resized = 0;
    auto listener = director->getEventDispatcher()->addCustomEventListener(GLViewImpl::EVENT_WINDOW_RESIZED, [&resized](EventCustom*) { ++resized; });
    bool isAnswered = false;
    scheduler.runOnExecutor([&] {
        DWORD_PTR result;
        isAnswered = SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_NORMAL, 5000, &result) != 0;
        SetWindowPos(window, nullptr, 0, 0, static_cast<int>(size.width) + 50, static_cast<int>(size.height), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    });
    const int resizedWhileWaiting = resized;
    view->pollEvents();
    const int resizedLater = resized;
    director->getEventDispatcher()->removeEventListener(listener);
    view->setFrameSize(size.width, size.height);
    GoldenRunner::runFrames(2);
    if (!isAnswered)
        return "the window does not answer while the main thread waits";
    if (resizedWhileWaiting)
        return "the game hears about the new size while the main thread waits";
    if (!resizedLater)
        return "the game does not hear about the new size";
    return compare(takePicture(), expected, "driversCanAskTheWindow");
}
#endif
#endif

std::string texturesAreChangedWhileInUse()
{
    // Textures stay bound from draw to draw. A change has to reach the right one, however many are bound and whichever was last.
    constexpr int COUNT = 8, SIZE = 8; // as many as are drawn at once, so that the last one stays active
    std::vector<RefPtr<Texture2D>> textures;
    std::vector<Color3B> colors;
    const auto fill = [&](int index, const Color3B& color, bool whole) {
        std::vector<unsigned char> pixels;
        for (int i = 0; i < SIZE * SIZE; ++i)
            pixels.insert(pixels.end(), {color.r, color.g, color.b, 255});
        if (whole)
            textures[index]->initWithData(pixels.data(), pixels.size(), backend::PixelFormat::RGBA8888, SIZE, SIZE, Size(SIZE, SIZE));
        else
            textures[index]->updateWithData(pixels.data(), 0, 0, SIZE, SIZE);
        colors[index] = color;
    };
    auto root = Node::create();
    const auto place = [=](int index) { return Vec2(40 + index % COUNT * 45.0f, 60 + index / COUNT * 40.0f); };
    for (int i = 0; i < COUNT; ++i)
    {
        textures.emplace_back();
        textures.back().weakAssign(new Texture2D());
        colors.emplace_back();
        fill(i, Color3B(20 * i, 255 - 20 * i, 128), true);
    }
    for (int i = 0; i < COUNT * 2; ++i)
    {
        auto sprite = Sprite::createWithTexture(textures[i % COUNT]);
        sprite->setScale(3);
        sprite->setPosition(place(i));
        root->addChild(sprite);
    }
    std::function<void()> change;
    auto callback = DrawCallback::create([&change] {
        if (change)
            std::exchange(change, nullptr)();
    });
    callback->setCameraMask(static_cast<unsigned short>(CameraFlag::USER1));
    root->addChild(callback);
    auto camera = Camera::create();
    camera->setCameraFlag(CameraFlag::USER1);
    camera->setDepth(1);
    root->addChild(camera);
    show(root);

    int step = 0;
    for (const bool whileDrawing : {false, true})
        for (const bool whole : {false, true})
            for (int i = 0; i < COUNT; ++i)
            {
                GoldenRunner::runFrames(1); // everything is bound again
                const auto update = [&, i, whole] { fill(i, Color3B(255 - colors[i].r, colors[i].b, static_cast<uint8_t>(++step * 7)), whole); };
                whileDrawing ? change = update : change = nullptr;
                if (!whileDrawing)
                    update();
                GoldenRunner::runFrames(1);
                const auto picture = takePicture();
                for (int k = 0; k < COUNT * 2; ++k)
                    if (picture.at(place(k)) != colors[k % COUNT])
                        return StringUtils::format("texture %d is wrong after a change of texture %d, whole %d, while drawing %d", k % COUNT, i, whole, whileDrawing);
            }
    return "";
}

std::string clippingWorksInRenderTargets()
{
    // A stencil belongs to a render target. One without it must not show what is only meant for it, and what clips the
    // target must not clip what is in it.
    const auto clipped = [] {
        auto layout = ui::Layout::create();
        layout->setContentSize(Size(60, 60));
        layout->setPosition(center() - Vec2(30, 30));
        layout->setClippingEnabled(true);
        layout->setClippingType(ui::Layout::ClippingType::STENCIL);
        auto layer = LayerColor::create(Color4B::GREEN, 300, 200);
        layer->setPosition(-100, -80);
        layout->addChild(layer);
        return layout;
    };
    const auto inGrid = [&]() -> Node* {
        auto grid = NodeGrid::create();
        grid->setGrid(Grid3D::create(Size(1, 1)));
        grid->getGrid()->setActive(true);
        grid->addChild(clipped());
        return grid;
    };
    const auto inTexture = [&]() -> Node* {
        const auto size = Director::getInstance()->getWinSize();
        auto target = RenderTexture::create(static_cast<int>(size.width), static_cast<int>(size.height));
        target->setPosition(size / 2);
        RefPtr<Node> content = Node::create();
        content->addChild(clipped());
        auto root = Node::create();
        root->addChild(DrawCallback::create([target, content] {
            target->beginWithClear(0, 0, 0, 1);
            content->visit();
            target->end();
        }));
        root->addChild(target);
        return root;
    };
    const auto inStencil = [](Node* node) -> Node* {
        auto stencil = DrawNode::create();
        stencil->drawSolidRect(center() - Vec2(100, 100), center() + Vec2(100, 100), Color4F::WHITE);
        auto clipping = ClippingNode::create(stencil);
        clipping->addChild(node);
        return clipping;
    };
    const std::pair<const char*, std::function<Node*()>> cases[] = {
        {"a window", [&]() -> Node* { return clipped(); }},
        {"a grid", inGrid},
        {"a texture", inTexture},
        {"a stencil", [&] { return inStencil(clipped()); }},
        {"a stencil after an image", [&]() -> Node* {
            auto root = Node::create();
            root->addChild(Sprite::create("Images/ball.png"));
            root->addChild(inStencil(clipped()));
            return root;
        }},
        {"a grid in a stencil", [&] { return inStencil(inGrid()); }},
        {"a texture in a stencil", [&] { return inStencil(inTexture()); }},
        {"a grid in a grid", [&] {
            auto grid = NodeGrid::create();
            grid->setGrid(Grid3D::create(Size(1, 1)));
            grid->getGrid()->setActive(true);
            grid->addChild(inGrid());
            return static_cast<Node*>(grid);
        }},
        {"a stencil in a grid in a stencil in a grid", [&] {
            auto grid = NodeGrid::create();
            grid->setGrid(Grid3D::create(Size(1, 1)));
            grid->getGrid()->setActive(true);
            grid->addChild(inStencil(inGrid()));
            return static_cast<Node*>(grid);
        }},
    };
    std::string result;
    for (const auto& item : cases)
    {
        show(item.second());
        GoldenRunner::runFrames(1);
        const auto picture = takePicture();
        for (const auto& point : {Vec2(0, 0), Vec2(-26, 26), Vec2(26, -26)})
            if (picture.at(center() + point) != Color3B::GREEN)
                result += std::string("nothing is drawn in ") + item.first + StringUtils::format(" at %.0f,%.0f; ", point.x, point.y);
        for (const auto& point : {Vec2(-34, 0), Vec2(34, 0), Vec2(0, 34), Vec2(0, -34), Vec2(150, 100)})
            if (picture.at(center() + point) != Color3B::BLACK)
                result += std::string("not clipped in ") + item.first + StringUtils::format(" at %.0f,%.0f; ", point.x, point.y);
    }
    return result;
}

#if HAS_RENDER_THREAD && !defined(CC_USE_METAL)
std::string openGLCanBeCalledDirectly()
{
    // Without a render thread a game may call OpenGL where it likes and leave any state behind.
    if (backend::Device::getInstance()->scheduler().isThreaded() || Renderer::getActiveRenderBackend() != RenderBackend::OPENGL)
        return "";
    const auto disturb = [] {
        glEnable(GL_SCISSOR_TEST);
        glScissor(3, 5, 40, 30);
        glViewport(7, 7, 50, 20);
        glDisable(GL_BLEND);
        glBlendFuncSeparate(GL_ZERO, GL_ZERO, GL_ZERO, GL_ONE);
        glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
        glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_FALSE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_NEVER);
        glDepthMask(GL_FALSE);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_FRONT_AND_BACK);
        glFrontFace(GL_CW);
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_NEVER, 1, 1);
        glStencilOp(GL_INVERT, GL_INVERT, GL_INVERT);
        glStencilMask(2);
        glLineWidth(3);
        glClearColor(1, 0, 1, 1);
        glClearDepth(0.0);
        glClearStencil(5);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        glPixelStorei(GL_PACK_ALIGNMENT, 8);
        glUseProgram(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        for (GLuint i = 0; i < 8; ++i)
        {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, 0);
            i % 2 ? glEnableVertexAttribArray(i) : glDisableVertexAttribArray(i);
        }
        glActiveTexture(GL_TEXTURE5);
    };
    for (const bool disturbs : {false, true})
    {
        static Picture expected;
        auto root = showcase();
        auto lines = DrawNode::create(3);
        lines->drawLine(Vec2(10, 10), Vec2(200, 60), Color4F::GREEN);
        root->addChild(lines);
        auto model = Sprite3D::create("Sprite3DTest/orc.c3b");
        model->setScale(3);
        model->setPosition(center());
        root->addChild(model);
        auto label = Label::createWithTTF("1", "fonts/arial.ttf", 20);
        label->setPosition(center() + Vec2(0, 60));
        root->addChild(label);
        // In the middle of the frame as well.
        auto command = std::make_shared<CallbackCommand>();
        auto callback = DrawCallback::create([command, disturb, disturbs] {
            command->init(0);
            command->func = [disturb, disturbs] {
                if (disturbs)
                    disturb();
            };
            Director::getInstance()->getRenderer()->addCommand(command.get());
        });
        root->addChild(callback, 1);
        root->addChild(Sprite::create("Images/ball.png"), 2);
        show(root);
        for (int frame = 0; frame < 6; ++frame)
        {
            if (disturbs)
                disturb();
            label->setString(std::to_string(frame * 37)); // new letters: a texture is updated
            GoldenRunner::runFrames(1);
        }
        if (disturbs)
            disturb();
        const auto picture = takePicture();
        if (disturbs)
            return compare(picture, expected, "openGLCanBeCalledDirectly");
        expected = picture;
    }
    return "";
}
#endif

std::string matricesAreCalculatedExactly()
{
    // Compared with the plain formulas, whatever instructions the platform uses. Nothing next to a result may change.
    std::mt19937 random(3);
    const auto number = [&random] { return static_cast<float>(random() % 2001) / 100 - 10; };
    struct Guarded
    {
        float before[4] = {1, 2, 3, 4};
        Mat4 matrix;
        Vec3 vector;
        float between[4] = {5, 6, 7, 8};
        Vec4 vector4;
        float after[4] = {9, 10, 11, 12};
        bool isIntact() const { return before[3] == 4 && before[0] == 1 && between[0] == 5 && between[1] == 6 && between[3] == 8 && after[0] == 9 && after[3] == 12; }
    };
    const auto isNear = [](const float* actual, const float* expected, int count) {
        for (int i = 0; i < count; ++i)
            if (std::abs(actual[i] - expected[i]) > 1e-3f)
                return false;
        return true;
    };
    for (int round = 0; round < 200; ++round)
    {
        Mat4 a, b;
        for (int i = 0; i < 16; ++i)
        {
            a.m[i] = number();
            b.m[i] = number();
        }
        const float scalar = number();
        const Vec3 u(number(), number(), number()), v(number(), number(), number());
        const Vec4 w(number(), number(), number(), number());
        float sum[16], difference[16], scaled[16], moved[16], product[16], negative[16], transposed[16];
        for (int i = 0; i < 16; ++i)
        {
            sum[i] = a.m[i] + b.m[i];
            difference[i] = a.m[i] - b.m[i];
            scaled[i] = a.m[i] * scalar;
            moved[i] = a.m[i] + scalar;
            negative[i] = -a.m[i];
            transposed[i] = a.m[i % 4 * 4 + i / 4];
            product[i] = 0;
            for (int k = 0; k < 4; ++k)
                product[i] += a.m[i % 4 + k * 4] * b.m[i / 4 * 4 + k];
        }
        float point[4], direction[4];
        for (int i = 0; i < 4; ++i)
        {
            point[i] = a.m[i] * u.x + a.m[4 + i] * u.y + a.m[8 + i] * u.z + a.m[12 + i] * scalar;
            direction[i] = a.m[i] * w.x + a.m[4 + i] * w.y + a.m[8 + i] * w.z + a.m[12 + i] * w.w;
        }
        const float normal[] = {u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};

        const char* problem = nullptr;
        const auto check = [&](const char* name, const Guarded& result, const float* actual, const float* expected, int count) {
            if (!result.isIntact() || !isNear(actual, expected, count))
                problem = name;
        };
        for (const bool inPlace : {false, true})
        {
            const auto matrix = [&](const char* name, const float* expected, const std::function<void(const Mat4&, Mat4*)>& calculate) {
                Guarded result;
                result.matrix = a;
                calculate(inPlace ? result.matrix : a, &result.matrix);
                check(name, result, result.matrix.m, expected, 16);
            };
            matrix("add", sum, [&](const Mat4& m, Mat4* dst) { Mat4::add(m, b, dst); });
            matrix("add scalar", moved, [&](const Mat4& m, Mat4* dst) { Mat4(m).add(scalar, dst); });
            matrix("subtract", difference, [&](const Mat4& m, Mat4* dst) { Mat4::subtract(m, b, dst); });
            matrix("multiply", product, [&](const Mat4& m, Mat4* dst) { Mat4::multiply(m, b, dst); });
            matrix("multiply scalar", scaled, [&](const Mat4& m, Mat4* dst) { Mat4::multiply(m, scalar, dst); });
            matrix("negate", negative, [&](const Mat4& m, Mat4* dst) { *dst = m.getNegated(); });
            matrix("transpose", transposed, [&](const Mat4& m, Mat4* dst) { *dst = m.getTransposed(); });
            Guarded result;
            result.vector = u;
            a.transformVector(inPlace ? result.vector.x : u.x, u.y, u.z, scalar, &result.vector);
            check("transform a point", result, &result.vector.x, point, 3);
            result.vector = u;
            Vec3::cross(inPlace ? result.vector : u, v, &result.vector);
            check("cross product", result, &result.vector.x, normal, 3);
            result.vector4 = w;
            a.transformVector(inPlace ? result.vector4 : w, &result.vector4);
            check("transform a vector", result, &result.vector4.x, direction, 4);
        }
        if (problem)
            return std::string(problem) + " is wrong";
    }
    return "";
}

std::string texturesOfModelsAreInUse()
{
    // A material holds the backend texture only. That is enough to keep the texture in the cache.
    auto cache = Director::getInstance()->getTextureCache();
    const std::string file = "Images/r2.png";
    cache->removeTextureForKey(file);
    auto model = Sprite3D::create("Sprite3DTest/boss1.obj");
    model->setTexture(file);
    model->setPosition(center());
    show(model);
    cache->removeUnusedTextures();
    if (!cache->getTextureForKey(file))
        return "the texture of a model was removed";
    model->setTexture("Images/r1.png");
    GoldenRunner::runFrames(3);
    cache->removeUnusedTextures();
    if (cache->getTextureForKey(file))
        return "a texture nobody uses any more was not removed";
    show(Sprite::create(file));
    show(nullptr);
    GoldenRunner::runFrames(3);
    cache->removeUnusedTextures();
    return cache->getTextureForKey(file) ? "a texture no sprite uses any more was not removed" : "";
}

std::string buffersCanBeReplaced()
{
    // The executor remembers how buffers are used. That must not outlive them, and names are given out again.
    const auto show2 = [](ChangingBuffers::Change change) {
        auto root = Node::create();
        auto node = ChangingBuffers::create(change);
        node->setPosition(center() - Vec2(120, 45));
        root->addChild(Sprite::create("Images/grossini.png"));
        root->addChild(node);
        root->addChild(Label::createWithTTF("text", "fonts/arial.ttf", 20));
        show(root);
        GoldenRunner::runFrames(12);
        return takePicture();
    };
    const auto expected = show2(ChangingBuffers::Change::NOTHING);
    if (expected.at(center() - Vec2(80, 0)) != Color3B::RED || expected.at(center() + Vec2(80, 0)) != Color3B::GREEN)
        return "the squares are not where they should be";
    for (int change = 1; change <= static_cast<int>(ChangingBuffers::Change::OTHER_CONTENT); ++change)
    {
        const auto difference = compare(show2(static_cast<ChangingBuffers::Change>(change)), expected, "buffersCanBeReplaced" + std::to_string(change));
        if (!difference.empty())
            return "change " + std::to_string(change) + ": " + difference;
    }
    return "";
}

std::string longMessagesAreLogged()
{
    // Longer than the buffer of cocos2d::log(). Reading past its end is what the build with AddressSanitizer reports.
    std::string message;
    for (int length : {16383, 16384, 16385, 16390, 40000})
    {
        message.assign(length, 'x');
        for (size_t i = 0; i + 3 <= message.size(); i += 97)
            message.replace(i, 3, "\xE6\x96\x87"); // a character of three bytes
        cocos2d::log("%s", message.c_str());
    }
    return "";
}

#if HAS_RENDER_THREAD
std::string verticesAreTransformedExactly()
{
    // The vector instructions have to give what the plain functions give, to the last bit.
    std::mt19937 random(7);
    const auto value = [&random] { return (static_cast<int>(random() % 2000001) - 1000000) / 997.0f; };
    for (int round = 0; round < 200; ++round)
    {
        Mat4 first, second;
        for (int i = 0; i < 16; ++i)
        {
            first.m[i] = value();
            second.m[i] = value();
        }
        const int count = round % 9;
        std::vector<V3F_C4B_T2F> source(count + 1), target(count + 1);
        for (auto& vertex : source)
        {
            vertex.vertices.set(value(), value(), value());
            // Among them colors that are no valid number when they are taken for one.
            vertex.colors = Color4B(random() % 256, random() % 256, 128 + random() % 128, 255);
            vertex.texCoords = Tex2F(value(), value());
        }
        const auto untouched = target[count];
        MathUtil::transformVertices(target.data(), source.data(), count, first);
        for (int i = 0; i < count; ++i)
        {
            Vec3 expected;
            first.transformPoint(source[i].vertices, &expected);
            if (memcmp(&expected, &target[i].vertices, sizeof(expected)) != 0)
                return "vertex " + std::to_string(i) + " of " + std::to_string(count) + " differs";
            if (memcmp(&source[i].colors, &target[i].colors, sizeof(source[i].colors)) != 0 || memcmp(&source[i].texCoords, &target[i].texCoords, sizeof(source[i].texCoords)) != 0)
                return "color or texture coordinates of vertex " + std::to_string(i) + " changed";
        }
        if (memcmp(&untouched, &target[count], sizeof(untouched)) != 0)
            return "the vertex after the last one was written to";
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
        Mat4 product;
        Mat4::multiply(first, second, &product);
        for (int i = 0; i < 16; ++i)
        {
            const auto row = first.m + i % 4;
            const auto column = second.m + i / 4 * 4;
            const float expected = row[0] * column[0] + row[4] * column[1] + row[8] * column[2] + row[12] * column[3];
            if (memcmp(&expected, &product.m[i], sizeof(expected)) != 0)
                return "element " + std::to_string(i) + " of a product differs";
        }
        Mat4 inPlace = first;
        Mat4::multiply(inPlace, second, &inPlace);
        if (memcmp(inPlace.m, product.m, sizeof(product.m)) != 0)
            return "a product written over one of its factors differs";
#endif
    }
    return "";
}
#endif

} // namespace

bool RenderRegression::loseContext()
{
#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
    // Contexts are taken away while the app is in the background, so it is told about that first.
    auto dispatcher = Director::getInstance()->getEventDispatcher();
    auto renderer = Director::getInstance()->getRenderer();
    dispatcher->dispatchCustomEvent(EVENT_COME_TO_BACKGROUND);
    renderer->prepareForBackground();
    auto& scheduler = backend::Device::getInstance()->scheduler();
#ifdef CC_USE_VULKAN
    if (Renderer::getActiveRenderBackend() == RenderBackend::VULKAN)
    {
        // The engine notices it when it draws the next frame.
        scheduler.runOnExecutor([&scheduler] { VKChecker::loseDevice(scheduler.executor()); });
        renderer->returnToForeground();
        dispatcher->dispatchCustomEvent(EVENT_COME_TO_FOREGROUND);
        return true;
    }
#endif
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    if (scheduler.isThreaded())
    {
        // The real thing: the context is destroyed and another one created when the next frame is shown.
        scheduler.runOnExecutor([] { WindowSurface::getInstance().simulateContextLoss(); });
        renderer->returnToForeground();
        dispatcher->dispatchCustomEvent(EVENT_COME_TO_FOREGROUND);
        return true;
    }
#endif
    scheduler.runOnExecutor([&scheduler] {
        glUseProgram(0);
        // A new context has no objects and hands out the same names again.
        for (GLuint name = 1; name < 1 << 14; ++name)
        {
            glDeleteTextures(1, &name);
            glDeleteBuffers(1, &name);
            glDeleteFramebuffers(1, &name);
            if (glIsProgram(name))
                glDeleteProgram(name);
            else if (glIsShader(name))
                glDeleteShader(name);
        }
        scheduler.executor().onContextLost();
    });
    renderer->returnToForeground();
    dispatcher->dispatchCustomEvent(EVENT_COME_TO_FOREGROUND);
    return true;
#else
    return false;
#endif
}

void RenderRegression::enterBackground()
{
    Director::getInstance()->getEventDispatcher()->dispatchCustomEvent(EVENT_COME_TO_BACKGROUND);
#if HAS_RENDER_THREAD
    Director::getInstance()->getRenderer()->prepareForBackground();
    backend::Device::getInstance()->scheduler().suspend();
#endif
}

void RenderRegression::leaveBackground()
{
#if HAS_RENDER_THREAD
    backend::Device::getInstance()->scheduler().resume();
    Director::getInstance()->getRenderer()->returnToForeground();
#endif
    Director::getInstance()->getEventDispatcher()->dispatchCustomEvent(EVENT_COME_TO_FOREGROUND);
}

size_t RenderRegression::countResources()
{
#if HAS_RENDER_THREAD
    size_t count = 0;
    for (const auto& item : listResources())
        count += item.second;
    return count;
#else
    return 0;
#endif
}

void RenderRegression::waitForRenderThread()
{
#if HAS_RENDER_THREAD
    backend::Device::getInstance()->scheduler().waitIdle();
#endif
}

#if HAS_RENDER_THREAD
namespace {

/** Takes the place of an executor and only writes down what it is given. */
struct PacketPrinter
{
    std::string text;
    std::map<const void*, int> known; ///< Numbers for the blocks of data several commands share.

    int number(const void* data) { return data ? known.emplace(data, static_cast<int>(known.size()) + 1).first->second : 0; }
    template <typename Command, typename... Arguments>
    void print(const char* name, const Command& command, const char* format, Arguments... arguments)
    {
        text += StringUtils::format("%s bytes=%u ", name, command.header.size) + StringUtils::format(format, arguments...) + "\n";
    }

    void execute(const backend::CreateBufferCommand& c) { print("CreateBuffer", c, "buffer=%u.%u capacity=%u", c.buffer.index, c.buffer.generation, c.capacity); }
    void execute(const backend::UpdateBufferCommand& c) { print("UpdateBuffer", c, "buffer=%u.%u data=%u ownMemory=%d", c.buffer.index, c.buffer.generation, c.size, c.payload >= 0); }
    void execute(const backend::DestroyBufferCommand& c) { print("DestroyBuffer", c, "buffer=%u.%u", c.buffer.index, c.buffer.generation); }
    void execute(const backend::CreateTextureCommand& c) { print("CreateTexture", c, "texture=%u.%u %ux%u", c.texture.index, c.texture.generation, c.width, c.height); }
    void execute(const backend::UploadTextureCommand& c) { print("UploadTexture", c, "texture=%u.%u data=%u ownMemory=%d", c.texture.index, c.texture.generation, c.size, c.payload >= 0); }
    void execute(const backend::UpdateSamplerCommand& c) { print("UpdateSampler", c, "texture=%u.%u", c.texture.index, c.texture.generation); }
    void execute(const backend::GenerateMipmapsCommand& c) { print("GenerateMipmaps", c, "texture=%u.%u", c.texture.index, c.texture.generation); }
    void execute(const backend::DestroyTextureCommand& c) { print("DestroyTexture", c, "texture=%u.%u", c.texture.index, c.texture.generation); }
    void execute(const backend::CreateProgramCommand& c) { print("CreateProgram", c, "program=%u.%u", c.program.index, c.program.generation); }
    void execute(const backend::DestroyProgramCommand& c) { print("DestroyProgram", c, "program=%u.%u", c.program.index, c.program.generation); }
    void execute(const backend::BeginPassCommand& c) { print("BeginPass", c, "color=%u depth=%u stencil=%u clear=%u%u%u", c.color.index, c.depth.index, c.stencil.index, c.clearColor, c.clearDepth, c.clearStencil); }
    void execute(const backend::DrawCommand& c)
    {
        std::string textures;
        for (uint32_t i = 0; i < c.textureCount; ++i)
            textures += StringUtils::format("%s%u.%u", i ? "," : "", c.textures[i].texture.index, c.textures[i].texture.generation);
        print("Draw", c, "program=%u.%u vertices=%u.%u indices=%u.%u layout=%u state=%d uniforms=%d/%u textures=%s start=%u count=%u", c.program.index, c.program.generation, c.vertexBuffer.index, c.vertexBuffer.generation,
            c.indexBuffer.index, c.indexBuffer.generation, c.layout ? c.layout->id : 0, number(c.state), number(c.vertexUniforms), c.vertexUniformBytes, textures.c_str(), c.start, c.count);
    }
    void execute(const backend::ReadTextureCommand& c) { print("ReadTexture", c, "texture=%u.%u", c.texture.index, c.texture.generation); }
    void execute(const backend::CaptureScreenCommand& c) { print("CaptureScreen", c, "%ux%u", c.width, c.height); }
    void execute(const backend::SetFrameBufferOnlyCommand& c) { print("SetFrameBufferOnly", c, "%u", c.frameBufferOnly); }
    void execute(const backend::NativeCallCommand& c) { print("NativeCall", c, "%s", ""); }
    void execute(const backend::PresentCommand& c) { print("Present", c, "%s", ""); }
    void reportCorruptPacket(uint32_t type, uint32_t size) { text += StringUtils::format("corrupt %u %u\n", type, size); }
};

} // namespace
#endif

std::string RenderRegression::describePacket()
{
#if HAS_RENDER_THREAD
    PacketPrinter printer;
    auto& packet = backend::Device::getInstance()->scheduler().packet();
    packet.replay(printer);
    return printer.text + StringUtils::format("total %u\n", static_cast<unsigned int>(packet.usedBytes()));
#else
    return "";
#endif
}

std::string RenderRegression::describeVulkan()
{
    std::string text;
#ifdef CC_USE_VULKAN
    auto& scheduler = backend::Device::getInstance()->scheduler();
    if (Renderer::getActiveRenderBackend() == RenderBackend::VULKAN)
        scheduler.runOnExecutor([&] { text = VKChecker::describeResources(scheduler.executor()); });
#endif
    return text;
}

std::map<std::string, int> RenderRegression::listResources()
{
#if HAS_RENDER_THREAD
    return backend::Device::getInstance()->listResources();
#else
    return {};
#endif
}

void RenderRegression::hold(bool busy)
{
    auto director = Director::getInstance();
    director->setDisplayStats(false);
    auto scene = Scene::create();
    scene->addChild(showcase());
    director->runWithScene(scene);
    if (!busy)
        return;

    struct State
    {
        int frame = 0;
        int asked[3] = {0}, answered[3] = {0}; ///< Images, readbacks, screenshots.
        bool isCapturing = false;
    };
    auto state = std::make_shared<State>();
    director->getScheduler()->schedule([state](float) {
        // The requests end after a while, so that a script can wait until all are answered.
        const int frame = state->frame++;
        const bool isAsking = frame < 900;
        if (isAsking && frame % 5 == 0)
        {
            const char* files[] = {"Images/background1.png", "Images/background2.png", "Images/background3.png", "Images/HelloWorld.png"};
            const std::string file = files[frame / 5 % 4];
            ++state->asked[0];
            Director::getInstance()->getTextureCache()->addImageAsync(file, [state, file](Texture2D* texture) {
                state->answered[0] += texture != nullptr;
                Director::getInstance()->getTextureCache()->removeTextureForKey(file);
            });
        }
#if HAS_RENDER_THREAD
        if (isAsking && frame % 7 == 0)
        {
            ++state->asked[1];
            renderedTexture()->newImageAsync([state](Image* image) {
                state->answered[1] += image != nullptr;
                CC_SAFE_RELEASE(image);
            });
        }
#endif
        if (isAsking && frame % 11 == 0 && !state->isCapturing)
        {
            ++state->asked[2];
            state->isCapturing = true;
            utils::captureScreen([state](bool succeeded, const std::string&) {
                state->answered[2] += succeeded;
                state->isCapturing = false;
            }, "hold_screen.png");
        }
        if (frame % 15 == 0)
        {
            const auto text = StringUtils::format("frame=%d images=%d/%d readbacks=%d/%d screenshots=%d/%d\n", frame, state->answered[0], state->asked[0],
                state->answered[1], state->asked[1], state->answered[2], state->asked[2]);
            FileUtils::getInstance()->writeStringToFile(text, GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/hold.txt");
        }
    }, director, 0, false, "hold");
}

const std::vector<RenderRegression::Case>& RenderRegression::cases()
{
    static const auto list = [] {
        std::vector<Case> result = {
            {"LabelUsesOnlyALaterPage", labelUsesOnlyALaterPage},
            {"LabelGrowsToMorePages", labelGrowsToMorePages},
            {"ClearIgnoresLeftoverScissor", clearIgnoresLeftoverScissor},
            {"BonesAreDrawnWhereTheyAre", bonesAreDrawnWhereTheyAre},
            {"CommandCopiesShareBuffers", commandCopiesShareBuffers},
            {"MaterialClonesAreComplete", materialClonesAreComplete},
            {"ReadbackSurvivesItsTarget", readbackSurvivesItsTarget},
            {"SavedFileMatches", savedFileMatches},
            {"ScreenshotsMatch", screenshotsMatch},
            {"ScreenshotsShowTheScreen", screenshotsShowTheScreen},
            {"ScreenshotsWorkAfterClearingDepth", screenshotsWorkAfterClearingDepth},
            {"TargetsSurviveReadbacks", targetsSurviveReadbacks},
            {"CachesCanBePurgedWhileShown", cachesCanBePurgedWhileShown},
#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
            {"EverythingReturnsAfterContextLoss", everythingReturnsAfterContextLoss},
            {"PaintedTexturesReturnAfterContextLoss", paintedTexturesReturnAfterContextLoss},
#endif
#if HAS_RENDER_THREAD
            {"DifferentTexturesAreDrawnTogether", differentTexturesAreDrawnTogether},
            {"MergedTexturesAreReleased", mergedTexturesAreReleased},
#endif
            {"SpritesDoNotShareWhatIsTheirs", spritesDoNotShareWhatIsTheirs},
            {"ShapesCanBeAddedLater", shapesCanBeAddedLater},
            {"BuffersCanBeReplaced", buffersCanBeReplaced},
            {"TexturesAreChangedWhileInUse", texturesAreChangedWhileInUse},
            {"ClippingWorksInRenderTargets", clippingWorksInRenderTargets},
            {"TexturesOfModelsAreInUse", texturesOfModelsAreInUse},
            {"MatricesAreCalculatedExactly", matricesAreCalculatedExactly},
#if HAS_RENDER_THREAD && !defined(CC_USE_METAL)
            {"OpenGLCanBeCalledDirectly", openGLCanBeCalledDirectly},
#endif
            {"LongMessagesAreLogged", longMessagesAreLogged},
#if HAS_RENDER_THREAD
            {"VerticesAreTransformedExactly", verticesAreTransformedExactly},
#endif
            {"DirectorCanRestart", directorCanRestart},
            {"ModelsStayInTheirGroup", modelsStayInTheirGroup},
            {"NodesCanGoAwayBeforeTheyAreRendered", nodesCanGoAwayBeforeTheyAreRendered},
            {"NodesCanChangeBeforeTheyAreRendered", nodesCanChangeBeforeTheyAreRendered},
            {"CapturedNodesCanBeRemoved", capturedNodesCanBeRemoved},
            {"ImagesArriveInOrder", imagesArriveInOrder},
            {"RepeatedRequestsShareTheTexture", repeatedRequestsShareTheTexture},
            {"ThresholdsWorkForAllStencils", thresholdsWorkForAllStencils},
            {"BatchesShowWhatIsWrittenDirectly", batchesShowWhatIsWrittenDirectly},
#if HAS_RENDER_THREAD
            {"StillTrianglesAreKept", stillTrianglesAreKept},
#endif
            {"CustomProgramsAreUsed", customProgramsAreUsed},
            {"SpineArmsReachTheirTargets", spineArmsReachTheirTargets},
            {"SpineClippingIgnoresTheSlotColor", spineClippingIgnoresTheSlotColor},
            {"SpineColorsAreComputedExactly", spineColorsAreComputedExactly},
            {"SpineColorsReturnWhenAnimationsRepeat", spineColorsReturnWhenAnimationsRepeat},
            {"SpineConstraintsShearOnlyOnce", spineConstraintsShearOnlyOnce},
            {"SpineImagesStayWithTheirSlots", spineImagesStayWithTheirSlots},
            {"SpineInstancingShowsTheSame", spineInstancingShowsTheSame},
#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
            {"SpineMeshesReturnAfterContextLoss", spineMeshesReturnAfterContextLoss},
#endif
            {"SpineNodesCanHaveAShader", spineNodesCanHaveAShader},
            {"SpineSetupPoseHasTwoColors", spineSetupPoseHasTwoColors},
            {"SpineSkinningShowsTheSame", spineSkinningShowsTheSame},
            {"SpineSkinsHaveTheirOwnBones", spineSkinsHaveTheirOwnBones},
            {"SpineTwoColorsAreUpToDate", spineTwoColorsAreUpToDate},
            {"EngineShadersHaveOnePrecision", engineShadersHaveOnePrecision},
            {"HighpReachesTheScreen", highpReachesTheScreen},
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
            {"ContextIsTheNewest", contextIsTheNewest},
#endif
#if HAS_RENDER_THREAD
            {"PerformanceHintCanBeSwitched", performanceHintCanBeSwitched},
#endif
            {"PointsHaveCoordinates", pointsHaveCoordinates},
            {"BoxesAndSpheresAreDrawn", boxesAndSpheresAreDrawn},
            {"TrailsHaveTwoSides", trailsHaveTwoSides},
            {"ChangingVerticesStayCorrect", [] { return changingVerticesStayCorrect(CustomCommand::BufferUsage::DYNAMIC); }},
            {"StreamsStayCorrect", [] {
                 const auto problem = changingVerticesStayCorrect(CustomCommand::BufferUsage::STREAM);
                 show(Node::create()); // Nodes of the test refer to what is gone now.
                 return problem;
             }},
            {"MissingInputsHaveDefaults", missingInputsHaveDefaults},
            {"VertexShadersCanReadTextures", [] { return checkVertexTexture(FragmentReader::SPRITE, true); }},
            {"VertexTextureOnly", [] { return checkVertexTexture(FragmentReader::NONE, false); }},
            {"VertexTextureWithUpdates", [] { return checkVertexTexture(FragmentReader::NONE, true); }},
            {"VertexTextureWithFragmentReader", [] { return checkVertexTexture(FragmentReader::SPRITE, false); }},
#ifdef CC_USE_METAL
            {"VertexTextureNearest", [] { return checkVertexTexture(FragmentReader::NONE, false, true); }},
            {"VertexTexturePaired", [] { return checkVertexTexture(FragmentReader::SAME_DRAW, false); }},
            {"VertexTexturePairedNearest", [] { return checkVertexTexture(FragmentReader::SAME_DRAW, false, true); }},
#endif
            {"MistakesStayHarmless", mistakesStayHarmless},
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
            {"WindowCanChangeAtAnyTime", windowCanChangeAtAnyTime},
#if HAS_RENDER_THREAD
            {"DriversCanAskTheWindow", driversCanAskTheWindow},
#endif
#endif
#if HAS_RENDER_THREAD
            {"TextIsDrawnWithImages", textIsDrawnWithImages},
            {"GlyphsMergeExactly", [] { return glyphsMergeExactly(); }},
#ifdef CC_USE_METAL
            {"GlyphsMergeOrthographic", [] {
                 const auto size = Director::getInstance()->getVisibleSize();
                 return glyphsMergeExactly(&size);
             }},
            {"GlyphsMergeBinaryScale", [] {
                 // The same units per pixel, but both projection scales are exact binary fractions.
                 const Size size(512, 256);
                 return glyphsMergeExactly(&size);
             }},
            {"LabelProgramsAcceptMVP", labelProgramsAcceptMVP},
#endif
            {"TextIsBlendedExactly", textIsBlendedExactly},
            {"DrawCallsAreSaved", drawCallsAreSaved},
            {"GpuObjectsDoNotPileUp", gpuObjectsDoNotPileUp},
#ifndef CC_USE_METAL
            {"VertexArraysAreReused", vertexArraysAreReused},
#endif
            {"BigImagesArriveComplete", bigImagesArriveComplete},
            {"CompressedImagesAreShown", compressedImagesAreShown},
            {"ReadbacksAreAnsweredBeforeTheBackground", readbacksAreAnsweredBeforeTheBackground},
            {"NodesCanBeCreatedInTheBackground", nodesCanBeCreatedInTheBackground},
            {"ResourcesCanBeReleasedAnywhere", resourcesCanBeReleasedAnywhere},
#endif
#if HAS_RENDER_THREAD && CC_ENABLE_CACHE_TEXTURE_DATA
            {"MipmapsReturnAfterContextLoss", mipmapsReturnAfterContextLoss},
            {"GlyphsReturnToTheirPlaces", glyphsReturnToTheirPlaces},
#endif
            {"LifetimeStress", lifetimeStress},
        };
#if HAS_RENDER_THREAD
        for (auto& check : ExecutorRules::cases())
            result.push_back(check);
#endif
        for (auto& check : SpineRegression::cases())
            result.push_back(check);
        for (const auto& subject : subjects())
            result.push_back({std::string("Property") + subject.name, [subject] { return checkSubject(subject); }});
        return result;
    }();
    return list;
}

#if HAS_RENDER_THREAD && (CC_TARGET_PLATFORM == CC_PLATFORM_WIN32 || CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID)
namespace {

/** One of the threads that can be stopped from outside, wherever it is. */
class StoppableThread
{
public:
    /** Call it on the thread to stop. */
    void adoptCurrent()
    {
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
#else
        _thread = pthread_self();
#endif
    }

    void stopFor(int microseconds)
    {
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
        // The thread may hold any lock, even the one of the heap. Nothing here may need one until it runs again.
        if (SuspendThread(_thread) == static_cast<DWORD>(-1))
            return;
        spin(microseconds);
        ResumeThread(_thread);
#else
        s_microseconds = microseconds;
        pthread_kill(_thread, SIGUSR2);
        // Without waiting, the next one could come before this one is over, and on a busy machine the thread would hardly run.
        spin(microseconds);
#endif
    }

    static void prepare()
    {
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
        struct sigaction action = {};
        action.sa_handler = [](int) {
            const int error = errno;
            timespec time = {0, s_microseconds.load() * 1000L};
            nanosleep(&time, nullptr);
            errno = error;
        };
        action.sa_flags = SA_RESTART | SA_ONSTACK;
        sigaction(SIGUSR2, &action, nullptr);
#endif
    }

    static void spin(int microseconds)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(microseconds);
        while (std::chrono::steady_clock::now() < end)
            std::this_thread::yield();
    }

private:
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    HANDLE _thread = nullptr;
#else
    pthread_t _thread = {};
    static std::atomic<int> s_microseconds;
#endif
};

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
std::atomic<int> StoppableThread::s_microseconds{0};
#endif

} // namespace

void RenderRegression::disturbThreads(bool enabled)
{
    static std::thread disturber;
    static std::atomic<bool> isRunning{false};
    if (disturber.joinable())
    {
        isRunning = false;
        disturber.join();
    }
    auto device = backend::Device::getInstance();
    if (!enabled || !device->scheduler().isThreaded())
        return;

    static StoppableThread threads[2];
    threads[0].adoptCurrent();
    device->scheduler().runOnExecutor([] { threads[1].adoptCurrent(); });
    StoppableThread::prepare();
    isRunning = true;
    disturber = std::thread([] {
        std::minstd_rand random(static_cast<unsigned int>(atoi(GoldenRunner::option("CC_GOLDEN_START", "0").c_str())) + 1);
        const auto below = [&random](int count) { return static_cast<int>(random() % static_cast<unsigned int>(count)); };
        while (isRunning)
        {
            const int kind = below(10);
            threads[below(2)].stopFor(below(kind < 5 ? 200 : kind < 9 ? 1500 : 6000));
            StoppableThread::spin(below(1500));
        }
    });
}
#else
void RenderRegression::disturbThreads(bool /*enabled*/)
{
}
#endif
