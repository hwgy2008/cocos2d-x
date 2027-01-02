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

#include "GoldenRunner.h"
#include "RenderRegression.h"
#include "RenderFuzz.h"
#include "OperationBench.h"
#include "InputCheck.h"
#include "BaseTest.h"
#include "Particle3D/CCParticle3DRender.h"
#include "Particle3D/CCParticleSystem3D.h"
#include "Particle3D/PU/CCPUParticleSystem3D.h"
#include "Particle3D/PU/CCPURender.h"
#include "2d/CCFontAtlasCache.h"
#include "controller.h"
#include "testResource.h"
#include "ui/CocosGUI.h"
#ifdef CC_PLATFORM_PC
#include "platform/desktop/CCGLViewImpl-desktop.h"
#endif
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#include <EGL/egl.h>
#include <dirent.h>
#include <sched.h>
#include <unistd.h>
#include "platform/android/jni/JniHelper.h"
#if __has_include("renderer/backend/SurfaceHost.h")
#include "platform/android/CCWindowSurface-android.h"
#endif
#endif

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
#include <dbghelp.h>
#include <tlhelp32.h>
#pragma comment(lib, "dbghelp.lib")
#endif
#include "GLProbe.h"
#if COCOS2D_VERSION >= 0x00040000
#include "renderer/backend/Device.h"
#endif
#if COCOS2D_VERSION >= 0x00040000 && defined(CC_USE_VULKAN)
#include "../../backend-tests/VKChecker.h"
#endif
#if __has_include(<spine/PlayMode.h>)
#include <spine/spine-cocos2dx.h>
#define HAS_SPINE_MODES 1
#endif
#include <algorithm>
#include <atomic>
#include <ctime>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <thread>
#include <vector>

USING_NS_CC;

// RandomHelper keeps its engine private and seeds it from std::random_device. Explicit instantiation
// may name private members, so the engine can be reseeded without changing the engine's public API.
namespace {
std::mt19937& randomEngine();
template <std::mt19937& (*Getter)()>
struct EngineAccess
{
    friend std::mt19937& randomEngine() { return Getter(); }
};
template struct EngineAccess<&cocos2d::RandomHelper::getEngine>;
}

namespace {

const float FIXED_DT = 1.0f / 60;
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
std::atomic<unsigned int> s_progress{0}; ///< Changes with every line of the result.
#endif

std::map<std::string, std::string> loadConfigFile()
{
    std::map<std::string, std::string> values;
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID || CC_TARGET_PLATFORM == CC_PLATFORM_IOS
    auto path = FileUtils::getInstance()->getWritablePath() + "golden.cfg";
    if (FILE* fp = fopen(path.c_str(), "r"))
    {
        char line[1024];
        while (fgets(line, sizeof(line), fp))
        {
            std::string text(line);
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
                text.pop_back();
            auto pos = text.find('=');
            if (pos == std::string::npos)
                continue;
            values[text.substr(0, pos)] = text.substr(pos + 1);
            setenv(text.substr(0, pos).c_str(), text.substr(pos + 1).c_str(), 1); // for switches the engine itself reads
        }
        fclose(fp);
    }
#endif
    return values;
}

void resetRandom()
{
    std::srand(1);
    randomEngine().seed(1);
}

void showFrame();

// Runs one frame up to the point where it is shown.
void runFrame()
{
    Director::getInstance()->mainLoop(FIXED_DT);
    showFrame();
}

void showFrame()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    // GLSurfaceView shows a frame after onDrawFrame, which is never reached here. The render thread shows its own.
#if __has_include("renderer/backend/SurfaceHost.h")
    if (Director::getInstance()->getRenderer()->getActiveRenderThreadMode() == RenderThreadMode::MULTI_THREADED)
        return;
#endif
    eglSwapBuffers(eglGetCurrentDisplay(), eglGetCurrentSurface(EGL_DRAW));
#endif
}

void disableAndroidVerticalSync()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
#if __has_include("renderer/backend/SurfaceHost.h")
    if (WindowSurface::getInstance().isAvailable())
    {
        WindowSurface::getInstance().setSwapInterval(0);
        return;
    }
#endif
    eglSwapInterval(eglGetCurrentDisplay(), 0);
#endif
}

void runFrames(int count)
{
    for (int i = 0; i < count; ++i)
        runFrame();
}

// Requests a capture of the frame just drawn and keeps running frames until the pixels arrive, so the
// same code works whether the backend answers immediately or a few frames later.
bool capturePixels(std::vector<unsigned char>& pixels, int& width, int& height)
{
#if COCOS2D_VERSION < 0x00040000
    // v3 only serves as the performance reference, so its screenshots are read directly.
    GLint viewport[4] = {0};
    auto dispatcher = Director::getInstance()->getEventDispatcher();
    auto listener = dispatcher->addCustomEventListener(Director::EVENT_AFTER_DRAW, [&](EventCustom*) {
        glGetIntegerv(GL_VIEWPORT, viewport);
        width = viewport[2];
        height = viewport[3];
        std::vector<unsigned char> flipped(width * height * 4);
        pixels.resize(flipped.size());
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, flipped.data());
        for (int y = 0; y < height; ++y)
            memcpy(&pixels[y * width * 4], &flipped[(height - 1 - y) * width * 4], width * 4);
    });
    Director::getInstance()->mainLoop(FIXED_DT);
    dispatcher->removeEventListener(listener);
    return !pixels.empty();
#else
    static CaptureScreenCallbackCommand command;
    bool done = false;
    width = height = 0;
    command.init(std::numeric_limits<float>::max());
    command.func = [&](const unsigned char* data, int w, int h) {
        if (data && w > 0 && h > 0)
            pixels.assign(data, data + w * h * 4);
        width = w;
        height = h;
        done = true;
    };
    auto dispatcher = Director::getInstance()->getEventDispatcher();
    bool requested = false;
    auto listener = dispatcher->addCustomEventListener(Director::EVENT_AFTER_DRAW, [&](EventCustom*) {
        if (requested)
            return;
        requested = true;
        auto renderer = Director::getInstance()->getRenderer();
        renderer->addCommand(&command);
        renderer->render();
    });
    // A running transition disables the dispatcher, and this listener is the only way to hook the frame.
    const bool wasEnabled = dispatcher->isEnabled();
    // Always the same number of frames, however fast the pixels arrive: some cases animate by Director::getTotalFrames.
    for (int i = 0; i < 4 || (i < 10 && !done); ++i)
    {
        dispatcher->setEnabled(true);
        Director::getInstance()->mainLoop(FIXED_DT);
    }
    dispatcher->setEnabled(wasEnabled);
    dispatcher->removeEventListener(listener);
    command.func = nullptr;
    return done && !pixels.empty();
#endif
}

unsigned long long hashPixels(const std::vector<unsigned char>& pixels)
{
    unsigned long long h = 1469598103934665603ull;
    for (auto c : pixels)
        h = (h ^ c) * 1099511628211ull;
    return h;
}

std::string safeName(std::string name)
{
    for (auto& c : name)
        if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
            c = '_';
    return name;
}

// ---------------------------------------------------------------- workload scenes, one per game type

Vec2 gridPosition(int i, int columns)
{
    return Vec2(10.0f + (i % columns) * (460.0f / columns), 10.0f + ((i / columns) * 7) % 300);
}

Scene* spritesBatched()
{
    auto scene = Scene::create();
    for (int i = 0; i < 2000; ++i)
    {
        auto sprite = Sprite::create("Images/blocks9.png");
        sprite->setScale(0.1f);
        sprite->setPosition(gridPosition(i, 80));
        sprite->runAction(RepeatForever::create(RotateBy::create(1.0f, 90.0f)));
        scene->addChild(sprite);
    }
    return scene;
}

Scene* spritesUnbatched()
{
    auto scene = Scene::create();
    for (int i = 0; i < 1000; ++i)
    {
        auto sprite = Sprite::create(i % 2 ? "Images/blocks9.png" : "Images/grossini.png");
        sprite->setScale(0.1f);
        sprite->setPosition(gridPosition(i, 50));
        scene->addChild(sprite);
    }
    return scene;
}

/** Rows of a list as games have them: a background, an icon and two texts, so every sprite is followed by text. */
/** Loads a big image every few frames while something is shown, like a game that streams its world. */
Scene* streaming()
{
    auto scene = Scene::create();
    for (int i = 0; i < 200; ++i)
    {
        auto sprite = Sprite::create("Images/grossini.png");
        sprite->setScale(0.2f);
        sprite->setPosition(gridPosition(i, 20));
        scene->addChild(sprite);
    }
    auto shown = Sprite::create("Images/grossini.png");
    shown->setPosition(100, 100);
    scene->addChild(shown);
    auto frame = std::make_shared<int>(0);
    scene->schedule([frame, shown](float) {
        if (++*frame % 20 != 0)
            return;
        const std::string file = "Images/texture2048x2048.png";
        auto cache = Director::getInstance()->getTextureCache();
        cache->removeTextureForKey(file);
        RefPtr<Sprite> sprite(shown);
        cache->addImageAsync(file, [sprite](Texture2D* texture) {
            if (!texture)
                return;
            sprite->setTexture(texture);
            sprite->setTextureRect(Rect(Vec2::ZERO, texture->getContentSize()));
            sprite->setScale(0.05f);
        });
    }, "stream");
    return scene;
}

