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

#include "OperationBench.h"
#include "GoldenRunner.h"
#include "cocos2d.h"
#include "ui/CocosGUI.h"

#include <algorithm>
#include <chrono>
#include <vector>

USING_NS_CC;
using namespace cocos2d::ui;

namespace {

struct Operation
{
    const char* name;
    std::function<void(Node*, int)> prepare; ///< Not measured. Can be empty.
    std::function<void(Node*, int)> run;
};

std::vector<Operation> operations()
{
    const auto addSprites = [](Node* root, int count) {
        for (int i = 0; i < count; ++i)
            root->addChild(Sprite::create("Images/grossini.png"));
    };
    const auto addListeners = [](Node* root, int count) {
        for (int i = 0; i < count; ++i)
        {
            auto node = Node::create();
            root->addChild(node);
            auto listener = EventListenerTouchOneByOne::create();
            listener->onTouchBegan = [](Touch*, Event*) { return false; };
            Director::getInstance()->getEventDispatcher()->addEventListenerWithSceneGraphPriority(listener, node);
        }
    };
    const auto addLabels = [](Node* root, int count) {
        for (int i = 0; i < count; ++i)
            root->addChild(Label::createWithTTF("Label", "fonts/arial.ttf", 14));
    };
    const auto addButtons = [](Node* root, int count) {
        for (int i = 0; i < count; ++i)
            root->addChild(Button::create("cocosui/animationbuttonnormal.png", "cocosui/animationbuttonpressed.png"));
    };
    const auto addBatch = [](Node* root, int count) {
        auto batch = SpriteBatchNode::create("Images/grossini.png", count);
        root->addChild(batch);
        for (int i = 0; i < count; ++i)
            batch->addChild(Sprite::createWithTexture(batch->getTexture()));
    };
    const auto removeAll = [](Node* root, int) { root->removeAllChildren(); };
    const auto removeFromFront = [](Node* root, int) {
        while (root->getChildrenCount())
            root->removeChild(root->getChildren().at(0), true);
    };
    const auto removeFromBack = [](Node* root, int) {
        while (root->getChildrenCount())
            root->removeChild(root->getChildren().back(), true);
    };
    const auto forAll = [](const std::function<void(Node*, int)>& change) {
        return [change](Node* root, int) {
            int i = 0;
            for (const auto& child : root->getChildren())
                change(child, i++);
        };
    };
    return {
        {"create sprites", nullptr, addSprites},
        {"destroy sprites", addSprites, removeAll},
        {"remove sprites from the front", addSprites, removeFromFront},
        {"remove sprites from the back", addSprites, removeFromBack},
        {"create touch listeners", nullptr, addListeners},
        {"destroy touch listeners", addListeners, removeAll},
        {"touch", addListeners, [](Node*, int count) {
            intptr_t id = 0;
            float x = 10, y = 10;
            for (int i = 0; i < std::max(count / 500, 1); ++i)
            {
                Director::getInstance()->getOpenGLView()->handleTouchesBegin(1, &id, &x, &y);
                Director::getInstance()->getOpenGLView()->handleTouchesEnd(1, &id, &x, &y);
            }
        }},
        {"create labels", nullptr, addLabels},
        {"destroy labels", addLabels, removeAll},
        {"change texts", addLabels, forAll([](Node* node, int i) {
            static_cast<Label*>(node)->setString(std::to_string(i * 7919 % 100000));
            static_cast<Label*>(node)->updateContent();
        })},
        {"create buttons", nullptr, addButtons},
        {"destroy buttons", addButtons, removeAll},
        {"create sprites in a batch", nullptr, addBatch},
        {"destroy sprites in a batch", addBatch, removeAll},
        {"remove sprites from a batch", addBatch, [](Node* root, int) {
            auto batch = root->getChildren().at(0);
            while (batch->getChildrenCount())
                batch->removeChild(batch->getChildren().at(0), true);
        }},
        {"change the order", addSprites, [forAll](Node* root, int count) {
            forAll([](Node* node, int i) { node->setLocalZOrder(i * 7919 % 101); })(root, count);
            root->sortAllChildren();
        }},
        {"start updates", addSprites, forAll([](Node* node, int) { node->scheduleUpdate(); })},
        {"stop updates", [addSprites, forAll](Node* root, int count) {
            addSprites(root, count);
            forAll([](Node* node, int) { node->scheduleUpdate(); })(root, count);
        }, forAll([](Node* node, int) { node->unscheduleUpdate(); })},
        {"start timers", addSprites, forAll([](Node* node, int) { node->schedule([](float) {}, 1.0f, "timer"); })},
        {"stop timers", [addSprites, forAll](Node* root, int count) {
            addSprites(root, count);
            forAll([](Node* node, int) { node->schedule([](float) {}, 1.0f, "timer"); })(root, count);
        }, forAll([](Node* node, int) { node->unschedule("timer"); })},
        {"start actions", addSprites, forAll([](Node* node, int) { node->runAction(MoveBy::create(1, Vec2(1, 1))); })},
        {"stop actions", [addSprites, forAll](Node* root, int count) {
            addSprites(root, count);
            forAll([](Node* node, int) { node->runAction(MoveBy::create(1, Vec2(1, 1))); })(root, count);
        }, forAll([](Node* node, int) { node->stopAllActions(); })},
        {"fill a list", nullptr, [](Node* root, int count) {
            auto list = ListView::create();
            list->setContentSize(Size(200, 200));
            root->addChild(list);
            for (int i = 0; i < count; ++i)
            {
                auto item = Layout::create();
                item->setContentSize(Size(200, 20));
                list->pushBackCustomItem(item);
            }
            list->forceDoLayout();
        }},
        {"create textures", nullptr, [](Node* root, int count) {
            const std::vector<unsigned char> pixels(4 * 4 * 4, 255);
            for (int i = 0; i < count; ++i)
            {
                auto texture = new Texture2D();
                texture->initWithData(pixels.data(), pixels.size(), backend::PixelFormat::RGBA8888, 4, 4, Size(4, 4));
                root->addChild(Sprite::createWithTexture(texture));
                texture->release();
            }
        }},
        {"destroy textures", [](Node* root, int count) {
            const std::vector<unsigned char> pixels(4 * 4 * 4, 255);
            for (int i = 0; i < count; ++i)
            {
                auto texture = new Texture2D();
                texture->initWithData(pixels.data(), pixels.size(), backend::PixelFormat::RGBA8888, 4, 4, Size(4, 4));
                root->addChild(Sprite::createWithTexture(texture));
                texture->release();
            }
        }, removeAll},
    };
}

double measure(const Operation& operation, int count)
{
    std::vector<double> times;
    for (int round = 0; round < 7; ++round)
    {
        auto scene = Scene::create();
        auto root = Node::create();
        scene->addChild(root);
        Director::getInstance()->replaceScene(scene);
        GoldenRunner::runFrames(1);
        if (operation.prepare)
        {
            operation.prepare(root, count);
            GoldenRunner::runFrames(1); // lists are sorted, objects of the pool are gone
        }
        const auto begin = std::chrono::steady_clock::now();
        operation.run(root, count);
        times.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count());
        Director::getInstance()->replaceScene(Scene::create());
        GoldenRunner::runFrames(1);
    }
    std::sort(times.begin(), times.end());
    return times[times.size() / 2] / count;
}

