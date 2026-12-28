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

#include "RenderFuzz.h"
#include "GoldenRunner.h"
#include "RenderRegression.h"
#include "2d/CCFontAtlasCache.h"
#include "cocos2d.h"
#include "3d/CCSprite3D.h"
#include "extensions/cocos-ext.h"
#include "renderer/CCCallbackCommand.h"
#include "ui/CocosGUI.h"

#include <algorithm>
#include <random>
#include <vector>

USING_NS_CC;
USING_NS_CC_EXT;
using namespace cocos2d::ui;

namespace {

/** The distributions of the standard library differ between platforms, this does not. */
class Random
{
public:
    explicit Random(int seed)
    : _engine(static_cast<unsigned int>(seed) * 7919u + 17u)
    {
    }
    int below(int count) { return static_cast<int>(_engine() % static_cast<unsigned int>(count)); }
    bool chance(int percent) { return below(100) < percent; }
    float between(float low, float high) { return low + (high - low) * (below(10001) / 10000.0f); }

private:
    std::mt19937 _engine;
};

const char* const IMAGES[] = {"Images/grossini.png", "Images/grossinis_sister1.png", "Images/r1.png", "Images/b1.png", "Images/ball.png",
    "Images/blocks9.png", "Images/close.png", "Images/grossini_dance_05.png", "cocosui/green_edit.png", "cocosui/scrollviewbg.png"};
const char* const TEXTS[] = {"OK", "Item 42", "The quick brown fox", "two\nlines", "", "0123456789", "a"};

/** A list of the extension library. */
class CellSource : public Node, public TableViewDataSource, public TableViewDelegate
{
public:
    static CellSource* create(int kind)
    {
        auto source = new CellSource();
        source->_kind = kind;
        source->init();
        source->autorelease();
        return source;
    }
    virtual Size cellSizeForTable(TableView* /*table*/) override { return Size(120, 26); }
    virtual ssize_t numberOfCellsInTableView(TableView* /*table*/) override { return 14; }
    virtual void tableCellTouched(TableView* /*table*/, TableViewCell* cell) override { cell->setOpacity(120); }
    virtual TableViewCell* tableCellAtIndex(TableView* table, ssize_t index) override
    {
        auto cell = table->dequeueCell();
        if (!cell)
            cell = new TableViewCell(), cell->autorelease();
        cell->removeAllChildren();
        auto image = Sprite::create(IMAGES[(index + _kind) % 6]);
        image->setScale(20.0f / image->getContentSize().height);
        image->setPosition(14, 13);
        cell->addChild(image);
        auto text = Label::createWithTTF(StringUtils::format("cell %d", static_cast<int>(index)), "fonts/arial.ttf", 12);
        text->setPosition(70, 13);
        cell->addChild(text);
        return cell;
    }

private:
    int _kind = 0;
};

/** Draws its content into a texture before every picture, like a mini map. */
class TargetNode : public Node
{
public:
    static TargetNode* create(Node* content)
    {
        auto node = new TargetNode();
        node->init();
        node->autorelease();
        node->_target = RenderTexture::create(128, 96, backend::PixelFormat::RGBA8888, backend::PixelFormat::D24S8);
        node->addChild(node->_target);
        node->_content = Node::create(); // A control needs a parent.
        node->_content->addChild(content);
        node->_content->retain();
        // After what is in it, because it is a matter of the engine whether it is rendered now or with the frame.
        node->scheduleUpdateWithPriority(2); // particles have 1
        return node;
    }
    virtual ~TargetNode() { CC_SAFE_RELEASE(_content); }
    Node* getContent() const { return _content; }
    virtual void onEnter() override
    {
        Node::onEnter();
        _content->onEnter();
    }
    virtual void onExit() override
    {
        _content->onExit();
        Node::onExit();
    }
    virtual void update(float /*dt*/) override
    {
        _target->beginWithClear(0.1f, 0.2f, 0.1f, 1.0f, 1.0f, 0);
        _content->visit();
        _target->end();
    }

private:
    RenderTexture* _target = nullptr;
    Node* _content = nullptr;
};

class Fuzzer
{
public:
    explicit Fuzzer(int seed)
    : _random(seed)
    {
        const auto director = Director::getInstance();
        _size = director->getVisibleSize();
        _origin = director->getVisibleOrigin();
    }

    void run(const std::function<void(int)>& onPicture)
    {
        auto scene = Scene::create();
        for (int i = 0; i < 4; ++i)
        {
            _textures.emplace_back();
            _textures.back().weakAssign(new Texture2D());
            paint(_textures.back(), true);
        }
        // Some have nothing but images and text next to each other, which are drawn together.
        _isFlat = _random.chance(35);
        for (int i = 0, count = _isFlat ? 8 + _random.below(16) : 3 + _random.below(4); i < count; ++i)
        {
            auto node = make(0);
            node->setPosition(somewhere());
            scene->addChild(node, _random.below(3));
        }
        _scene = scene;
        Director::getInstance()->replaceScene(scene);
        // To find what a difference comes from: the numbers of nodes to leave out, counted as describe() lists them.
        const auto hidden = "," + GoldenRunner::option("CC_GOLDEN_HIDE", "") + ",";
        int number = 0;
        hide(_scene, hidden, number);
        for (int step = 0, steps = atoi(GoldenRunner::option("CC_GOLDEN_STEPS", "6").c_str()); step < steps; ++step)
        {
            for (int i = 0, count = step ? 1 + _random.below(5) : 0; i < count; ++i)
                change();
            if (_isFlat && step && _random.chance(70))
                paint(_textures[_random.below(static_cast<int>(_textures.size()))], false);
            if (_random.chance(50))
                drag();
            GoldenRunner::runFrames(1 + _random.below(5));
            onPicture(step);
            if (GoldenRunner::option("CC_GOLDEN_SAVE", "1") == "2")
                describe(_scene, 0, step);
        }
    }

private:
    static void hide(Node* node, const std::string& numbers, int& number)
    {
        if (numbers.find("," + std::to_string(number++) + ",") != std::string::npos)
            node->setVisible(false);
        for (const auto& child : node->getChildren())
            hide(child, numbers, number);
    }