Scene* uiList(bool isGrouped)
{
    auto scene = Scene::create();
    TTFConfig config("fonts/arial.ttf", 10);
    for (int i = 0; i < 100; ++i)
    {
        const auto position = gridPosition(i, 5);
        auto row = Sprite::create("Images/blocks9.png");
        row->setTextureRect(Rect(0, 0, 90, 14));
        row->setPosition(position);
        scene->addChild(row, 0);
        auto icon = Sprite::create(i % 2 ? "Images/grossini.png" : "Images/grossinis_sister1.png");
        icon->setScale(0.1f);
        icon->setPosition(position + Vec2(-38.0f, 0.0f));
        scene->addChild(icon, isGrouped ? 1 : 0);
        auto name = Label::createWithTTF(config, StringUtils::format("Item %03d", i));
        name->setPosition(position + Vec2(-10.0f, 0.0f));
        scene->addChild(name, isGrouped ? 2 : 0);
        auto count = Label::createWithTTF(config, StringUtils::format("x%02d", i % 99));
        count->setPosition(position + Vec2(30.0f, 0.0f));
        scene->addChild(count, isGrouped ? 2 : 0);
    }
    return scene;
}

Scene* labelsStatic()
{
    auto scene = Scene::create();
    TTFConfig config("fonts/arial.ttf", 10);
    for (int i = 0; i < 200; ++i)
    {
        auto label = Label::createWithTTF(config, StringUtils::format("Label number %03d", i));
        label->setPosition(gridPosition(i, 8));
        scene->addChild(label);
    }
    return scene;
}

Scene* labelsDynamic()
{
    auto scene = Scene::create();
    TTFConfig config("fonts/arial.ttf", 10, GlyphCollection::DYNAMIC, nullptr, false, 1);
    auto labels = std::make_shared<std::vector<Label*>>();
    for (int i = 0; i < 100; ++i)
    {
        auto label = Label::createWithTTF(config, "0");
        label->setPosition(gridPosition(i, 8));
        scene->addChild(label);
        labels->push_back(label);
    }
    auto counter = std::make_shared<int>(0);
    scene->schedule([labels, counter](float) {
        ++*counter;
        for (size_t i = 0; i < labels->size(); ++i)
            (*labels)[i]->setString(StringUtils::format("Score %06d", *counter * 7 + static_cast<int>(i)));
    },
        "tick");
    return scene;
}

Scene* uiClipping(ui::Layout::ClippingType type, int count)
{
    auto scene = Scene::create();
    for (int i = 0; i < count; ++i)
    {
        auto layout = ui::Layout::create();
        layout->setContentSize(Size(50, 40));
        layout->setClippingEnabled(true);
        layout->setClippingType(type);
        layout->setPosition(gridPosition(i, 8));
        for (int k = 0; k < 4; ++k)
        {
            auto sprite = Sprite::create(k % 2 ? "Images/blocks9.png" : "Images/grossini.png");
            sprite->setScale(0.4f);
            sprite->setPosition(10.0f + k * 12, 20.0f);
            layout->addChild(sprite);
        }
        scene->addChild(layout);
    }
    return scene;
}

Scene* particles()
{
    auto scene = Scene::create();
    for (int i = 0; i < 20; ++i)
    {
        auto emitter = ParticleFire::createWithTotalParticles(500);
        emitter->setTexture(Director::getInstance()->getTextureCache()->addImage(i % 2 ? s_fire : s_stars1));
        emitter->setPosition(20.0f + i * 23, 60.0f);
        scene->addChild(emitter);
    }
    return scene;
}

Scene* renderTextures()
{
    auto scene = Scene::create();
    for (int i = 0; i < 10; ++i)
    {
#if COCOS2D_VERSION >= 0x00040000
        auto target = RenderTexture::create(128, 128, backend::PixelFormat::RGBA8888);
        target->setClearFlags(ClearFlag::COLOR);
#else
        auto target = RenderTexture::create(128, 128, Texture2D::PixelFormat::RGBA8888);
        target->setClearFlags(GL_COLOR_BUFFER_BIT);
#endif
        // Children are drawn with the node's own transform, so the node stays at the texture's origin.
        target->setPosition(0.0f, 0.0f);
        auto view = Sprite::createWithTexture(target->getSprite()->getTexture());
        view->setPosition(60.0f + (i % 5) * 90, 90.0f + (i / 5) * 120);
        view->setScale(0.6f);
        target->setAutoDraw(true);
        target->setClearColor(Color4F(0.1f * i, 0.2f, 0.3f, 1.0f));
        for (int k = 0; k < 50; ++k)
        {
            auto sprite = Sprite::create(k % 2 ? "Images/blocks9.png" : "Images/grossini.png");
            sprite->setScale(0.2f);
            sprite->setPosition(static_cast<float>(k * 13 % 128), static_cast<float>(k * 29 % 128));
            target->addChild(sprite);
        }
        scene->addChild(target);
        scene->addChild(view);
    }
    return scene;
}

Scene* skinned3D()
{
    auto scene = Scene::create();
    for (int i = 0; i < 30; ++i)
    {
        auto sprite = Sprite3D::create("Sprite3DTest/orc.c3b");
        sprite->setScale(2.0f);
        sprite->setRotation3D(Vec3(0, 180, 0));
        sprite->setPosition(30.0f + (i % 10) * 45, 60.0f + (i / 10) * 80);
        auto animation = Animation3D::create("Sprite3DTest/orc.c3b");
        if (animation)
            sprite->runAction(RepeatForever::create(Animate3D::create(animation)));
        scene->addChild(sprite);
    }
    return scene;
}

Scene* tileMap()
{
    auto scene = Scene::create();
    auto map = TMXTiledMap::create("TileMaps/orthogonal-test2.tmx");
    scene->addChild(map);
    // There and back, or nothing is left on the screen after a while.
    map->runAction(RepeatForever::create(Sequence::create(MoveBy::create(6.0f, Vec2(-360.0f, -180.0f)), MoveBy::create(6.0f, Vec2(360.0f, 180.0f)), nullptr)));
    return scene;
}

Scene* multiCamera()
{
    auto scene = Scene::create();
    auto size = Director::getInstance()->getWinSize();
    for (int c = 0; c < 2; ++c)
    {
        auto camera = Camera::createOrthographic(size.width, size.height, -1024, 1024);
        camera->setCameraFlag(CameraFlag::USER1);
        camera->setDepth(static_cast<int8_t>(1 + c));
        camera->setPosition(c * 40.0f, c * 30.0f);
        scene->addChild(camera);
    }
    for (int i = 0; i < 300; ++i)
    {
        auto sprite = Sprite::create(i % 2 ? "Images/blocks9.png" : "Images/grossini.png");
        sprite->setScale(0.15f);
        sprite->setPosition(gridPosition(i, 30));
        sprite->setCameraMask(static_cast<unsigned short>(CameraFlag::DEFAULT) | static_cast<unsigned short>(CameraFlag::USER1));
        scene->addChild(sprite);
    }
    return scene;
}

Scene* spawnAndDestroy()
{
    auto scene = Scene::create();
    auto layer = Node::create();
    scene->addChild(layer);
    auto counter = std::make_shared<int>(0);
    scene->schedule([layer, counter](float) {
        layer->removeAllChildren();
        for (int i = 0; i < 200; ++i)
        {
            auto sprite = Sprite::create(i % 2 ? "Images/blocks9.png" : "Images/grossini.png");
            sprite->setScale(0.1f);
            sprite->setPosition(gridPosition(i + *counter, 40));
            layer->addChild(sprite);
        }
        ++*counter;
    },
        "tick");
    return scene;
}

Scene* drawNodes()
{
    auto scene = Scene::create();
    auto node = DrawNode::create();
    scene->addChild(node);
    auto counter = std::make_shared<int>(0);
    scene->schedule([node, counter](float) {
        node->clear();
        for (int i = 0; i < 300; ++i)
        {
            auto from = gridPosition(i + *counter, 40);
            node->drawSegment(from, from + Vec2(20, 15), 1.0f, Color4F(0.5f, (i % 10) * 0.1f, 1.0f, 1.0f));
            node->drawLine(from, from + Vec2(5, 25), Color4F::GREEN);
        }
        ++*counter;
    },
        "tick");
    return scene;
}

/** A small piece of an interface: a background and three rows, each with a frame, an icon and two texts. */
Scene* smallInterface()
{
    auto scene = Scene::create();
    auto background = Sprite::create("Images/HelloWorld.png");
    background->setPosition(Director::getInstance()->getWinSize() / 2);
    scene->addChild(background);
    TTFConfig config("fonts/arial.ttf", 20);
    for (int i = 0; i < 3; ++i)
    {
        const Vec2 position(240.0f, 190.0f - i * 56);
        auto row = Sprite::create("Images/CyanSquare.png");
        row->setScale(2.8f, 0.48f);
        row->setPosition(position);
        scene->addChild(row);
        auto icon = Sprite::create("Images/Icon.png");
        icon->setScale(0.7f);
        icon->setPosition(position + Vec2(-110.0f, 0.0f));
        scene->addChild(icon);
        auto name = Label::createWithTTF(config, StringUtils::format("Item %d", i + 1));
        name->setPosition(position + Vec2(-40.0f, 0.0f));
        scene->addChild(name);
        auto count = Label::createWithTTF(config, StringUtils::format("x%d", i + 5));
        count->setPosition(position + Vec2(100.0f, 0.0f));
        scene->addChild(count);
    }
    return scene;
}