/** The longest frame while a screenshot is taken, in microseconds. Median of several screenshots. */
double measureScreenshot()
{
    auto scene = Scene::create();
    scene->addChild(Sprite::create("Images/background3.png"));
    Director::getInstance()->replaceScene(scene);
    GoldenRunner::runFrames(5);
    std::vector<double> times;
    for (int round = 0; round < 21; ++round)
    {
        bool finished = false;
        double longest = 0;
        const auto runFrame = [&] {
            const auto begin = std::chrono::steady_clock::now();
            GoldenRunner::runFrames(1);
            longest = std::max(longest, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count());
        };
        utils::captureScreen([&](bool, const std::string&) { finished = true; }, "operation_bench.jpg");
        while (!finished)
            runFrame();
        times.push_back(longest);
    }
    FileUtils::getInstance()->removeFile(FileUtils::getInstance()->getWritablePath() + "operation_bench.jpg");
    std::sort(times.begin(), times.end());
    return times[times.size() / 2];
}

/** Loads different big images at once. Returns the time until all of them can be shown and the longest frame until then, in microseconds. */
std::pair<double, double> measureLoading(int count)
{
    using Clock = std::chrono::steady_clock;
    const auto microseconds = [](Clock::duration time) { return std::chrono::duration<double, std::micro>(time).count(); };
    auto files = FileUtils::getInstance();
    auto cache = Director::getInstance()->getTextureCache();
    const auto image = files->getDataFromFile("Images/texture2048x2048.png");
    std::vector<std::string> paths;
    for (int i = 0; i < count; ++i)
    {
        paths.push_back(files->getWritablePath() + StringUtils::format("operation_bench_%d.png", i));
        files->writeDataToFile(image, paths.back());
    }
    std::vector<std::pair<double, double>> results;
    for (int round = 0; round < 5; ++round)
    {
        auto scene = Scene::create();
        Director::getInstance()->replaceScene(scene);
        GoldenRunner::runFrames(5);
        int loaded = 0;
        double longest = 0;
        const auto begin = Clock::now();
        for (const auto& path : paths)
            cache->addImageAsync(path, [&](Texture2D* texture) {
                ++loaded;
                scene->addChild(Sprite::createWithTexture(texture));
            });
        while (loaded < count)
        {
            const auto frameBegin = Clock::now();
            GoldenRunner::runFrames(1);
            longest = std::max(longest, microseconds(Clock::now() - frameBegin));
        }
        GoldenRunner::runFrames(2);
        results.emplace_back(microseconds(Clock::now() - begin), longest);
        Director::getInstance()->replaceScene(Scene::create());
        GoldenRunner::runFrames(2);
        for (const auto& path : paths)
            cache->removeTextureForKey(path);
        GoldenRunner::runFrames(5);
    }
    for (const auto& path : paths)
        files->removeFile(path);
    std::sort(results.begin(), results.end());
    return results[results.size() / 2];
}

} // namespace

void OperationBench::run(const std::function<void(const std::string&)>& report)
{
    const int SMALL = 500, LARGE = 4000;
    for (const auto& operation : operations())
    {
        const auto few = measure(operation, SMALL), many = measure(operation, LARGE);
        report(StringUtils::format("%-32s %8.3f us each of %d, %8.3f us each of %d, %5.1f times%s", operation.name, few, SMALL, many, LARGE, many / few, many > few * 2 && many > 0.2 ? "  <-- grows" : ""));
    }
    const auto size = Director::getInstance()->getOpenGLView()->getFrameSize();
    report(StringUtils::format("%-32s %8.3f us, the window has %d x %d pixels", "longest frame of a screenshot", measureScreenshot(), static_cast<int>(size.width), static_cast<int>(size.height)));
    const auto loading = measureLoading(24);
    report(StringUtils::format("%-32s %8.0f us, longest frame %8.0f us", "load 24 images of 2048 x 2048", loading.first, loading.second));
}