    static void describe(Node* node, int depth, int step)
    {
        auto file = fopen((GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/tree.txt").c_str(), "a");
        if (depth == 0)
            fprintf(file, "---- step %d\n", step);
        const auto box = utils::getCascadeBoundingBox(node);
        const auto layout = dynamic_cast<Layout*>(node);
        const auto clipping = dynamic_cast<ClippingNode*>(node);
        fprintf(file, "%*s%s %s pos=(%.1f,%.1f) size=(%.1f,%.1f) scale=%.2f rot=%.1f skew=%.1f z=%d gz=%.0f visible=%d opacity=%d box=(%.0f,%.0f %.0fx%.0f)%s%s\n", depth * 2, "", typeid(*node).name(), node->getDescription().c_str(),
            node->getPositionX(), node->getPositionY(), node->getContentSize().width, node->getContentSize().height, node->getScaleX(), node->getRotationSkewX(), node->getSkewX(), node->getLocalZOrder(), node->getGlobalZOrder(),
            node->isVisible(), node->getOpacity(), box.origin.x, box.origin.y, box.size.width, box.size.height,
            layout ? (layout->isClippingEnabled() ? (layout->getClippingType() == Layout::ClippingType::STENCIL ? " STENCIL" : " SCISSOR") : " noclip") : "",
            clipping ? (clipping->isInverted() ? " inverted" : " clip") : "");
        if (clipping)
            fprintf(file, "%*s  stencil %s threshold=%.3f scale=%.2f shapes=%d\n", depth * 2, "", clipping->getStencil()->getDescription().c_str(), clipping->getAlphaThreshold(),
                clipping->getStencil()->getScale(), dynamic_cast<DrawNode*>(clipping->getStencil()) != nullptr);
        fclose(file);
        for (const auto& child : node->getChildren())
            describe(child, depth + 1, step);
        if (auto target = dynamic_cast<TargetNode*>(node))
            describe(target->getContent(), depth + 1, step);
    }

    Vec2 somewhere() { return _origin + Vec2(_random.between(0.1f, 0.9f) * _size.width, _random.between(0.1f, 0.9f) * _size.height); }
    /** Letters that were not needed so far have to get into the texture while it is in use. */
    std::string text()
    {
        if (_random.chance(50))
            return TEXTS[_random.below(7)];
        std::string text;
        for (int i = 0, count = 1 + _random.below(10); i < count; ++i)
            text += static_cast<char>('!' + _random.below('~' - '!'));
        return text;
    }

    /** Fills a texture or a part of it with a color. */
    void paint(Texture2D* texture, bool whole)
    {
        const int width = whole ? 32 : 1 + _random.below(32), height = whole ? 32 : 1 + _random.below(32);
        const auto fill = color();
        std::vector<unsigned char> pixels;
        for (int i = 0; i < width * height; ++i)
            pixels.insert(pixels.end(), {fill.r, fill.g, fill.b, 255});
        if (whole)
            texture->initWithData(pixels.data(), pixels.size(), backend::PixelFormat::RGBA8888, width, height, Size(32, 32));
        else
            texture->updateWithData(pixels.data(), _random.below(33 - width), _random.below(33 - height), width, height);
    }

    Color3B color() { return Color3B(80 + _random.below(176), 80 + _random.below(176), 80 + _random.below(176)); }

    Sprite* sprite()
    {
        auto node = _random.chance(_isFlat ? 60 : 25) ? Sprite::createWithTexture(_textures[_random.below(static_cast<int>(_textures.size()))]) : Sprite::create(IMAGES[_random.below(10)]);
        node->setScale(_random.between(0.4f, 1.1f));
        if (_random.chance(20))
            node->setBlendFunc(BlendFunc::ADDITIVE);
        if (_random.chance(20))
            node->setFlippedX(true);
        return node;
    }

    Label* label()
    {
        Label* node = nullptr;
        const auto text = this->text();
        switch (_random.below(5))
        {
            case 0:
                node = Label::createWithBMFont("fonts/bitmapFontTest2.fnt", text);
                break;
            case 1:
                node = Label::createWithTTF(TTFConfig("fonts/arial.ttf", 16, GlyphCollection::DYNAMIC, nullptr, false, 1 + _random.below(2)), text);
                node->enableOutline(Color4B(20, 40, 120, 255), 1 + _random.below(2));
                break;
            default:
                node = Label::createWithTTF(text, _random.chance(50) ? "fonts/arial.ttf" : "fonts/Marker Felt.ttf", static_cast<float>(12 + 4 * _random.below(4)));
                node->setTextColor(Color4B(color()));
                break;
        }
        if (_random.chance(20))
            node->enableShadow(Color4B::BLACK, Size(2, -2));
        return node;
    }

    DrawNode* shapes()
    {
        auto node = DrawNode::create();
        const Color4F color(_random.between(0.2f, 1.0f), _random.between(0.2f, 1.0f), _random.between(0.2f, 1.0f), _random.chance(50) ? 1.0f : 0.5f);
        node->drawSolidRect(Vec2(-30, -20), Vec2(_random.between(0.0f, 40.0f), _random.between(0.0f, 30.0f)), color);
        node->drawSolidCircle(Vec2(10, 5), _random.between(8.0f, 30.0f), 0, 16, color);
        node->drawLine(Vec2(-40, 0), Vec2(40, _random.between(-30.0f, 30.0f)), Color4F::WHITE);
        return node;
    }

    ClippingNode* clipping(int depth)
    {
        Node* stencil = nullptr;
        auto node = ClippingNode::create();
        if (_random.chance(50))
        {
            stencil = shapes();
            stencil->setScale(_random.between(0.8f, 2.0f));
        }
        else
        {
            stencil = Sprite::create(IMAGES[_random.below(5)]);
            stencil->setScale(_random.between(0.8f, 1.6f));
            node->setAlphaThreshold(_random.between(0.05f, 0.6f));
        }
        node->setStencil(stencil);
        node->setInverted(_random.chance(30));
        fill(node, depth, Size(80, 80), Vec2(-40, -40));
        return node;
    }

    Layout* layout(int depth)
    {
        auto node = Layout::create();
        node->setContentSize(Size(_random.between(60.0f, 160.0f), _random.between(50.0f, 130.0f)));
        node->setBackGroundColorType(Layout::BackGroundColorType::SOLID);
        node->setBackGroundColor(color());
        node->setBackGroundColorOpacity(static_cast<uint8_t>(100 + _random.below(156)));
        node->setClippingEnabled(_random.chance(80));
        node->setClippingType(_random.chance(50) ? Layout::ClippingType::STENCIL : Layout::ClippingType::SCISSOR);
        if (_random.chance(50))
            node->setAnchorPoint(Vec2(0.5f, 0.5f));
        fill(node, depth, node->getContentSize(), Vec2::ZERO);
        return node;
    }

    Widget* widget(int depth)
    {
        switch (_random.below(depth < 3 ? 7 : 6))
        {
            case 0:
            {
                auto node = Button::create("cocosui/animationbuttonnormal.png", "cocosui/animationbuttonpressed.png");
                node->setTitleText(TEXTS[_random.below(7)]);
                node->setEnabled(_random.chance(80));
                return node;
            }
            case 1:
            {
                auto node = ImageView::create(IMAGES[_random.below(10)]);
                node->setScale9Enabled(_random.chance(50));
                node->ignoreContentAdaptWithSize(false);
                node->setContentSize(Size(_random.between(30.0f, 90.0f), _random.between(20.0f, 50.0f)));
                return node;
            }
            case 2:
            {
                auto node = Text::create(TEXTS[_random.below(7)], "fonts/arial.ttf", 14);
                node->setTextColor(Color4B(color()));
                return node;
            }
            case 3:
            {
                auto node = LoadingBar::create("cocosui/sliderProgress.png", static_cast<float>(_random.below(101)));
                node->setScale9Enabled(true);
                node->setContentSize(Size(90, 12));
                return node;
            }
            case 4:
            {
                auto node = CheckBox::create("cocosui/check_box_normal.png", "cocosui/check_box_active.png");
                node->setSelected(_random.chance(50));
                return node;
            }
            case 5:
            {
                auto node = Slider::create("cocosui/sliderTrack.png", "cocosui/sliderThumb.png");
                node->loadProgressBarTexture("cocosui/sliderProgress.png");
                node->setPercent(_random.below(101));
                node->setScale(0.5f);
                return node;
            }
            default:
                return layout(depth + 1);
        }
    }

    ListView* list(int depth)
    {
        auto node = ListView::create();
        node->setDirection(_random.chance(70) ? ui::ScrollView::Direction::VERTICAL : ui::ScrollView::Direction::HORIZONTAL);
        node->setContentSize(Size(_random.between(90.0f, 170.0f), _random.between(70.0f, 140.0f)));
        node->setBackGroundColorType(Layout::BackGroundColorType::SOLID);
        node->setBackGroundColor(color());
        node->setClippingType(_random.chance(50) ? Layout::ClippingType::STENCIL : Layout::ClippingType::SCISSOR);
        node->setItemsMargin(_random.between(0.0f, 8.0f));
        node->setBounceEnabled(_random.chance(70));
        node->setInertiaScrollEnabled(false); // It follows the real clock.
        node->setGravity(static_cast<ListView::Gravity>(_random.below(7)));
        for (int i = 0, count = 4 + _random.below(8); i < count; ++i)
            node->pushBackCustomItem(widget(depth + 1));
        if (_random.chance(30))
            node->setMagneticType(ListView::MagneticType::CENTER);
        return node;
    }

    Node* scroll(int depth)
    {
        auto node = ui::ScrollView::create();
        node->setDirection(ui::ScrollView::Direction::BOTH);
        node->setContentSize(Size(140, 110));
        node->setInnerContainerSize(Size(260, 220));
        node->setInertiaScrollEnabled(false);
        node->setBackGroundColorType(Layout::BackGroundColorType::GRADIENT);
        node->setBackGroundColor(color(), color());
        node->setClippingType(_random.chance(50) ? Layout::ClippingType::STENCIL : Layout::ClippingType::SCISSOR);
        fill(node, depth, node->getInnerContainerSize(), Vec2::ZERO);
        return node;
    }

    Node* pages(int depth)
    {
        auto node = PageView::create();
        node->setContentSize(Size(140, 100));
        node->setIndicatorEnabled(_random.chance(60));
        for (int i = 0; i < 3; ++i)
        {
            auto page = layout(depth + 1);
            page->setContentSize(Size(140, 100));
            page->setAnchorPoint(Vec2::ZERO);
            node->addPage(page);
        }
        node->setCurrentPageIndex(_random.below(3));
        node->setTouchEnabled(false); // Whether a page is turned depends on the real clock.
        return node;
    }

    Node* table()
    {
        auto source = CellSource::create(_random.below(6));
        auto node = TableView::create(source, Size(120, 90));
        node->setDirection(_random.chance(70) ? extension::ScrollView::Direction::VERTICAL : extension::ScrollView::Direction::HORIZONTAL);
        node->setDelegate(source);
        node->addChild(source, -1);
        node->reloadData();
        return node;
    }

    Node* grid(int depth)
    {
        auto node = NodeGrid::create();
        fill(node, depth, Size(120, 100), Vec2(-60, -50));
        if (_random.chance(50))
            node->runAction(RepeatForever::create(Waves::create(2, Size(12, 8), 3, 12, true, true)));
        else
            node->runAction(RepeatForever::create(Ripple3D::create(2, Size(12, 8), _origin + _size / 2, 120, 3, 30)));
        return node;
    }

    Node* make(int depth)
    {
        Node* node = nullptr;
        const int kind = _random.below(_isFlat ? 26 : depth < 3 ? 100 : 52);
        if (kind < 16)
            node = sprite();
        else if (kind < 26)
            node = label();
        else if (kind < 33)
            node = shapes();
        else if (kind < 40)
            node = widget(depth);
        else if (kind < 43)
        {
            auto timer = ProgressTimer::create(Sprite::create(IMAGES[_random.below(6)]));
            timer->setType(_random.chance(50) ? ProgressTimer::Type::RADIAL : ProgressTimer::Type::BAR);
            timer->setPercentage(static_cast<float>(_random.below(101)));
            node = timer;
        }
        else if (kind < 46)
        {
            auto layer = LayerGradient::create(Color4B(color()), Color4B(color(), 120));
            layer->setContentSize(Size(_random.between(30.0f, 90.0f), _random.between(30.0f, 90.0f)));
            node = layer;
        }
        else if (kind < 48)
        {
            auto particles = ParticleSun::createWithTotalParticles(40);
            particles->setTexture(Director::getInstance()->getTextureCache()->addImage("Images/ball.png"));
            particles->setPosition(Vec2::ZERO);
            node = particles;
        }
        else if (kind < 50)
        {
            auto batch = SpriteBatchNode::create("Images/grossini_dance_atlas.png");
            for (int i = 0; i < 6; ++i)
            {
                auto child = Sprite::createWithTexture(batch->getTexture(), Rect(85.0f * (i % 5), 121.0f * (i % 3), 85, 121));
                child->setScale(0.4f);
                child->setPosition(i * 20.0f - 50, (i % 2) * 20.0f);
                batch->addChild(child, _random.below(3));
            }
            node = batch;
        }
        else if (kind < 52 && GoldenRunner::option("CC_GOLDEN_MODELS", "1") == "1") // the original draws them outside of clipped areas
        {
            auto model = Sprite3D::create("Sprite3DTest/orc.c3b");
            model->setScale(3.0f);
            model->setRotation3D(Vec3(0, 160 + _random.between(0.0f, 60.0f), 0));
            node = model;
        }
        else if (kind < 52)
            node = sprite();
        else if (kind < 63)
            node = clipping(depth);
        else if (kind < 71)
            node = layout(depth);
        else if (kind < 80)
            node = list(depth);
        else if (kind < 84)
            node = scroll(depth);
        else if (kind < 87)
            node = pages(depth);
        else if (kind < 90)
            node = table();
        else if (kind < 93)
        {
            auto clipping = ClippingRectangleNode::create(Rect(-40, -30, _random.between(40.0f, 100.0f), _random.between(30.0f, 80.0f)));
            fill(clipping, depth, Size(80, 60), Vec2(-40, -30));
            node = clipping;
        }
        else if (kind < 95)
            node = TargetNode::create(make(3));
        else if (kind < 97)
            node = grid(depth);
        else
        {
            node = Node::create();
            fill(node, depth, Size(100, 80), Vec2(-50, -40));
        }
        if (_random.chance(25))
            node->setRotation(_random.between(-60.0f, 60.0f));
        if (_random.chance(15))
            node->setCascadeOpacityEnabled(true), node->setOpacity(static_cast<uint8_t>(60 + _random.below(196)));
        if (_random.chance(15))
            node->runAction(RepeatForever::create(Sequence::create(MoveBy::create(0.3f, Vec2(12, 7)), MoveBy::create(0.3f, Vec2(-12, -7)), nullptr)));
        return node;
    }

    void fill(Node* parent, int depth, const Size& size, const Vec2& origin)
    {
        for (int i = 0, count = 1 + _random.below(depth < 2 ? 4 : 2); i < count; ++i)
        {
            auto child = make(depth + 1);
            child->setPosition(origin + Vec2(_random.between(0.0f, 1.0f) * size.width, _random.between(0.0f, 1.0f) * size.height));
            parent->addChild(child, _random.below(5) - 2);
        }
    }

    static void collect(Node* node, std::vector<Node*>& nodes)
    {
        for (const auto& child : node->getChildren())
        {
            nodes.push_back(child);
            // What is inside of these belongs to them.
            if (!dynamic_cast<TableView*>(child) && !dynamic_cast<PageView*>(child) && !dynamic_cast<TargetNode*>(child) && !dynamic_cast<Label*>(child))
                collect(child, nodes);
        }
    }

    void change()
    {
        std::vector<Node*> nodes;
        collect(_scene, nodes);
        // The camera is a child of the scene as well.
        nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [](Node* node) { return dynamic_cast<Camera*>(node) != nullptr; }), nodes.end());
        if (nodes.empty())
            return;
        auto node = nodes[_random.below(static_cast<int>(nodes.size()))];
        switch (_random.below(18))
        {
            case 0:
                node->setPosition(node->getPosition() + Vec2(_random.between(-30.0f, 30.0f), _random.between(-30.0f, 30.0f)));
                break;
            case 1:
                node->setScale(node->getScaleX() * _random.between(0.7f, 1.3f));
                break;
            case 2:
                node->setRotation(_random.between(-90.0f, 90.0f));
                break;
            case 3:
                node->setSkewX(_random.between(-20.0f, 20.0f));
                break;
            case 4:
                node->setOpacity(static_cast<uint8_t>(40 + _random.below(216)));
                break;
            case 5:
                node->setColor(color());
                break;
            case 6:
                node->setVisible(!node->isVisible());
                break;
            case 7:
                node->setLocalZOrder(_random.below(7) - 3);
                break;
            case 8:
                if (node->getParent() == _scene)
                    node->setGlobalZOrder(static_cast<float>(_random.below(3) - 1));
                break;
            case 9:
                if (node->getParent() == _scene)
                    node->removeFromParent();
                break;
            case 10:
            {
                auto added = make(1);
                added->setPosition(somewhere());
                _scene->addChild(added, _random.below(3));
                break;
            }
            case 11:
                if (auto list = dynamic_cast<ListView*>(node))
                {
                    if (_random.chance(50) && list->getItems().size() > 2)
                        list->removeItem(_random.below(static_cast<int>(list->getItems().size())));
                    else
                        list->insertCustomItem(widget(2), _random.below(static_cast<int>(list->getItems().size()) + 1));
                }
                else if (auto sprite = dynamic_cast<Sprite*>(node))
                {
                    if (!sprite->getBatchNode())
                        sprite->setTexture(IMAGES[_random.below(10)]);
                }
                break;
            case 12:
                if (auto view = dynamic_cast<ui::ScrollView*>(node))
                {
                    if (auto pages = dynamic_cast<PageView*>(view))
                        pages->scrollToPage(_random.below(3));
                    else if (view->getDirection() == ui::ScrollView::Direction::VERTICAL)
                        view->jumpToPercentVertical(_random.between(0.0f, 100.0f));
                    else if (view->getDirection() == ui::ScrollView::Direction::HORIZONTAL)
                        view->jumpToPercentHorizontal(_random.between(0.0f, 100.0f));
                    else
                        view->scrollToPercentBothDirection(Vec2(_random.between(0.0f, 100.0f), _random.between(0.0f, 100.0f)), 0.2f, true);
                }
                break;
            case 13:
                if (auto clipping = dynamic_cast<ClippingNode*>(node))
                    clipping->setInverted(!clipping->isInverted());
                else if (auto layout = dynamic_cast<Layout*>(node))
                    layout->setClippingEnabled(!layout->isClippingEnabled());
                break;
            case 14:
                if (auto layout = dynamic_cast<Layout*>(node))
                    layout->setClippingType(layout->getClippingType() == Layout::ClippingType::STENCIL ? Layout::ClippingType::SCISSOR : Layout::ClippingType::STENCIL);
                else if (auto shape = dynamic_cast<DrawNode*>(node))
                    shape->drawDot(Vec2(_random.between(-30.0f, 30.0f), 10), 9, Color4F::MAGENTA);
                break;
            case 15:
                if (auto label = dynamic_cast<Label*>(node))
                    label->setString(text());
                else if (auto widget = dynamic_cast<Text*>(node))
                    widget->setString(text());
                break;
            case 16:
                paint(_textures[_random.below(static_cast<int>(_textures.size()))], _random.chance(30));
                break;
            case 17:
            {
                auto texture = _textures[_random.below(static_cast<int>(_textures.size()))];
                _random.chance(50) ? texture->setAliasTexParameters() : texture->setAntiAliasTexParameters();
                break;
            }
        }
    }