// Much for both threads: every clipped list is submitted on its own, and thousands of sprites turn. Only there if CC_GOLDEN_COUNT gives the
// number of lists, so the other cases keep their numbers.
Scene* battle()
{
    const int count = atoi(GoldenRunner::option("CC_GOLDEN_COUNT", "0").c_str());
    auto scene = uiClipping(ui::Layout::ClippingType::SCISSOR, count);
    std::mt19937 random(1);
    const auto next = [&random] { return random() / 4294967296.0f; };
    const auto size = Director::getInstance()->getWinSize();
    for (int i = 0; i < 32 * count; ++i)
    {
        auto sprite = Sprite::create(i % 2 ? "Images/grossini_dance_01.png" : "Images/grossini_dance_05.png");
        sprite->setScale((next() * 0.75f + 0.25f) * 0.08f);
        const float x = next(), y = next();
        sprite->setPosition(x * size.width, y * size.height);
        sprite->runAction(RepeatForever::create(RotateBy::create(1, 45)));
        scene->addChild(sprite);
    }
    return scene;
}

// The scenes below have vertices that are different in every frame. They are only there with CC_GOLDEN_COUNT, too.

/** Trails that grow, turn and shrink. */
Scene* streaks()
{
    const int count = atoi(GoldenRunner::option("CC_GOLDEN_COUNT", "0").c_str());
    auto scene = Scene::create();
    for (int i = 0; i < count; ++i)
    {
        auto streak = MotionStreak::create(1.5f, 1.0f, 6.0f, Color3B(static_cast<uint8_t>(i * 37), static_cast<uint8_t>(i * 91 + 80), 200), s_streak);
        streak->setFastMode(i % 2 == 0);
        const auto center = gridPosition(i, 20) + Vec2(0.0f, 20.0f);
        float time = i * 0.1f;
        streak->setPosition(center);
        streak->schedule([streak, center, time](float dt) mutable {
            time += dt;
            // It waits from time to time, then the end of the trail catches up.
            const float angle = std::max(0.0f, std::fmod(time, 3.0f) - 1.0f) * 5.0f;
            streak->setPosition(center + Vec2(std::cos(angle), std::sin(angle * 1.3f)) * 40.0f);
        }, "move");
        scene->addChild(streak);
    }
    return scene;
}

/** The same in 3D, where a trail does not turn. */
Scene* streaks3D()
{
    const int count = atoi(GoldenRunner::option("CC_GOLDEN_COUNT", "0").c_str());
    auto scene = Scene::create();
    for (int i = 0; i < count; ++i)
    {
        auto streak = MotionStreak3D::create(1.5f, 1.0f, 6.0f, Color3B(static_cast<uint8_t>(i * 37), static_cast<uint8_t>(i * 91 + 80), 200), s_streak);
        streak->setSweepAxis(Vec3::UNIT_Y);
        const auto center = gridPosition(i, 20) + Vec2(0.0f, 20.0f);
        float time = i * 0.1f;
        streak->setPosition3D(Vec3(center.x, center.y, 0.0f));
        streak->schedule([streak, center, time](float dt) mutable {
            time += dt;
            const float angle = std::max(0.0f, std::fmod(time, 3.0f) - 1.0f) * 5.0f;
            streak->setPosition3D(Vec3(center.x + std::cos(angle) * 40.0f, center.y + std::sin(angle * 1.3f) * 40.0f, 0.0f));
        }, "move");
        scene->addChild(streak);
    }
    return scene;
}

Camera* addCameraForParticles(Scene* scene)
{
    const auto size = Director::getInstance()->getWinSize();
    auto camera = Camera::createPerspective(30.0f, size.width / size.height, 1.0f, 1000.0f);
    camera->setPosition3D(Vec3(0.0f, 0.0f, 100.0f));
    camera->lookAt(Vec3::ZERO, Vec3::UNIT_Y);
    camera->setCameraFlag(CameraFlag::USER1);
    scene->addChild(camera);
    return camera;
}

/** About 200 particles. `render` draws at most 40 of them instead of the class that the script names. */
void addParticles(Scene* scene, const Vec3& position, PURender* render = nullptr)
{
    auto system = PUParticleSystem3D::create("Particle3D/scripts/lineStreak.pu");
    for (auto child : system->getChildren())
    {
        auto technique = dynamic_cast<PUParticleSystem3D*>(child);
        if (!technique || !render)
            continue;
        technique->setRender(render);
        technique->setParticleQuota(40);
    }
    system->setPosition3D(position);
    system->setCameraMask(static_cast<unsigned short>(CameraFlag::USER1));
    system->startParticleSystem();
    scene->addChild(system);
}

Scene* particles3D()
{
    const int count = atoi(GoldenRunner::option("CC_GOLDEN_COUNT", "0").c_str()) / 10;
    auto scene = Scene::create();
    addCameraForParticles(scene);
    for (int i = 0; i < count; ++i)
        addParticles(scene, Vec3((i % 10 - 4.5f) * 7.0f, (i / 10 % 5 - 2.0f) * 10.0f, 0.0f));
    return scene;
}

/** Another number of them is alive in every frame. */
class ChangingParticles : public ParticleSystem3D
{
public:
    static ChangingParticles* create(int count)
    {
        auto system = new ChangingParticles();
        system->autorelease();
        system->setParticleQuota(count);
        for (int i = 0; i < count; ++i)
        {
            auto particle = new Particle3D();
            particle->position = Vec3((i % 8 - 3.5f) * 2.0f, (i / 8 - 1.5f) * 2.0f, 0.0f);
            particle->color = Vec4(1.0f, (i % 5) / 4.0f, (i % 3) / 2.0f, 1.0f);
            particle->width = 1.0f + i % 3 * 0.4f;
            particle->height = 1.8f;
            particle->lb_uv = Vec2::ZERO;
            particle->rt_uv = Vec2::ONE;
            system->_particlePool.addData(particle);
        }
        system->setRender(Particle3DQuadRender::create("Images/fire.png"));
        system->setCameraMask(static_cast<unsigned short>(CameraFlag::USER1));
        system->scheduleUpdate();
        return system;
    }

    void update(float) override
    {
        _particlePool.lockAllDatas();
        _alive = (_alive * 7 + 5) % getParticleQuota() + 1;
        for (unsigned int i = 0; i < _alive; ++i)
            _particlePool.createData();
    }

    int getAliveParticleCount() const override { return static_cast<int>(_alive); }

private:
    ~ChangingParticles() override { _particlePool.removeAllDatas(); }

    unsigned int _alive = 0;
};

/** Every class that draws particles, and every type of the one for images. */
Scene* particleShapes()
{
    auto scene = Scene::create();
    addCameraForParticles(scene);
    const std::string image = "Images/fire.png";
    using Quad = PUParticle3DQuadRender;
    int place = 0;
    const auto nextPlace = [&place] {
        const auto position = Vec3((place % 4 - 1.5f) * 18.0f, (place / 4 - 1.0f) * 16.0f, 0.0f);
        ++place;
        return position;
    };
    for (auto type : {Quad::POINT, Quad::ORIENTED_COMMON, Quad::ORIENTED_SELF, Quad::ORIENTED_SHAPE, Quad::PERPENDICULAR_COMMON, Quad::PERPENDICULAR_SELF})
    {
        auto render = Quad::create(image);
        render->setType(type);
        render->setRotateType(place % 2 ? Quad::VERTEX : Quad::TEXTURE_COORDS);
        render->setOrigin(place % 3 ? Quad::CENTER : Quad::BOTTOM_LEFT);
        render->setCommonDirection(Vec3(0.3f, 1.0f, 0.5f));
        addParticles(scene, nextPlace(), render);
    }
    addParticles(scene, nextPlace(), PUSphereRender::create(image));
    addParticles(scene, nextPlace(), PUParticle3DBoxRender::create(image));
    auto changing = ChangingParticles::create(32);
    changing->setPosition3D(nextPlace());
    scene->addChild(changing);
    return scene;
}

#if HAS_SPINE_MODES
/** The same skeletons in one of the modes of spine. What it prepares while they are shown is finished before anything is measured. */
Scene* skeletons(spine::PlayMode mode)
{
    spine::SpineConfig config;
    config.mode = mode;
    config.shareData = true; // or nothing is cached
    spine::SpinePlayback::configure("spine/raptor-pro.json", config);
    auto root = Node::create();
    std::vector<spine::SkeletonAnimation*> nodes;
    for (int i = 0; i < 100; ++i)
    {
        auto node = spine::SkeletonAnimation::createWithJsonFile("spine/raptor-pro.json", "spine/raptor.atlas", 1);
        node->setAnimation(0, "jump", true);
        node->update(i * 0.013f);
        node->setScale(0.08f * atof(GoldenRunner::option("CC_GOLDEN_SPINE", "1").c_str()));
        node->setPosition(gridPosition(i, 20));
        root->addChild(node);
        nodes.push_back(node);
    }
    spine::SpinePlayback::clearConfig();

    auto preparation = Scene::create();
    preparation->addChild(root);
    Director::getInstance()->replaceScene(preparation);
    const auto isPreparing = [](spine::SkeletonAnimation* node) {
        const auto reason = node->getPlayStatus().reason;
        return reason != spine::PlayReason::None && reason != spine::PlayReason::DeviceUnsupported;
    };
    int frames = 0;
    do
        runFrames(1);
    while (++frames < 1000 && std::any_of(nodes.begin(), nodes.end(), isPreparing));
    const auto status = nodes.front()->getPlayStatus();
    cocos2d::log("[golden] skeletons in mode %d are drawn in mode %d for reason %d after %d frames", static_cast<int>(mode), static_cast<int>(status.active), static_cast<int>(status.reason), frames);
    auto scene = Scene::create();
    root->retain();
    root->removeFromParentAndCleanup(false);
    scene->addChild(root);
    root->release();
    return scene;
}
#endif