    /** A finger that moves across the screen and is lifted while it moves, so lists keep scrolling. */
    void drag()
    {
        auto view = Director::getInstance()->getOpenGLView();
        const auto toScreen = [view](const Vec2& point) {
            const auto& area = view->getViewPortRect();
            const auto size = view->getDesignResolutionSize();
            return Vec2(point.x * view->getScaleX() + area.origin.x, (size.height - point.y) * view->getScaleY() + area.origin.y);
        };
        Vec2 from = somewhere();
        // Half of the time it starts on something that scrolls.
        std::vector<Node*> nodes, views;
        collect(_scene, nodes);
        for (auto node : nodes)
            if (dynamic_cast<ui::ScrollView*>(node) || dynamic_cast<TableView*>(node))
                views.push_back(node);
        if (!views.empty() && _random.chance(80))
        {
            auto target = views[_random.below(static_cast<int>(views.size()))];
            from = target->convertToWorldSpace(Vec2(target->getContentSize()) * 0.5f);
        }
        const Vec2 step(_random.between(-14.0f, 14.0f), _random.between(-18.0f, 18.0f));
        intptr_t id = 0;
        auto point = toScreen(from);
        view->handleTouchesBegin(1, &id, &point.x, &point.y);
        GoldenRunner::runFrames(1);
        for (int i = 1; i <= 4; ++i)
        {
            point = toScreen(from + step * static_cast<float>(i));
            view->handleTouchesMove(1, &id, &point.x, &point.y);
            GoldenRunner::runFrames(1);
        }
        if (_random.chance(90))
            view->handleTouchesEnd(1, &id, &point.x, &point.y);
        else
            view->handleTouchesCancel(1, &id, &point.x, &point.y);
    }

    Random _random;
    Size _size;
    Vec2 _origin;
    Scene* _scene = nullptr;
    bool _isFlat = false;
    std::vector<RefPtr<Texture2D>> _textures; ///< Their content changes while they are in use.
};

/** Listeners with numbers. Every callback writes its number down and may change the listeners. */
class EventFuzzer
{
public:
    explicit EventFuzzer(int seed)
    : _random(seed)
    , _dispatcher(Director::getInstance()->getEventDispatcher())
    {
    }

    std::string run()
    {
        _scene = Scene::create();
        for (int i = 0; i < 8; ++i)
        {
            auto node = Node::create();
            node->setContentSize(Size(120, 90));
            node->setPosition(_random.between(0.0f, 300.0f), _random.between(0.0f, 200.0f));
            if (_nodes.empty() || _random.chance(40))
                _scene->addChild(node, _random.below(5) - 2);
            else
                _nodes.at(_random.below(static_cast<int>(_nodes.size())))->addChild(node, _random.below(5) - 2);
            _nodes.pushBack(node);
        }
        Director::getInstance()->replaceScene(_scene);
        GoldenRunner::runFrames(1);
        for (int i = 0; i < 160; ++i)
        {
            step();
            if (i % 8 == 7)
            {
                GoldenRunner::runFrames(1);
                _trace += "\n";
            }
        }
        for (auto& entry : _listeners)
            _dispatcher->removeEventListener(entry.second);
        for (auto& entry : _listeners)
            entry.second->release();
        _listeners.clear();
        Director::getInstance()->replaceScene(Scene::create());
        GoldenRunner::runFrames(2);
        return _trace;
    }

private:
    static const char* eventName(int index)
    {
        static const char* const NAMES[] = {"fuzz_a", "fuzz_b", "fuzz_c"};
        return NAMES[index];
    }

    void called(int number, const char* what, Event* event)
    {
        _trace += StringUtils::format("%d%s ", number, what);
        if (_trace.size() > 200000)
            return;
        if (_random.chance(8))
            event->stopPropagation(), _trace += "stop ";
        if (_random.chance(22) && _depth < 2)
        {
            ++_depth;
            step();
            --_depth;
        }
    }