struct Workload
{
    const char* name;
    std::function<Scene*()> create;
};

const std::vector<Workload>& workloads()
{
    static std::vector<Workload> list = {
        {"SpritesBatched", spritesBatched},
        {"SpritesUnbatched", spritesUnbatched},
        {"LabelsStatic", labelsStatic},
        {"LabelsDynamic", labelsDynamic},
        {"UIScissor", [] { return uiClipping(ui::Layout::ClippingType::SCISSOR, 60); }},
        {"UIStencil", [] { return uiClipping(ui::Layout::ClippingType::STENCIL, 30); }},
        {"Particles", particles},
        {"RenderTextures", renderTextures},
        {"Skinned3D", skinned3D},
        {"TileMap", tileMap},
        {"MultiCamera", multiCamera},
        {"SpawnAndDestroy", spawnAndDestroy},
        {"DrawNodes", drawNodes},
        {"UIList", [] { return uiList(false); }},
        {"UIListGrouped", [] { return uiList(true); }},
        {"Streaming", streaming},
    };
    if (GoldenRunner::option("CC_GOLDEN_COUNT", "0") != "0" && std::string(list.back().name) == "Streaming")
    {
        list.push_back({"Battle", battle});
        list.push_back({"Streaks", streaks});
        list.push_back({"Particles3D", particles3D});
        list.push_back({"ParticleShapes", particleShapes});
        list.push_back({"Trails3D", streaks3D});
    }
    return list;
}

// CPU time in microseconds used by the calling thread, and by the whole process including driver threads.
double threadCpuTime(void* thread)
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    // GetThreadTimes only advances with the scheduler tick, cycles do not.
    static const double cyclesPerMicrosecond = [] {
        ULONG64 a, b;
        LARGE_INTEGER frequency, begin, now;
        QueryPerformanceFrequency(&frequency);
        QueryThreadCycleTime(GetCurrentThread(), &a);
        QueryPerformanceCounter(&begin);
        do
            QueryPerformanceCounter(&now);
        while (now.QuadPart - begin.QuadPart < frequency.QuadPart / 50);
        QueryThreadCycleTime(GetCurrentThread(), &b);
        return (b - a) / 20000.0;
    }();
    ULONG64 cycles;
    if (!thread)
        return 0;
    QueryThreadCycleTime(thread, &cycles);
    return cycles / cyclesPerMicrosecond;
#else
    timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
#endif
}

double threadCpuTime()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    return threadCpuTime(GetCurrentThread());
#else
    return threadCpuTime(nullptr);
#endif
}

double processCpuTime()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    auto value = [](const FILETIME& t) { return ((static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10.0; };
    return value(kernel) + value(user);
#else
    timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
#endif
}

// Time the main thread spent in the driver's SwapBuffers. A driver may wait there for the GPU or the display by spinning,
// which says nothing about the engine, so it is left out of the CPU time.
double s_swapCpuTime = 0;
// The part of it that is the driver's own work. Only meaningful while s_drainGpu is set, when nothing is left to wait for.
double s_showCpuTime = 0;

// When a scene keeps the GPU busy, a driver can also spin in any other call until its queue has room. With this set the GPU
// is waited for right after SwapBuffers, so that no other call has to wait. Only used while CPU time is measured.
bool s_drainGpu = false;

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
decltype(&SwapBuffers) s_swapBuffers = nullptr;
DWORD s_mainThread = 0;

/** When a frame was shown, in ticks of the performance counter. */
struct Shown
{
    long long firstCall, begin, end;
};
std::vector<Shown> s_shown;
bool s_recordsShown = false;
double s_otherSwapCpuTime = 0;

BOOL WINAPI timedSwapBuffers(HDC context)
{
    LARGE_INTEGER shownBegin, shownEnd;
    auto& firstCall = GLProbe::s_sides[GetCurrentThreadId() != s_mainThread].firstCall;
    QueryPerformanceCounter(&shownBegin);
    if (GetCurrentThreadId() != s_mainThread)
    {
        const double begin = threadCpuTime();
        const BOOL result = s_swapBuffers(context);
        s_otherSwapCpuTime += threadCpuTime() - begin;
        QueryPerformanceCounter(&shownEnd);
        if (s_recordsShown)
            s_shown.push_back({firstCall.QuadPart, shownBegin.QuadPart, shownEnd.QuadPart});
        firstCall.QuadPart = 0;
        return result;
    }
    const double begin = threadCpuTime();
    const BOOL result = s_swapBuffers(context);
    s_showCpuTime += threadCpuTime() - begin;
    static const auto finish = reinterpret_cast<void(WINAPI*)()>(GetProcAddress(GetModuleHandleA("opengl32.dll"), "glFinish"));
    if (s_drainGpu)
        finish();
    s_swapCpuTime += threadCpuTime() - begin;
    QueryPerformanceCounter(&shownEnd);
    if (s_recordsShown)
        s_shown.push_back({firstCall.QuadPart, shownBegin.QuadPart, shownEnd.QuadPart});
    return result;
}

// Every engine version calls SwapBuffers through the import table of this program, so all are measured alike.
void measureSwapBuffers()
{
    s_mainThread = GetCurrentThreadId();
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    auto base = reinterpret_cast<BYTE*>(GetModuleHandle(nullptr));
    auto headers = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto imports = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    const auto original = reinterpret_cast<ULONG_PTR>(GetProcAddress(GetModuleHandleA("gdi32.dll"), "SwapBuffers"));
    for (; imports->Name; ++imports)
    {
        for (auto entry = reinterpret_cast<ULONG_PTR*>(base + imports->FirstThunk); *entry; ++entry)
        {
            if (*entry != original)
                continue;
            DWORD protection;
            VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &protection);
            s_swapBuffers = reinterpret_cast<decltype(&SwapBuffers)>(original);
            *entry = reinterpret_cast<ULONG_PTR>(&timedSwapBuffers);
            VirtualProtect(entry, sizeof(*entry), protection, &protection);
        }
    }
    if (!s_swapBuffers)
        cocos2d::log("[golden] SwapBuffers was not found, its time is part of the CPU time");
}
#else
void measureSwapBuffers() {}
#endif

/** Until everything that was recorded is executed. */
void waitForRenderThread()
{
#if __has_include("renderer/backend/SurfaceHost.h")
    RenderRegression::waitForRenderThread();
#endif
}

class Session
{
public:
    Session()
    : _bench(GoldenRunner::option("CC_GOLDEN_MODE", "capture") == "bench")
    , _findsLeaks(GoldenRunner::option("CC_GOLDEN_MODE", "capture") == "leaks")
    , _out(GoldenRunner::option("CC_GOLDEN_OUT", "."))
    , _start(atoi(GoldenRunner::option("CC_GOLDEN_START", "0").c_str()))
    , _frames(atoi(GoldenRunner::option("CC_GOLDEN_FRAMES", _bench ? "400" : _findsLeaks ? "6" : "30").c_str()))
    {
        sscanf(GoldenRunner::option("CC_GOLDEN_SHARD", "0/1").c_str(), "%d/%d", &_shard, &_shards);
        auto filter = GoldenRunner::option("CC_GOLDEN_FILTER", "");
        for (size_t pos = 0; pos < filter.size();)
        {
            auto end = filter.find(',', pos);
            if (end == std::string::npos)
                end = filter.size();
            if (end > pos)
                _filters.push_back(filter.substr(pos, end - pos));
            pos = end + 1;
        }
        auto file = _out + "/result_" + std::to_string(_shard) + ".txt";
        _result = fopen(file.c_str(), "a");
    }
    ~Session()
    {
#if COCOS2D_VERSION >= 0x00040000
        log("info %s, %s\n", backend::Device::getInstance()->getDeviceInfo()->getVersion(), backend::Device::getInstance()->getDeviceInfo()->getRenderer());
#if defined(CC_USE_VULKAN)
        if (GoldenRunner::option("CC_GOLDEN_CHECK", "0") == "1")
            log("info %s\n", VKChecker::describeWork().c_str());
        if (Renderer::getActiveRenderBackend() == RenderBackend::VULKAN)
            log("info %s\n", RenderRegression::describeVulkan().c_str());
#endif
#endif
        log("end\n");
        if (_result)
            fclose(_result);
    }

    bool bench() const { return _bench; }
    int count() const { return _count; }

    // Every case is counted, so an index means the same case in every build and every shard.
    /** Shows a case several times. The first times may load what is kept, after that nothing new may stay. */
    std::string findLeaks(const std::function<Scene*()>& create, const std::function<void(Scene*)>& prepare)
    {
        const auto director = Director::getInstance();
        // Another descriptor set is made when the GPU still uses the free ones, so it only is a leak if it goes on.
        const std::string reused = "Vulkan DescriptorSet";
        bool hasGrown = false;
        std::map<std::string, int> before;
        std::string problem;
        const int rounds = std::max(2, atoi(GoldenRunner::option("CC_GOLDEN_ROUNDS", "4").c_str()));
        for (int round = 0; round < rounds; ++round)
        {
            resetRandom();
            auto scene = create();
            if (!scene)
                return "";
            if (prepare)
                prepare(scene);
            director->replaceScene(scene);
            runFrames(_frames);
            for (int i = 0; i < 600 && dynamic_cast<TransitionScene*>(director->getRunningScene()); ++i)
                runFrames(1);
            director->replaceScene(Scene::create());
            runFrames(3);
            // Images the case was still loading would be counted in the next round. They arrive in the order of the requests.
            const std::string lastImage = "Images/ball.png";
            bool hasArrived = false;
            director->getTextureCache()->removeTextureForKey(lastImage);
            director->getTextureCache()->addImageAsync(lastImage, [&](Texture2D*) { hasArrived = true; });
            while (!hasArrived)
                runFrames(1);
            SpriteFrameCache::getInstance()->removeUnusedSpriteFrames();
            director->getTextureCache()->removeUnusedTextures();
            runFrames(3);
            auto after = RenderRegression::listResources();
#ifdef CC_USE_VULKAN
            // Empty blocks of memory are kept for two seconds in case they are needed again.
            if (round == rounds - 1 && !VKChecker::countObjects().empty())
                runFrames(130);
            for (const auto& item : VKChecker::countObjects())
                after[item.first] = item.second;
#endif
            problem.clear();
            const bool isGrowing = after[reused] > before[reused];
            for (const auto& item : after)
                if (item.second > before[item.first] && (item.first != reused || hasGrown))
                    problem += (problem.empty() ? "" : ", ") + std::to_string(item.second - before[item.first]) + " more: " + item.first;
            hasGrown = isGrowing;
            before = std::move(after);
        }
        return problem;
    }