    void add()
    {
        if (_listeners.size() > 60)
            return;
        const int number = _nextNumber++;
        EventListener* listener = nullptr;
        const int kind = _random.below(5);
        if (kind < 3)
        {
            listener = EventListenerCustom::create(eventName(kind), [this, number](EventCustom* event) { called(number, "", event); });
        }
        else if (kind == 3)
        {
            auto touch = EventListenerTouchOneByOne::create();
            touch->setSwallowTouches(_random.chance(30));
            const bool claims = _random.chance(70);
            touch->onTouchBegan = [this, number, claims](Touch*, Event* event) { called(number, "b", event); return claims; };
            touch->onTouchMoved = [this, number](Touch*, Event* event) { called(number, "m", event); };
            touch->onTouchEnded = [this, number](Touch*, Event* event) { called(number, "e", event); };
            touch->onTouchCancelled = [this, number](Touch*, Event* event) { called(number, "c", event); };
            listener = touch;
        }
        else
        {
            auto touches = EventListenerTouchAllAtOnce::create();
            touches->onTouchesBegan = [this, number](const std::vector<Touch*>&, Event* event) { called(number, "B", event); };
            touches->onTouchesEnded = [this, number](const std::vector<Touch*>&, Event* event) { called(number, "E", event); };
            listener = touches;
        }
        listener->retain();
        _listeners.push_back({number, listener});
        if (_random.chance(50))
            _dispatcher->addEventListenerWithSceneGraphPriority(listener, _nodes.at(_random.below(static_cast<int>(_nodes.size()))));
        else
            _dispatcher->addEventListenerWithFixedPriority(listener, _random.chance(50) ? 1 + _random.below(3) : -1 - _random.below(3));
        _trace += StringUtils::format("+%d ", number);
    }

    void touch(int phase)
    {
        auto view = Director::getInstance()->getOpenGLView();
        intptr_t id = 0;
        float x = _random.between(0.1f, 0.6f) * view->getFrameSize().width, y = _random.between(0.3f, 0.9f) * view->getFrameSize().height;
        if (phase == 0)
            view->handleTouchesBegin(1, &id, &x, &y);
        else if (phase == 1)
            view->handleTouchesMove(1, &id, &x, &y);
        else
            view->handleTouchesEnd(1, &id, &x, &y);
    }

    void step()
    {
        const int kind = _random.below(20);
        auto node = _nodes.at(_random.below(static_cast<int>(_nodes.size())));
        if (kind < 5)
        {
            add();
        }
        else if (kind < 11)
        {
            const int name = _random.below(3);
            _trace += StringUtils::format("(%c ", 'a' + name);
            _dispatcher->dispatchCustomEvent(eventName(name));
            _trace += ") ";
        }
        else if (kind < 14 && _depth == 0)
        {
            _trace += "(t ";
            for (int phase = 0; phase < 3; ++phase)
                touch(phase);
            _trace += ") ";
        }
        else if (kind == 14 && !_listeners.empty())
        {
            const int index = _random.below(static_cast<int>(_listeners.size()));
            auto entry = _listeners[index];
            _listeners.erase(_listeners.begin() + index);
            _trace += StringUtils::format("-%d ", entry.first);
            _dispatcher->removeEventListener(entry.second);
            entry.second->autorelease();
        }
        else if (kind == 15)
        {
            _trace += "pause ";
            _dispatcher->pauseEventListenersForTarget(node, _random.chance(50));
        }
        else if (kind == 16)
        {
            _trace += "resume ";
            _dispatcher->resumeEventListenersForTarget(node, _random.chance(50));
        }
        else if (kind == 17)
        {
            _trace += "order ";
            node->setLocalZOrder(_random.below(7) - 3);
        }
        else if (kind == 18)
        {
            _trace += "global ";
            node->setGlobalZOrder(static_cast<float>(_random.below(3)));
        }
        else if (kind == 19 && !_listeners.empty())
        {
            auto entry = _listeners[_random.below(static_cast<int>(_listeners.size()))];
            _trace += StringUtils::format("enable%d ", entry.first);
            entry.second->setEnabled(_random.chance(60));
        }
    }

    Random _random;
    EventDispatcher* _dispatcher;
    Scene* _scene = nullptr;
    Vector<Node*> _nodes;
    std::vector<std::pair<int, EventListener*>> _listeners;
    std::string _trace;
    int _nextNumber = 0;
    int _depth = 0;
};

/** Writes down when a frame calls it. */
class TracedNode : public Node
{
public:
    static TracedNode* create(const std::string& name, std::string* trace)
    {
        auto node = new TracedNode();
        node->init();
        node->autorelease();
        node->_nodeName = name;
        node->_trace = trace;
        node->scheduleUpdateWithPriority(static_cast<int>(name.back()) % 3 - 1);
        return node;
    }
    virtual void onEnter() override { Node::onEnter(); note("enter"); }
    virtual void onEnterTransitionDidFinish() override { Node::onEnterTransitionDidFinish(); note("entered"); }
    virtual void onExit() override { note("exit"); Node::onExit(); }
    virtual void update(float /*dt*/) override { note("update"); }
    virtual void draw(Renderer* renderer, const Mat4& transform, uint32_t flags) override
    {
        note("draw");
        _command.init(_globalZOrder, transform, flags);
        _command.func = [this]() { note("render"); };
        renderer->addCommand(&_command);
    }

private:
    void note(const char* what) { *_trace += _nodeName + "." + what + " "; }

    std::string _nodeName;
    std::string* _trace = nullptr;
    CallbackCommand _command;
};

// ---- Lifetimes --------------------------------------------------------------------------------------

/**
 * Creates, changes, moves and destroys nodes at every point of a frame, together with everything that happens to an app:
 * scenes that change, the background, a lost graphics context, caches that are purged. All the while it knows what should
 * be on the screen. A scene that is built from nothing but that has to look the same.
 */
class Lifetime
{
public:
    explicit Lifetime(int seed)
    : _random(seed + 5000)
    , _seed(seed)
    {
        const auto director = Director::getInstance();
        _size = director->getVisibleSize();
        _origin = director->getVisibleOrigin();
    }