    void runCase(const std::string& name, const std::function<Scene*()>& create, const std::function<void(Scene*)>& prepare)
    {
        const int index = _index++;
        if (index < _start || index % _shards != _shard || !selected(name))
            return;
        // These cover the whole screen and stay there, which stops whoever is working at the machine.
        if (name.find("/WindowTestFullscreen") != std::string::npos && GoldenRunner::option("CC_GOLDEN_FULLSCREEN", "0") != "1")
        {
            log("skip %d %s\n", index, name.c_str());
            return;
        }
        log("begin %d %s\n", index, name.c_str());
        if (_findsLeaks)
        {
            const auto problem = findLeaks(create, prepare);
            log("%s %d %s%s%s\n", problem.empty() ? "pass" : "fail", index, name.c_str(), problem.empty() ? "" : ": ", problem.c_str());
            ++_count;
            return;
        }
        resetRandom();
        failVulkan(index);
        auto director = Director::getInstance();
        auto scene = create();
        if (!scene)
        {
            log("skip %d %s\n", index, name.c_str());
            return;
        }
        if (prepare)
            prepare(scene);
        director->replaceScene(scene);
        if (_bench)
            measure(index, name);
        else
            capture(index, name);
        ++_count;
#if COCOS2D_DEBUG > 0
        // Replacing a transition halfway leaves its new scene running, which the engine asserts against.
        for (int i = 0; i < 600 && dynamic_cast<TransitionScene*>(director->getRunningScene()); ++i)
            runFrames(1);
#endif
        director->replaceScene(Scene::create());
        runFrames(2);
    }

    /** One line for all pictures of a scene, and a line for each of them to find the first that differs. */
    void runFuzzScene(int seed)
    {
        const auto name = "Fuzz/Scene" + std::to_string(seed);
        const int index = _index++;
        if (index < _start || index % _shards != _shard || !selected(name))
            return;
        log("begin %d %s\n", index, name.c_str());
        resetRandom();
        // Where a letter is in its texture depends on the texts shown before, and changes how its edges are filtered.
        FontAtlasCache::purgeCachedData();
        unsigned long long hash = 0;
        int width = 0, height = 0;
        RenderFuzz::runScene(seed, [&](int step) {
            std::vector<unsigned char> pixels;
            if (!capturePixels(pixels, width, height))
                return;
            const auto stepHash = hashPixels(pixels);
            hash = hash * 1099511628211ull + stepHash;
            log("step %d %s.%d %016llx\n", index, name.c_str(), step, stepHash);
            if (_save)
                save(pixels, width, height, index, name + "." + std::to_string(step));
        });
        reportVulkan(index, name);
        log("ok %d %s %dx%d %016llx\n", index, name.c_str(), width, height, hash);
        ++_count;
        Director::getInstance()->replaceScene(Scene::create());
        runFrames(2);
    }

    /** A text instead of a picture. */
    void runTrace(const std::string& name, const std::function<std::string()>& run)
    {
        const int index = _index++;
        if (index < _start || index % _shards != _shard || !selected(name))
            return;
        log("begin %d %s\n", index, name.c_str());
        resetRandom();
        const auto trace = run();
        const std::vector<unsigned char> bytes(trace.begin(), trace.end());
        reportVulkan(index, name);
        log("ok %d %s 1x1 %016llx\n", index, name.c_str(), hashPixels(bytes));
        if (_save)
        {
            auto file = fopen((_out + "/" + safeName(name) + ".txt").c_str(), "wb");
            if (file)
            {
                fwrite(trace.data(), 1, trace.size(), file);
                fclose(file);
            }
        }
        ++_count;
    }

    void runCheck(const std::string& name, const std::function<std::string()>& run)
    {
        const int index = _index++;
        if (index < _start || index % _shards != _shard || !selected(name))
            return;
        log("begin %d %s\n", index, name.c_str());
        resetRandom();
        const auto problem = run();
        reportVulkan(index, name);
        if (problem.empty())
            log("pass %d %s\n", index, name.c_str());
        else
            log("fail %d %s: %s\n", index, name.c_str(), problem.c_str());
        ++_count;
        Director::getInstance()->replaceScene(Scene::create());
        runFrames(2);
    }

    /**
     * How many sprites of the test case Renderer/NonBatchSprites can be drawn at 60 and at 30 frames per second. Their
     * textures alternate, so each is a draw call. The case itself follows the clock of the director, which stands still here.
     * @param largestScale 0.8 as in the case. There the sprites cover each other many times and the GPU can be the limit,
     *                     tiny ones only cost CPU time.
     */
    void runLimit(const std::string& name, float largestScale)
    {
        const int index = _index++;
        if (index < _start || index % _shards != _shard || !selected(name))
            return;
        log("begin %d %s\n", index, name.c_str());
        resetRandom();
        auto scene = Scene::create();
        Director::getInstance()->replaceScene(scene);
        measureSwapBuffers();

        std::mt19937 random(1);
        const auto next = [&random] { return random() / 4294967296.0f; };
        const auto size = Director::getInstance()->getWinSize();
        std::vector<Sprite*> sprites;
        double cpuTime = 0;
        const auto frameTime = [&](size_t count) {
            while (sprites.size() > count)
            {
                sprites.back()->removeFromParent();
                sprites.pop_back();
            }
            while (sprites.size() < count)
            {
                auto sprite = Sprite::create(sprites.size() % 2 ? "Images/grossini_dance_01.png" : "Images/grossini_dance_05.png");
                sprite->setScale((next() * 0.75f + 0.25f) * largestScale);
                const float x = next(), y = next();
                sprite->setPosition(x * size.width, y * size.height);
                sprite->runAction(RepeatForever::create(RotateBy::create(1, 45)));
                scene->addChild(sprite);
                sprites.push_back(sprite);
            }
            runFrames(8);
            std::vector<double> times, cpu;
            for (int i = 0; i < 25; ++i)
            {
                const auto begin = std::chrono::steady_clock::now();
                Director::getInstance()->mainLoop(FIXED_DT);
                showFrame();
                times.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count());
            }
            s_drainGpu = true;
            for (int i = 0; i < 9; ++i)
            {
                const double cpuBegin = threadCpuTime(), swapBegin = s_swapCpuTime;
                Director::getInstance()->mainLoop(FIXED_DT);
                cpu.push_back(threadCpuTime() - cpuBegin - (s_swapCpuTime - swapBegin));
                showFrame();
            }
            s_drainGpu = false;
            std::sort(times.begin(), times.end());
            std::sort(cpu.begin(), cpu.end());
            cpuTime = cpu[cpu.size() / 2];
            return times[times.size() / 2];
        };

        if (GoldenRunner::option("CC_GOLDEN_PACED", "0") != "0")
        {
            frameTime(atoi(GoldenRunner::option("CC_GOLDEN_COUNT", "10000").c_str()));
            runPaced(index, name);
            return;
        }

        if (GoldenRunner::option("CC_GOLDEN_CURVE", "0") == "1")
        {
            // For a chart: how long a frame lasts with so many. The average, because with vertical sync frames can take one and two refreshes in turn.
            for (const size_t count : {1000, 5000, 10000, 15000, 20000, 25000, 30000, 40000})
            {
                const auto only = atoi(GoldenRunner::option("CC_GOLDEN_COUNT", "0").c_str());
                if (only && static_cast<int>(count) != only)
                    continue;
                frameTime(count);
                const int frames = 90;
                const auto begin = std::chrono::steady_clock::now();
                for (int i = 0; i < frames; ++i)
                {
                    Director::getInstance()->mainLoop(FIXED_DT);
                    showFrame();
                }
                const auto time = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count() / frames;
                log("curve %d %s count=%d frame=%.0f main-cpu=%.0f us\n", index, name.c_str(), static_cast<int>(count), time, cpuTime);
            }
            ++_count;
            Director::getInstance()->replaceScene(Scene::create());
            runFrames(2);
            return;
        }

        size_t limits[2] = {0};
        double cpuTimes[2] = {0};
        size_t low = 0, high = 500;
        for (int i = 0; i < 2; ++i)
        {
            const double target = i == 0 ? 1e6 / 60 : 1e6 / 30;
            while (high < 200000 && frameTime(high) < target)
            {
                low = high;
                high *= 2;
            }
            while (high - low > high / 50)
            {
                const size_t middle = (low + high) / 2;
                if (frameTime(middle) < target)
                {
                    low = middle;
                    cpuTimes[i] = cpuTime;
                }
                else
                {
                    high = middle;
                }
            }
            limits[i] = low;
        }
        log("limit %d %s 60fps=%d main-cpu=%.0f | 30fps=%d main-cpu=%.0f us\n", index, name.c_str(), static_cast<int>(limits[0]), cpuTimes[0], static_cast<int>(limits[1]), cpuTimes[1]);
        ++_count;
        Director::getInstance()->replaceScene(Scene::create());
        runFrames(2);
    }

private:
    bool selected(const std::string& name) const
    {
        if (_filters.empty())
            return true;
        // Isolated checks use an exact name. Keep substring matching for interactive runs.
        return std::any_of(_filters.begin(), _filters.end(), [&](const std::string& f) {
            return f.front() == '=' ? f.compare(1, std::string::npos, name) == 0 : name.find(f) != std::string::npos;
        });
    }

    void capture(int index, const std::string& name)
    {
        int frames = _frames;
#if __has_include("renderer/backend/SurfaceHost.h")
        if (GoldenRunner::option("CC_GOLDEN_LOSE_CONTEXT", "0") == "1")
        {
            // The picture has to be the one of a run without this.
            runFrames(_frames / 2);
            failVulkan(-1);
            if (!RenderRegression::loseContext())
            {
                log("fail %d %s: this build cannot restore a lost context, see CC_ENABLE_CACHE_TEXTURE_DATA\n", index, name.c_str());
                return;
            }
            frames -= _frames / 2;
        }
#endif
        runFrames(frames);
        std::vector<unsigned char> pixels;
        int width = 0, height = 0;
        if (!capturePixels(pixels, width, height))
        {
            log("nocapture %d %s\n", index, name.c_str());
            return;
        }
        reportVulkan(index, name);
        log("ok %d %s %dx%d %016llx\n", index, name.c_str(), width, height, hashPixels(pixels));
        if (_save)
            save(pixels, width, height, index, name);
    }

    void save(const std::vector<unsigned char>& pixels, int width, int height, int index, const std::string& name)
    {
        char file[512];
        snprintf(file, sizeof(file), "%s/%04d_%s.png", _out.c_str(), index, safeName(name).c_str());
        auto image = new Image();
        image->initWithRawData(pixels.data(), pixels.size(), width, height, 8);
        image->saveToFile(file, GoldenRunner::option("CC_GOLDEN_SAVE", "1") != "2"); // 2: with alpha, which the screen does not show
        image->release();
    }

    // For measuring power: the same work in the same time, 60 frames per second, no matter how fast it could be.
    bool runPaced(int index, const std::string& name)
    {
        using Clock = std::chrono::steady_clock;
        const auto pacedFrames = atoi(GoldenRunner::option("CC_GOLDEN_PACED", "0").c_str());
        if (!pacedFrames)
            return false;
        auto next = Clock::now();
        int late = 0;
        const auto run = [&](int count) {
            for (int i = 0; i < count; ++i)
            {
                runFrame();
                next += std::chrono::microseconds(16667);
                const auto now = Clock::now();
                if (now > next)
                {
                    ++late;
                    next = now;
                }
                std::this_thread::sleep_until(next);
            }
        };
        run(180);
        late = 0;
        log("paced begin %d %s\n", index, name.c_str());
        const double cpuBegin = processCpuTime();
        const auto begin = Clock::now();
        run(pacedFrames);
        const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
        log("paced end %d %s process-cpu avg=%.0f us late=%d fps=%.1f\n", index, name.c_str(), (processCpuTime() - cpuBegin) / pacedFrames, late, pacedFrames / seconds);
        return true;
    }

    /** The cores of a phone differ in speed, and which ones are used differs from start to start. This keeps every thread on some of them. */
    void useCores()
    {
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
        const auto mask = std::strtoul(GoldenRunner::option("CC_GOLDEN_CORES", "0").c_str(), nullptr, 16);
        if (!mask)
            return;
        cpu_set_t cores;
        CPU_ZERO(&cores);
        for (int core = 0; core < 32; ++core)
            if (mask & (1ul << core))
                CPU_SET(core, &cores);
        int failed = 0;
        if (auto tasks = opendir("/proc/self/task"))
        {
            while (auto task = readdir(tasks))
                if (const int id = std::atoi(task->d_name))
                    failed += sched_setaffinity(id, sizeof(cores), &cores) != 0;
            closedir(tasks);
        }
        log("cores %lx failed=%d now on %d\n", mask, failed, sched_getcpu());
#endif
    }

    void measure(int index, const std::string& name)
    {
        using Clock = std::chrono::steady_clock;
        useCores();
        runFrames(60);
        if (runPaced(index, name))
            return;
        measureSwapBuffers();
        std::vector<double> times, cpu;
        const double processBegin = processCpuTime(), threadBegin = threadCpuTime();
        auto director = Director::getInstance();
        // A profiler wants nothing but the part where CPU time is measured.
        const bool cpuOnly = GoldenRunner::option("CC_GOLDEN_CPU_ONLY", "0") == "1";
        for (int i = 0; i < (cpuOnly ? 1 : _frames); ++i)
        {
            auto begin = Clock::now();
            director->mainLoop(FIXED_DT);
            showFrame();
            times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - begin).count());
        }
        const double processPerFrame = (processCpuTime() - processBegin) / _frames;
        // A driver may put off work until the buffers are swapped, so this is measured with it and without waiting for the GPU.
        const double threadPerFrame = (threadCpuTime() - threadBegin) / _frames;
        s_drainGpu = true;
        runFrames(3);
        const double showBegin = s_showCpuTime;
        for (int i = 0; i < _frames; ++i)
        {
            const double cpuBegin = threadCpuTime(), swapBegin = s_swapCpuTime;
            director->mainLoop(FIXED_DT);
            cpu.push_back(threadCpuTime() - cpuBegin - (s_swapCpuTime - swapBegin));
            showFrame();
        }
        const double showPerFrame = (s_showCpuTime - showBegin) / _frames;
        s_drainGpu = false;
        if (GoldenRunner::option("CC_GOLDEN_TRACE", "0") == "1")
        {
            // Every frame in the order they were shown, to see where it stutters.
            std::string text;
            for (double time : times)
                text += std::to_string(static_cast<int>(time)) + "\n";
            FileUtils::getInstance()->writeStringToFile(text, _out + "/trace_" + safeName(name) + ".txt");
        }
        std::sort(times.begin(), times.end());
        std::sort(cpu.begin(), cpu.end());
        auto at = [&](double q) { return times[static_cast<size_t>((times.size() - 1) * q)]; };
        log("bench %d %s draws=%d verts=%d frame med=%.0f p95=%.0f p99=%.0f max=%.0f | main-cpu med=%.0f | process-cpu avg=%.0f us | main thread in SwapBuffers avg=%.0f us | whole main thread avg=%.0f us\n", index, name.c_str(),
            static_cast<int>(director->getRenderer()->getDrawnBatches()), static_cast<int>(director->getRenderer()->getDrawnVertices()),
            at(0.5), at(0.95), at(0.99), at(1.0), cpu[cpu.size() / 2], processPerFrame, showPerFrame, threadPerFrame);
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
        if (GoldenRunner::option("CC_GOLDEN_PROBE", "0") == "1")
            probe(name, cpu[cpu.size() / 2]);