    std::string run()
    {
        // All letters, so that each is always at the same place of the texture.
        auto keeper = letters();
        // Everything that is only loaded once is loaded now.
        for (int kind = 0; kind < KIND_COUNT; ++kind)
            for (int variant = 0; variant < 10; ++variant)
            {
                Item item;
                item.kind = kind;
                item.variant = variant;
                auto scene = Scene::create();
                scene->addChild(build(item));
                Director::getInstance()->replaceScene(scene);
                GoldenRunner::runFrames(1);
            }
        const auto resources = countResources();
        auto before = RenderRegression::listResources();
        _root = Node::create();
        _scene = Scene::create();
        _scene->addChild(_root);
        Director::getInstance()->replaceScene(_scene);
        GoldenRunner::runFrames(1);
        for (int i = 0; i < 6; ++i)
            add();
        std::string problem;
        for (int round = 0; round < 10 && problem.empty(); ++round)
        {
            for (int i = 0, count = 2 + _random.below(6); i < count; ++i)
            {
                happen();
                if (_random.chance(60))
                    runFrame();
            }
            runFrame();
            GoldenRunner::runFrames(1);
            problem = check(round);
        }
        if (problem.empty() && _asked != _answered)
            problem = std::to_string(_asked) + " captures asked for, " + std::to_string(_answered) + " answered";
        _items.clear();
        _root = nullptr;
        _scene = nullptr;
        if (problem.empty())
        {
            const auto left = countResources();
            if (left != resources)
            {
                problem = std::to_string(resources) + " graphics resources before, " + std::to_string(left) + " after\n";
                auto after = RenderRegression::listResources();
                for (const auto& item : after)
                    if (item.second != before[item.first])
                        problem += std::to_string(before[item.first]) + " -> " + std::to_string(item.second) + " " + item.first + "\n";
                problem += _log;
            }
        }
        keeper->release();
        if (!problem.empty())
            FileUtils::getInstance()->writeStringToFile(problem, GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/life" + std::to_string(_seed) + ".txt");
        return problem.substr(0, problem.find('\n'));
    }

    /** Shows every kind of node alone, several times, and finds out which one leaves something behind. */
    static std::string checkEachKind()
    {
        const auto director = Director::getInstance();
        std::string problem;
        for (int kind = 0; kind < KIND_COUNT; ++kind)
        {
            size_t resources = 0;
            for (int round = 0; round < 3; ++round)
            {
                for (int variant = 0; variant < 10; ++variant)
                {
                    Item item;
                    item.kind = kind;
                    item.variant = variant;
                    auto scene = Scene::create();
                    auto node = build(item);
                    scene->addChild(node);
                    director->replaceScene(scene);
                    GoldenRunner::runFrames(1);
                    setVariant(kind, node, (variant + 3) % 10);
                    GoldenRunner::runFrames(1);
                }
                const auto left = countResources();
                if (round == 2 && left != resources)
                    problem += " kind " + std::to_string(kind) + ": " + std::to_string(resources) + " -> " + std::to_string(left);
                resources = left;
            }
        }
        return problem;
    }

private:
    enum Kind
    {
        SPRITE,
        LABEL,
        BITMAP_LABEL,
        SHAPES,
        TIMER,
        BATCH,
        TARGET,
        MODEL,
        BUTTON,
        IMAGE,
        CLIPPING, // From here on they can have children.
        LAYOUT,
        RECTANGLE,
        LAYER,
        GROUP,
        KIND_COUNT
    };
    enum Moment
    {
        NOW,
        UPDATE,
        BEFORE_DRAW,
        AFTER_VISIT,
        AFTER_DRAW,
        MOMENT_COUNT
    };

    struct Item
    {
        int kind = 0, variant = 0, parent = -1, zOrder = 0, opacity = 255;
        Vec2 position;
        float scale = 1, rotation = 0;
        bool isVisible = true, isAttached = true;
        Color3B color = Color3B(255, 255, 255);
        RefPtr<Node> node;
    };

    static Label* letters()
    {
        auto label = Label::createWithTTF("", "fonts/arial.ttf", 18);
        std::string all;
        for (auto text : TEXTS)
            all += text;
        label->setString(all);
        label->updateContent();
        label->retain();
        return label;
    }

    static size_t countResources()
    {
        auto director = Director::getInstance();
        director->replaceScene(Scene::create());
        GoldenRunner::runFrames(3);
        FontAtlasCache::purgeCachedData();
        director->getTextureCache()->removeUnusedTextures();
        GoldenRunner::runFrames(3);
        return RenderRegression::countResources();
    }

    static void setVariant(int kind, Node* node, int variant)
    {
        switch (kind)
        {
            case SPRITE:
                static_cast<Sprite*>(node)->setTexture(IMAGES[variant]);
                break;
            case LABEL:
                static_cast<Label*>(node)->setString(TEXTS[variant % 7]);
                break;
            case BITMAP_LABEL:
                static_cast<Label*>(node)->setString(TEXTS[variant % 7]);
                break;
            case SHAPES:
            {
                auto shapes = static_cast<DrawNode*>(node);
                shapes->clear();
                for (int i = 0; i <= variant; ++i)
                {
                    shapes->drawSolidCircle(Vec2(i * 9.0f - 20, i * 5.0f - 10), 8.0f + i, 0, 12, Color4F(0.2f, i * 0.1f, 1, 0.5f));
                    shapes->drawLine(Vec2(-30, i * 4.0f), Vec2(30, i * -4.0f), Color4F::WHITE);
                }
                break;
            }
            case TIMER:
                static_cast<ProgressTimer*>(node)->setType(variant % 2 ? ProgressTimer::Type::BAR : ProgressTimer::Type::RADIAL);
                static_cast<ProgressTimer*>(node)->setPercentage(variant * 11.0f);
                break;
            case BATCH:
            {
                auto batch = static_cast<SpriteBatchNode*>(node);
                const int wanted = variant * 40; // Enough of them are kept on the GPU.
                while (static_cast<int>(batch->getChildrenCount()) > wanted)
                    batch->removeChild(batch->getChildren().back(), true);
                for (int i = static_cast<int>(batch->getChildrenCount()); i < wanted; ++i)
                {
                    auto sprite = Sprite::createWithTexture(batch->getTexture());
                    sprite->setScale(0.15f);
                    sprite->setPosition(i % 20 * 5.0f - 50, i / 20 * 5.0f - 40);
                    batch->addChild(sprite);
                }
                break;
            }
            case TARGET:
            {
                auto target = static_cast<RenderTexture*>(node->getChildren().at(0));
                target->beginWithClear(variant * 0.1f, 0.3f, 0.5f, 1);
                auto sprite = Sprite::create(IMAGES[variant]);
                sprite->setPosition(32, 24);
                sprite->visit();
                target->end();
                break;
            }
            case MODEL:
                static_cast<Sprite3D*>(node)->setTexture(variant % 2 ? "Sprite3DTest/boss.png" : "Images/blocks9.png");
                break;
            case BUTTON:
                static_cast<Button*>(node)->setTitleText(TEXTS[variant % 7]);
                static_cast<Button*>(node)->setBright(variant % 3 != 0);
                break;
            case IMAGE:
                static_cast<ImageView*>(node)->loadTexture(IMAGES[variant]);
                static_cast<ImageView*>(node)->setContentSize(Size(50.0f + variant * 5, 40));
                break;
            case CLIPPING:
            {
                auto clipping = static_cast<ClippingNode*>(node);
                clipping->setInverted(variant % 3 == 0);
                clipping->setAlphaThreshold(variant % 2 ? 0.1f + variant * 0.05f : 1.0f);
                Node* stencil = variant % 4 == 3 ? static_cast<Node*>(Label::createWithTTF("0123", "fonts/arial.ttf", 18)) : Sprite::create(IMAGES[variant % 5]);
                stencil->setScale(1.5f);
                clipping->setStencil(stencil);
                break;
            }
            case LAYOUT:
                static_cast<Layout*>(node)->setClippingEnabled(variant % 4 != 0);
                static_cast<Layout*>(node)->setClippingType(variant % 2 ? Layout::ClippingType::STENCIL : Layout::ClippingType::SCISSOR);
                static_cast<Layout*>(node)->setContentSize(Size(60.0f + variant * 8, 90.0f - variant * 4));
                break;
            case RECTANGLE:
                static_cast<ClippingRectangleNode*>(node)->setClippingRegion(Rect(-40, -30, 60.0f + variant * 5, 50));
                break;
            case LAYER:
                static_cast<LayerColor*>(node)->changeWidthAndHeight(30.0f + variant * 8, 60);
                break;
            default:
                break;
        }
    }

    static Node* create(int kind)
    {
        switch (kind)
        {
            case SPRITE:
                return Sprite::create(IMAGES[0]);
            case LABEL:
                return Label::createWithTTF("", "fonts/arial.ttf", 18);
            case BITMAP_LABEL:
                return Label::createWithBMFont("fonts/bitmapFontTest2.fnt", "");
            case SHAPES:
                return DrawNode::create();
            case TIMER:
                return ProgressTimer::create(Sprite::create(IMAGES[1]));
            case BATCH:
                return SpriteBatchNode::create(IMAGES[5], 4);
            case TARGET:
            {
                auto node = Node::create();
                node->addChild(RenderTexture::create(64, 48, backend::PixelFormat::RGBA8888));
                return node;
            }
            case MODEL:
            {
                auto model = Sprite3D::create("Sprite3DTest/boss1.obj");
                model->setForce2DQueue(true);
                return model;
            }
            case BUTTON:
                return Button::create("cocosui/animationbuttonnormal.png", "cocosui/animationbuttonpressed.png");
            case IMAGE:
            {
                auto image = ImageView::create(IMAGES[0]);
                image->ignoreContentAdaptWithSize(false);
                image->setScale9Enabled(true);
                return image;
            }
            case CLIPPING:
                return ClippingNode::create();
            case LAYOUT:
            {
                auto layout = Layout::create();
                layout->setBackGroundColorType(Layout::BackGroundColorType::SOLID);
                layout->setBackGroundColor(Color3B(60, 80, 120));
                return layout;
            }
            case RECTANGLE:
                return ClippingRectangleNode::create();
            case LAYER:
                return LayerColor::create(Color4B(90, 120, 60, 255));
            default:
                return Node::create();
        }
    }

    static void setLook(const Item& item, Node* node)
    {
        node->setPosition(item.position);
        node->setScale(item.kind == MODEL ? item.scale * 5 : item.scale);
        node->setRotation(item.kind == LAYOUT || item.kind == RECTANGLE ? 0.0f : item.rotation); // These clip along the axes.
        node->setOpacity(static_cast<uint8_t>(item.opacity));
        node->setColor(item.color);
        node->setVisible(item.isVisible);
    }

    static RefPtr<Node> build(const Item& item)
    {
        RefPtr<Node> node = create(item.kind);
        setVariant(item.kind, node, item.variant);
        setLook(item, node);
        return node;
    }

    int pick(bool isContainer = false)
    {
        std::vector<int> found;
        for (size_t i = 0; i < _items.size(); ++i)
            if (_items[i].node && (!isContainer || _items[i].kind >= CLIPPING))
                found.push_back(static_cast<int>(i));
        return found.empty() ? -1 : found[_random.below(static_cast<int>(found.size()))];
    }

    Node* nodeOf(int index) const { return index < 0 ? _root.get() : _items[index].node.get(); }
    bool isInside(int index, int ancestor) const
    {
        for (; index >= 0; index = _items[index].parent)
            if (index == ancestor)
                return true;
        return false;
    }

    void attach(int index, int parent)
    {
        auto& item = _items[index];
        _log += " attach" + std::to_string(index) + "(" + std::to_string(item.kind) + ")to" + std::to_string(parent);
        item.parent = parent;
        item.isAttached = true;
        nodeOf(parent)->addChild(item.node, item.zOrder);
        _order.erase(std::remove(_order.begin(), _order.end(), index), _order.end());
        _order.push_back(index);
    }

    void add()
    {
        Item item;
        item.kind = _random.below(KIND_COUNT);
        item.variant = _random.below(10);
        const int parent = _random.chance(50) ? pick(true) : -1;
        item.position = parent < 0 ? _origin + Vec2(_random.between(0.15f, 0.85f) * _size.width, _random.between(0.15f, 0.85f) * _size.height) : Vec2(_random.between(-20, 50), _random.between(-20, 50));
        item.zOrder = _random.below(3) - 1;
        item.node = build(item);
        _items.push_back(item);
        attach(static_cast<int>(_items.size()) - 1, parent);
    }

    void remove(int index)
    {
        _log += " remove" + std::to_string(index);
        for (size_t i = 0; i < _items.size(); ++i)
            if (_items[i].node && static_cast<int>(i) != index && isInside(static_cast<int>(i), index))
                forget(static_cast<int>(i));
        auto node = _items[index].node;
        forget(index);
        node->removeFromParent(); // the last reference goes with this function
    }

    void forget(int index)
    {
        _items[index].node = nullptr;
        _order.erase(std::remove(_order.begin(), _order.end(), index), _order.end());
    }

    void change(int index)
    {
        auto& item = _items[index];
        const int property = _random.below(8);
        _log += " change" + std::to_string(index) + "." + std::to_string(property);
        switch (property)
        {
            case 0:
            case 1:
            case 2:
                item.variant = _random.below(10);
                setVariant(item.kind, item.node, item.variant);
                break;
            case 3:
                item.position += Vec2(_random.between(-30, 30), _random.between(-30, 30));
                break;
            case 4:
                item.scale = _random.between(0.3f, 1.4f);
                item.rotation = static_cast<float>(_random.below(4) * 25);
                break;
            case 5:
                item.opacity = 60 + _random.below(196);
                item.color = Color3B(100 + _random.below(156), 100 + _random.below(156), 255);
                break;
            case 6:
                item.isVisible = _random.chance(70);
                break;
            case 7:
            {
                const int zOrder = _random.below(3) - 1;
                item.node->setLocalZOrder(zOrder);
                if (zOrder != item.zOrder) // Otherwise the node stays where it is among those with the same order.
                {
                    item.zOrder = zOrder;
                    _order.erase(std::remove(_order.begin(), _order.end(), index), _order.end());
                    _order.push_back(index);
                }
                break;
            }
        }
        setLook(item, item.node);
    }

    void changeNodes()
    {
        const int index = pick();
        if (index < 0 || _random.chance(25))
        {
            add();
            return;
        }
        switch (_random.below(6))
        {
            case 0:
                remove(index);
                break;
            case 1: // elsewhere
            {
                const int parent = pick(true);
                if (parent >= 0 && isInside(parent, index))
                    break;
                _items[index].node->removeFromParentAndCleanup(_random.chance(50));
                attach(index, parent);
                break;
            }
            case 2: // away for a while, or back
                if (_items[index].isAttached)
                {
                    _items[index].node->removeFromParentAndCleanup(_random.chance(50));
                    _items[index].isAttached = false;
                }
                else
                {
                    attach(index, _items[index].parent);
                }
                break;
            default:
                change(index);
                break;
        }
    }

    void happen()
    {
        const auto director = Director::getInstance();
        const int event = _random.below(20);
        if (event < 7)
            _log += " EVENT" + std::to_string(event);
        switch (event)
        {
            case 0: // another scene takes the nodes over
            {
                RefPtr<Scene> scene = Scene::create();
                _root->removeFromParentAndCleanup(false);
                scene->addChild(_root);
                Scene* next = scene;
                switch (_random.below(5))
                {
                    case 0:
                        next = TransitionFade::create(0.05f, scene);
                        break;
                    case 1:
                        next = TransitionSlideInL::create(0.05f, scene);
                        break;
                    case 2:
                        next = TransitionCrossFade::create(0.05f, scene);
                        break;
                    case 3:
                        next = TransitionProgressRadialCW::create(0.05f, scene);
                        break;
                    default:
                        break;
                }
                director->replaceScene(next);
                _scene = scene;
                for (int i = 0; i < 60 && director->getRunningScene() != _scene; ++i)
                    runFrame();
                break;
            }
            case 1: // another scene is on top for a while
                director->pushScene(Scene::create());
                runFrame();
                if (_random.chance(50))
                    changeNodes();
                runFrame();
                director->popScene();
                runFrame();
                break;
            case 2:
                RenderRegression::loseContext();
                break;
            case 3: // the background
                RenderRegression::enterBackground();
                for (int i = 0; i < 3; ++i)
                    changeNodes();
                RenderRegression::leaveBackground();
                break;
            case 4:
                FontAtlasCache::purgeCachedData();
                director->getTextureCache()->removeUnusedTextures();
                break;
            case 5:
            {
                const int index = pick();
                if (index < 0 || !_items[index].isAttached || _items[index].node->getContentSize().width < 1 || _items[index].node->getContentSize().height < 1)
                    break;
                ++_asked;
                utils::captureNode(_items[index].node, [this](Image* image) {
                    ++_answered;
                    CC_SAFE_RELEASE(image);
                });
                if (_random.chance(50))
                    remove(index);
                GoldenRunner::runFrames(4);
                break;
            }
            case 6: // something that lives shorter than a frame
            {
                auto target = RenderTexture::create(40, 40);
                target->begin();
                auto sprite = Sprite::create(IMAGES[_random.below(10)]);
                sprite->visit();
                target->end();
                director->getTextureCache()->addImageAsync(IMAGES[_random.below(10)], [](Texture2D*) {});
                break;
            }
            default:
                _changes[_random.below(MOMENT_COUNT)]++;
                break;
        }
    }

    /** Runs a frame and makes the changes that wait for its moments. */
    void runFrame()
    {
        const auto director = Director::getInstance();
        const auto dispatcher = director->getEventDispatcher();
        const auto make = [this](int moment) {
            for (; _changes[moment] > 0; --_changes[moment])
            {
                _log += " @" + std::to_string(moment);
                changeNodes();
            }
        };
        make(NOW);
        _log += " |";
        const std::pair<int, const char*> moments[] = {{UPDATE, Director::EVENT_AFTER_UPDATE}, {BEFORE_DRAW, Director::EVENT_BEFORE_DRAW}, {AFTER_VISIT, Director::EVENT_AFTER_VISIT}, {AFTER_DRAW, Director::EVENT_AFTER_DRAW}};
        std::vector<EventListener*> listeners;
        for (const auto& moment : moments)
            listeners.push_back(dispatcher->addCustomEventListener(moment.second, [make, moment](EventCustom*) { make(moment.first); }));
        GoldenRunner::runFrames(1);
        for (auto listener : listeners)
            dispatcher->removeEventListener(listener);
    }

    std::string check(int round)
    {
        std::vector<unsigned char> actual, expected;
        int width = 0, height = 0;
        GoldenRunner::captureFrame(actual, width, height);

        auto scene = Scene::create();
        auto root = Node::create();
        scene->addChild(root);
        std::vector<RefPtr<Node>> nodes(_items.size());
        for (size_t i = 0; i < _items.size(); ++i)
            if (_items[i].node)
                nodes[i] = build(_items[i]);
        for (int index : _order)
            if (_items[index].isAttached)
                (_items[index].parent < 0 ? root : nodes[_items[index].parent].get())->addChild(nodes[index], _items[index].zOrder);
        const auto director = Director::getInstance();
        director->replaceScene(scene);
        GoldenRunner::runFrames(2);
        GoldenRunner::captureFrame(expected, width, height);
        director->replaceScene(_scene);
        GoldenRunner::runFrames(1);
        if (actual == expected)
            return "";

        int different = 0;
        for (size_t i = 0; i < actual.size(); i += 4)
            different += memcmp(&actual[i], &expected[i], 3) != 0;
        for (const auto& picture : {std::make_pair("actual", &actual), std::make_pair("expected", &expected)})
        {
            auto image = new Image();
            image->initWithRawData(picture.second->data(), picture.second->size(), width, height, 8);
            image->saveToFile(GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/life" + std::to_string(_seed) + "_" + picture.first + ".png", true);
            image->release();
        }
        std::string text;
        for (int index : _order)
        {
            const auto& item = _items[index];
            text += StringUtils::format("\n  %d kind=%d variant=%d parent=%d z=%d opacity=%d pos=(%.1f,%.1f) scale=%.2f rot=%.0f visible=%d attached=%d", index, item.kind, item.variant, item.parent, item.zOrder, item.opacity,
                item.position.x, item.position.y, item.scale, item.rotation, item.isVisible, item.isAttached);
        }
        return "round " + std::to_string(round) + ": " + std::to_string(different) + " pixels differ" + text + "\n" + _log;
    }

    Random _random;
    int _seed;
    Size _size;
    Vec2 _origin;
    RefPtr<Node> _root;
    RefPtr<Scene> _scene;
    std::vector<Item> _items;
    std::vector<int> _order; ///< In which they were added to their parents.
    int _changes[MOMENT_COUNT] = {};
    int _asked = 0, _answered = 0;
    std::string _log; ///< What happened so far.
};

} // namespace

void RenderFuzz::runScene(int seed, const std::function<void(int)>& onPicture)
{
    Fuzzer(seed).run(onPicture);
}

std::string RenderFuzz::traceEvents(int seed)
{
    return EventFuzzer(seed).run();
}

std::string RenderFuzz::traceFrame(int seed)
{
    std::string trace;
    Random random(seed);
    auto director = Director::getInstance();
    auto dispatcher = director->getEventDispatcher();
    std::vector<EventListener*> listeners;
    for (auto name : {Director::EVENT_BEFORE_UPDATE, Director::EVENT_AFTER_UPDATE, Director::EVENT_AFTER_VISIT, Director::EVENT_BEFORE_DRAW, Director::EVENT_AFTER_DRAW})
        listeners.push_back(dispatcher->addCustomEventListener(name, [&trace, name](EventCustom*) { trace += std::string("[") + (name + 9) + "] "; }));

    for (int run = 0; run < 3; ++run)
    {
        auto scene = Scene::create();
        std::vector<Node*> nodes = {scene};
        for (int i = 0; i < 6; ++i)
        {
            auto node = TracedNode::create(StringUtils::format("r%dn%d", run, i), &trace);
            if (random.chance(30))
                node->setGlobalZOrder(static_cast<float>(random.below(3) - 1));
            if (random.chance(40))
                node->runAction(Sequence::create(DelayTime::create(random.between(0.0f, 0.05f)), CallFunc::create([&trace, i]() { trace += StringUtils::format("action%d ", i); }), nullptr));
            if (random.chance(40))
                node->scheduleOnce([&trace, i](float) { trace += StringUtils::format("timer%d ", i); }, random.between(0.0f, 0.05f), "once");
            nodes[random.below(static_cast<int>(nodes.size()))]->addChild(node, random.below(5) - 2);
            nodes.push_back(node);
        }
        // Clipping puts what it draws into a group of its own.
        auto clipping = ClippingNode::create(Sprite::create("Images/grossini.png"));
        clipping->addChild(TracedNode::create(StringUtils::format("r%dclipped9", run), &trace));
        scene->addChild(clipping, random.below(5) - 2);
        director->getScheduler()->performFunctionInCocosThread([&trace]() { trace += "posted "; });
        if (random.chance(50))
            director->replaceScene(TransitionFade::create(0.05f, scene));
        else
            director->replaceScene(scene);
        for (int i = 0; i < 7; ++i)
        {
            GoldenRunner::runFrames(1);
            trace += "\n";
        }
    }
    director->replaceScene(Scene::create());
    GoldenRunner::runFrames(3);
    for (auto listener : listeners)
        dispatcher->removeEventListener(listener);
    return trace;
}

std::string RenderFuzz::checkLeaks()
{
    return Lifetime::checkEachKind();
}

std::string RenderFuzz::checkLifetimes(int seed)
{
    return Lifetime(seed).run();
}