#endif
    }

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    /** Looks closer at the scene that is shown: which OpenGL calls a frame makes, where its time goes, and what overlaps. */
    void probe(const std::string& name, double cpuTime)
    {
        const auto director = Director::getInstance();
        const auto median = [](std::vector<double>& values) {
            std::sort(values.begin(), values.end());
            return values.empty() ? 0.0 : values[values.size() / 2];
        };
        static double overheadInside = 0, overheadOutside = 0;
        GLProbe::install();
        if (!overheadOutside)
            GLProbe::measureOverhead(overheadInside, overheadOutside);

        // Every call of a few frames.
        waitForRenderThread();
        GLProbe::s_file = fopen((_out + "/gl_" + safeName(name) + ".txt").c_str(), "w");
        const int loggedFrames = name == "Workload/Streaming" ? 60 : 3; // It loads an image every 20 frames.
        for (int i = 0; i < loggedFrames; ++i)
        {
            fprintf(GLProbe::s_file, "frame %d\n", i);
            GLProbe::s_mode = GLProbe::Mode::LOG;
            runFrames(1);
            waitForRenderThread();
            GLProbe::s_mode = GLProbe::Mode::OFF;
        }
        fclose(GLProbe::s_file);
        GLProbe::s_file = nullptr;
#if __has_include("renderer/backend/SurfaceHost.h")
        {
            // What the frame packet contains right before it is shown.
            std::string packet;
            auto listener = director->getEventDispatcher()->addCustomEventListener(Director::EVENT_AFTER_DRAW, [&packet](EventCustom*) { packet = RenderRegression::describePacket(); });
            runFrames(1);
            director->getEventDispatcher()->removeEventListener(listener);
            if (auto file = fopen((_out + "/packet_" + safeName(name) + ".txt").c_str(), "w"))
            {
                fputs(packet.c_str(), file);
                fclose(file);
            }
        }
#endif

        // Where the time goes. The GPU is waited for after every frame, so no call has to wait for it.
        auto& main = GLProbe::s_sides[0];
        auto& other = GLProbe::s_sides[1];
        double updateBegin = 0, update = 0;
        unsigned long long updateTicks = 0;
        unsigned int updateCalls = 0;
        const auto dispatcher = director->getEventDispatcher();
        const auto calls = [&](unsigned int count) { return count * overheadOutside; };
        auto beforeUpdate = dispatcher->addCustomEventListener(Director::EVENT_BEFORE_UPDATE, [&](EventCustom*) {
            updateTicks = main.ticks;
            updateCalls = main.calls;
            updateBegin = threadCpuTime();
        });
        auto afterUpdate = dispatcher->addCustomEventListener(Director::EVENT_AFTER_UPDATE, [&](EventCustom*) {
            update = threadCpuTime() - updateBegin;
            updateTicks = main.ticks - updateTicks;
            updateCalls = main.calls - updateCalls;
        });
        s_drainGpu = true;
        GLProbe::s_mode = GLProbe::Mode::TIME;
        runFrames(3);
        waitForRenderThread();
        const auto otherThread = GLProbe::s_otherThread ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GLProbe::s_otherThread) : nullptr;
        std::vector<double> updates, drivers, totals, others, otherDrivers, callCounts;
        for (int i = 0; i < _frames; ++i)
        {
            main.ticks = other.ticks = 0;
            main.calls = other.calls = 0;
            s_otherSwapCpuTime = 0;
            const double otherBegin = threadCpuTime(otherThread), begin = threadCpuTime(), swapBegin = s_swapCpuTime;
            director->mainLoop(FIXED_DT);
            const double total = threadCpuTime() - begin - (s_swapCpuTime - swapBegin);
            waitForRenderThread();
            const double updateDriver = updateTicks / GLProbe::ticksPerMicrosecond() - updateCalls * overheadInside;
            updates.push_back(update - updateDriver - calls(updateCalls));
            drivers.push_back(main.ticks / GLProbe::ticksPerMicrosecond() - main.calls * overheadInside);
            totals.push_back(total - calls(main.calls));
            others.push_back(threadCpuTime(otherThread) - otherBegin - s_otherSwapCpuTime - calls(other.calls));
            otherDrivers.push_back(other.ticks / GLProbe::ticksPerMicrosecond() - other.calls * overheadInside);
            callCounts.push_back(main.calls + other.calls);
        }
        s_drainGpu = false;
        dispatcher->removeEventListener(beforeUpdate);
        dispatcher->removeEventListener(afterUpdate);
        if (otherThread)
            CloseHandle(otherThread);

        // What the two threads do at the same time, as fast as it goes.
        runFrames(20);
        waitForRenderThread();
        s_shown.clear();
        s_recordsShown = true;
        LARGE_INTEGER frequency, now;
        QueryPerformanceFrequency(&frequency);
        struct Frame
        {
            long long begin, updateBegin, end; ///< What is before the update is waiting for the render thread.
        };
        std::vector<Frame> frames;
        long long updateBeginTime = 0;
        auto updateListener = dispatcher->addCustomEventListener(Director::EVENT_BEFORE_UPDATE, [&](EventCustom*) {
            LARGE_INTEGER time;
            QueryPerformanceCounter(&time);
            updateBeginTime = time.QuadPart;
        });
        for (int i = 0; i < 40; ++i)
        {
            main.firstCall.QuadPart = 0;
            QueryPerformanceCounter(&now);
            const auto begin = now.QuadPart;
            director->mainLoop(FIXED_DT);
            QueryPerformanceCounter(&now);
            frames.push_back({begin, updateBeginTime, now.QuadPart});
        }
        dispatcher->removeEventListener(updateListener);
        waitForRenderThread();
        s_recordsShown = false;
        GLProbe::s_mode = GLProbe::Mode::OFF;
        const auto since = [&](long long time) { return frames.empty() ? 0.0 : (time - frames[0].begin) * 1e6 / frequency.QuadPart; };

        auto file = fopen((_out + "/probe_" + safeName(name) + ".json").c_str(), "w");
        fprintf(file, "{\"cpu\": %.1f, \"hooked\": %.1f, \"update\": %.1f, \"driver\": %.1f, \"calls\": %.0f, \"render\": %.1f, \"renderDriver\": %.1f, \"overhead\": [%.4f, %.4f],\n\"frames\": [",
            cpuTime, median(totals), median(updates), median(drivers), median(callCounts), median(others), median(otherDrivers), overheadInside, overheadOutside);
        for (size_t i = 0; i < frames.size(); ++i)
            fprintf(file, "%s[%.1f, %.1f, %.1f]", i ? ", " : "", since(frames[i].begin), since(frames[i].updateBegin), since(frames[i].end));
        fprintf(file, "],\n\"shown\": [");
        for (size_t i = 0; i < s_shown.size(); ++i)
            fprintf(file, "%s[%.1f, %.1f, %.1f]", i ? ", " : "", since(s_shown[i].firstCall), since(s_shown[i].begin), since(s_shown[i].end));
        fprintf(file, "]}\n");
        fclose(file);
    }
#endif

    /** With CC_GOLDEN_OUT_OF_MEMORY=n one of n calls that create something fails, until the context is lost. -1 ends that. */
    void failVulkan(int index)
    {
#if COCOS2D_VERSION >= 0x00040000 && defined(CC_USE_VULKAN)
        static const int interval = atoi(GoldenRunner::option("CC_GOLDEN_OUT_OF_MEMORY", "0").c_str());
        if (interval > 0)
            VKChecker::failSometimes(index < 0 ? 0 : interval, index < 0 ? 0 : index);
#endif
    }

    /** What VKChecker found while this case ran, see CC_GOLDEN_CHECK. */
    void reportVulkan(int index, const std::string& name)
    {
#if COCOS2D_VERSION >= 0x00040000 && defined(CC_USE_VULKAN)
        for (const auto& problem : VKChecker::takeErrors())
            log("fail %d %s: %s\n", index, name.c_str(), problem.c_str());
#endif
    }

    // Flushed per line: after a crash the driver script reads the last "begin" to know where to resume.
    void log(const char* format, ...)
    {
        char text[1024];
        va_list args;
        va_start(args, format);
        vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        cocos2d::log("[golden] %s", text);
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
        ++s_progress;
#endif
        if (_result)
        {
            fputs(text, _result);
            fflush(_result);
        }
    }

    bool _bench;
    bool _findsLeaks;
    const bool _save = GoldenRunner::option("CC_GOLDEN_SAVE", "1") != "0";
    std::string _out;
    int _start;
    int _frames;
    int _shard = 0;
    int _shards = 1;
    int _index = 0;
    int _count = 0;
    std::vector<std::string> _filters;
    FILE* _result = nullptr;
};

} // namespace

std::string GoldenRunner::option(const char* name, const std::string& fallback)
{
    if (auto value = getenv(name))
        return value;
    static const auto config = loadConfigFile();
    auto found = config.find(name);
    return found == config.end() ? fallback : found->second;
}

bool GoldenRunner::isRequested()
{
    return !option("CC_GOLDEN_MODE", "").empty();
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
/** Writes to stderr what a thread is doing. SymInitialize() has to be called before. */
void printStack(HANDLE thread, CONTEXT context)
{
    const auto process = GetCurrentProcess();
    STACKFRAME64 frame = {};
#ifdef _M_IX86
    const DWORD machine = IMAGE_FILE_MACHINE_I386;
    frame.AddrPC.Offset = context.Eip;
    frame.AddrFrame.Offset = context.Ebp;
    frame.AddrStack.Offset = context.Esp;
#else
    const DWORD machine = IMAGE_FILE_MACHINE_AMD64;
    frame.AddrPC.Offset = context.Rip;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrStack.Offset = context.Rsp;
#endif
    frame.AddrPC.Mode = frame.AddrFrame.Mode = frame.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 40 && StackWalk64(machine, process, thread, &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr); ++i)
    {
        alignas(SYMBOL_INFO) char memory[sizeof(SYMBOL_INFO) + 256] = {};
        auto symbol = reinterpret_cast<SYMBOL_INFO*>(memory);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        IMAGEHLP_LINE64 line = {sizeof(IMAGEHLP_LINE64)};
        DWORD column = 0;
        const bool hasName = SymFromAddr(process, frame.AddrPC.Offset, nullptr, symbol);
        const bool hasLine = SymGetLineFromAddr64(process, frame.AddrPC.Offset, &column, &line);
        fprintf(stderr, "[golden]   %s %s:%lu\n", hasName ? symbol->Name : "?", hasLine ? line.FileName : "", hasLine ? line.LineNumber : 0);
    }
}

/** Ends the program when a case makes no progress, and tells before what every thread is waiting for. */
void watchForHang()
{
    std::thread([] {
        const auto limit = std::chrono::seconds(atoi(GoldenRunner::option("CC_GOLDEN_HANG", "25").c_str())); // less than golden_runner.py waits
        auto last = s_progress.load();
        auto since = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - since < limit)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const auto current = s_progress.load();
            if (current == last && current != 0)
                continue;
            last = current;
            since = std::chrono::steady_clock::now();
        }
        SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
        const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 entry = {sizeof(THREADENTRY32)};
        for (BOOL found = Thread32First(snapshot, &entry); found; found = Thread32Next(snapshot, &entry))
        {
            if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId())
                continue;
            const auto thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
            CONTEXT context = {};
            context.ContextFlags = CONTEXT_FULL;
            if (thread && SuspendThread(thread) != static_cast<DWORD>(-1))
            {
                const bool isKnown = GetThreadContext(thread, &context) != 0;
                ResumeThread(thread); // It hangs anyway, and it may hold a lock that is needed here.
                fprintf(stderr, "[golden] no progress, thread %lu\n", entry.th32ThreadID);
                if (isKnown)
                    printStack(thread, context);
            }
        }
        fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 0xdead);
    }).detach();
}

// Writes where the program crashed, as nobody attaches a debugger to a test run.
static LONG WINAPI reportCrash(EXCEPTION_POINTERS* info)
{
    static bool isReported = false;
    const auto code = info->ExceptionRecord->ExceptionCode;
    if (isReported || (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_BREAKPOINT && code != EXCEPTION_ILLEGAL_INSTRUCTION))
        return EXCEPTION_CONTINUE_SEARCH;
    isReported = true;
    const auto process = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
    SymInitialize(process, nullptr, TRUE);
    fprintf(stderr, "[golden] crash %#lx\n", code);
    printStack(GetCurrentThread(), *info->ContextRecord);
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void GoldenRunner::hideWindow()
{
#ifdef CC_PLATFORM_PC
    // glfwInit returns at once when GLViewImpl calls it again, so the hint survives until the window is created.
    glfwInit();
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    // A failed assertion or a crash ends the program at once and shows no dialog, which nobody would answer.
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(1, reportCrash);
    if (!IsDebuggerPresent() && GoldenRunner::option("CC_GOLDEN_MODE", "") != "bench")
        watchForHang();
#ifdef _DEBUG
    for (int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT})
    {
        _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
    }
#endif
    // Windows may run a program without a visible window at a lower speed, which would falsify the times.
    struct
    {
        ULONG version = 1, controlMask = 1, stateMask = 0; // PROCESS_POWER_THROTTLING_STATE: never throttle the execution speed
    } throttling;
    const int processPowerThrottling = 4;
    using SetInformation = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    auto setInformation = reinterpret_cast<SetInformation>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation"));
    if (!setInformation || !setInformation(GetCurrentProcess(), processPowerThrottling, &throttling, sizeof(throttling)))
        cocos2d::log("[golden] the execution speed may be throttled");
#endif
#endif
}

void GoldenRunner::disableVerticalSync(GLView* view)
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    if (option("CC_GOLDEN_WINDOW", "") == "faint")
    {
        // On the screen for the system, but nobody notices it: almost transparent, clicks go through and it never gets the focus.
        const auto window = view->getWin32Window();
        SetWindowLongPtr(window, GWL_EXSTYLE, GetWindowLongPtr(window, GWL_EXSTYLE) | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
        SetLayeredWindowAttributes(window, 0, 3, LWA_ALPHA);
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
#endif
#ifdef CC_PLATFORM_PC
    if (option("CC_GOLDEN_VSYNC", "0") != "1")
#if COCOS2D_VERSION >= 0x00040000 && defined(CC_USE_VULKAN)
        static_cast<GLViewImpl*>(view)->setSwapInterval(0);
#else
        glfwSwapInterval(0);
#endif
#endif
}

void GoldenRunner::drawUpright(GLView* view)
{
#if defined(CC_PLATFORM_PC) && COCOS2D_VERSION >= 0x00040000 && !defined(CC_USE_METAL)
    if (option("CC_GOLDEN_UPRIGHT", "0") != "1" || option("CC_GOLDEN_BACKEND", "") == "vulkan")
        return;
    // The executor takes what is bound now for the window. It is big enough for every size the cases choose.
    const GLsizei size = 4096;
    GLuint framebuffer = 0, color = 0, depth = 0;
    glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, size, size);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        exit(78);
#endif
}

void GoldenRunner::selectRenderThreadMode()
{
#if __has_include("renderer/backend/SurfaceHost.h")
    auto threads = option("CC_GOLDEN_THREADS", "");
    if (!threads.empty())
        Renderer::setRenderThreadMode(threads == "single" ? RenderThreadMode::SINGLE_THREADED : RenderThreadMode::MULTI_THREADED);
#ifdef CC_USE_VULKAN
    if (option("CC_GOLDEN_BACKEND", "") == "vulkan")
        Renderer::setRenderBackend(RenderBackend::VULKAN);
    VKChecker::configure(option("CC_GOLDEN_SOFTWARE", "0") == "1", atoi(option("CC_GOLDEN_VULKAN_FAILS", "0").c_str()), option("CC_GOLDEN_CHECK", "0") == "1", option("CC_GOLDEN_UPRIGHT", "0") == "1", option("CC_GOLDEN_MINIMAL", "0") == "1");
#endif
#endif
}

void GoldenRunner::runFrames(int count)
{
    ::runFrames(count);
}

bool GoldenRunner::captureFrame(std::vector<unsigned char>& pixels, int& width, int& height)
{
    return capturePixels(pixels, width, height);
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
void GoldenRunner::runWhenVisible()
{
    JniHelper::callStaticVoidMethod("org/cocos2dx/cpp_tests/AppActivity", "runTestsWhenVisible");
}

extern "C" JNIEXPORT void JNICALL Java_org_cocos2dx_cpp_1tests_AppActivity_nativeRunTests(JNIEnv*, jclass)
{
    GoldenRunner::run();
    _exit(0); // the Java side still runs, so static objects must not be destroyed
}
#endif

int GoldenRunner::run()
{
    auto director = Director::getInstance();
#if __has_include("renderer/backend/SurfaceHost.h")
    // Whether sprites with different textures share a draw call.
    director->getRenderer()->setMultiTextureBatchingEnabled(option("CC_GOLDEN_MERGE", "1") != "0");
    // Whether what stands still stays on the GPU.
    director->getRenderer()->setStillTrianglesKept(option("CC_GOLDEN_KEEP", "1") != "0");
    // With 0 the two threads never work at the same time, which shows what their overlap costs.
    director->getRenderer()->setMaxFramesAhead(atoi(option("CC_GOLDEN_AHEAD", "1").c_str()));
#endif
#if __has_include("renderer/backend/thread/PerformanceHint.h")
    // A run on a system without performance hints must not count as one with them.
    if (option("CC_GOLDEN_HINT", "0") == "1" && !director->getRenderer()->setPerformanceHintEnabled(true))
        exit(77);
#endif
    director->setDisplayStats(false);
    if (option("CC_GOLDEN_VSYNC", "0") != "1")
        disableAndroidVerticalSync();
#if COCOS2D_VERSION >= 0x00040000 && defined(CC_USE_VULKAN)
    // A run that fell back to OpenGL must not count as one with Vulkan.
    if (option("CC_GOLDEN_BACKEND", "") == "vulkan" && option("CC_GOLDEN_VULKAN_FAILS", "0") == "0" && Renderer::getActiveRenderBackend() != RenderBackend::VULKAN)
        exit(77);
#endif
    if (!director->getRunningScene())
        director->runWithScene(Scene::create());
    runFrames(2);

    if (option("CC_GOLDEN_DISTURB", "0") == "1")
        RenderRegression::disturbThreads(true);
    Session session;
    if (option("CC_GOLDEN_MODE", "") == "operations")
    {
        auto file = fopen((option("CC_GOLDEN_OUT", ".") + "/operations.txt").c_str(), "w");
        OperationBench::run([file](const std::string& line) {
            fprintf(file, "%s\n", line.c_str());
            fflush(file);
        });
        fclose(file);
        return 1;
    }
    for (auto& workload : workloads())
        session.runCase(std::string("Workload/") + workload.name, workload.create, nullptr);
    if (option("CC_GOLDEN_PROBE", "0") == "1")
        session.runCase("Workload/SmallInterface", smallInterface, nullptr);
#if HAS_SPINE_MODES
    if (option("CC_GOLDEN_SPINE", "0") != "0")
    {
        session.runCase("Workload/SpineExact", [] { return skeletons(spine::PlayMode::Exact); }, nullptr);
        session.runCase("Workload/SpineCached", [] { return skeletons(spine::PlayMode::Cached); }, nullptr);
        session.runCase("Workload/SpineGpuSkinned", [] { return skeletons(spine::PlayMode::GpuSkinned); }, nullptr);
        session.runCase("Workload/SpineGpuInstanced", [] { return skeletons(spine::PlayMode::GpuInstanced); }, nullptr);
    }
#endif
    if (session.bench())
    {
        session.runLimit("Limit/NonBatchSprites", 0.8f);
        session.runLimit("Limit/NonBatchTinySprites", 0.08f);
    }
    else
    {
        TestController::getInstance()->forEachTestCase([&](const std::string& name, const std::function<Scene*()>& create, const std::function<void(Scene*)>& prepare) {
            session.runCase(name, create, prepare);
        });
#if COCOS2D_VERSION >= 0x00040000
        // How many random scenes, random traces of each kind and random lifetimes.
        int scenes = 40, traces = 20, lifetimes = 20;
        sscanf(option("CC_GOLDEN_FUZZ", "").c_str(), "%d,%d,%d", &scenes, &traces, &lifetimes);
        for (int i = 0; i < scenes; ++i)
            session.runFuzzScene(i);
        for (int i = 0; i < traces; ++i)
            session.runTrace("Fuzz/Events" + std::to_string(i), [i] { return RenderFuzz::traceEvents(i); });
        for (int i = 0; i < traces; ++i)
            session.runTrace("Fuzz/Frame" + std::to_string(i), [i] { return RenderFuzz::traceFrame(i); });
        session.runCheck("Fuzz/Leaks", [] { return RenderFuzz::checkLeaks(); });
        for (int i = 0; i < lifetimes; ++i)
            session.runCheck("Fuzz/Life" + std::to_string(i), [i] { return RenderFuzz::checkLifetimes(i); });

        session.runCheck("Input/Controls", [] { return InputCheck::run(); });
        for (const auto& check : RenderRegression::cases())
            session.runCheck("Regression/" + check.name, check.run);
#endif
    }
    RenderRegression::disturbThreads(false);
    return session.count();
}
