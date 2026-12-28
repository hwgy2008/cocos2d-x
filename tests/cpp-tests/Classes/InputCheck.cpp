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


#include "InputCheck.h"
#include "GoldenRunner.h"
#include "cocos2d.h"
#include "ui/CocosGUI.h"
#include "ui/UIEditBox/UIEditBox.h"

#include <algorithm>
#include <functional>
#include <map>
#include <vector>

USING_NS_CC;
using namespace cocos2d::ui;

namespace {

/** The controls, and what they reported so far. */
class Controls : public Layer, public EditBoxDelegate
{
public:
    CREATE_FUNC(Controls);

    virtual bool init() override
    {
        if (!Layer::init())
            return false;
        const auto place = [this](const char* name, Widget* widget, float x, float y) {
            widget->setPosition(Vec2(x, y));
            addChild(widget);
            _controls[name] = widget;
        };

        button = Button::create("cocosui/animationbuttonnormal.png", "cocosui/animationbuttonpressed.png");
        button->setTitleText("button");
        button->addTouchEventListener([this](Ref*, Widget::TouchEventType type) {
            const char* names[] = {"began", "moved", "ended", "canceled"};
            if (type != Widget::TouchEventType::MOVED)
                report(std::string("button ") + names[static_cast<int>(type)]);
        });
        place("button", button, 70, 270);

        box = CheckBox::create("cocosui/check_box_normal.png", "cocosui/check_box_active.png");
        box->addEventListener([this](Ref*, CheckBox::EventType type) { report(type == CheckBox::EventType::SELECTED ? "box selected" : "box unselected"); });
        place("box", box, 160, 270);

        slider = Slider::create("cocosui/sliderTrack.png", "cocosui/sliderThumb.png");
        slider->loadProgressBarTexture("cocosui/sliderProgress.png");
        slider->addEventListener([this](Ref*, Slider::EventType type) {
            if (type == Slider::EventType::ON_SLIDEBALL_UP)
                report("slider " + std::to_string(slider->getPercent()));
        });
        place("slider", slider, 130, 220);

        list = ListView::create();
        list->setContentSize(Size(140, 150));
        list->setBackGroundColorType(Layout::BackGroundColorType::SOLID);
        list->setBackGroundColor(Color3B(60, 80, 120));
        list->setAnchorPoint(Vec2(0.5f, 0.5f));
        list->setInertiaScrollEnabled(false);
        list->setBounceEnabled(false);
        list->setScrollBarEnabled(false);
        for (int i = 0; i < 12; ++i)
        {
            auto item = Layout::create();
            item->setContentSize(Size(140, 30));
            item->setTouchEnabled(true);
            item->addClickEventListener([this, i](Ref*) { report("item " + std::to_string(i)); });
            auto text = Text::create("item " + std::to_string(i), "fonts/arial.ttf", 16);
            text->setPosition(Vec2(70, 15));
            item->addChild(text);
            list->pushBackCustomItem(item);
        }
        place("list", list, 370, 210);

        field = TextField::create("type here", "fonts/arial.ttf", 20);
        field->setTouchSize(Size(160, 30));
        field->setTouchAreaEnabled(true);
        field->addEventListener([this](Ref*, TextField::EventType type) {
            const char* names[] = {"attached", "detached", "inserted", "deleted"};
            report(std::string("field ") + names[static_cast<int>(type)] + " '" + field->getString() + "'");
        });
        place("field", field, 120, 150);

        edit = EditBox::create(Size(180, 34), Scale9Sprite::create("cocosui/green_edit.png"));
        edit->setFontSize(18);
        edit->setPlaceHolder("edit here");
        edit->setReturnType(EditBox::KeyboardReturnType::DONE);
        edit->setInputMode(EditBox::InputMode::SINGLE_LINE);
        edit->setDelegate(this);
        place("edit", edit, 120, 90);

        auto keys = EventListenerKeyboard::create();
        keys->onKeyPressed = [this](EventKeyboard::KeyCode code, Event*) { report("key " + std::to_string(static_cast<int>(code)) + " pressed"); };
        keys->onKeyReleased = [this](EventKeyboard::KeyCode code, Event*) { report("key " + std::to_string(static_cast<int>(code)) + " released"); };
        _eventDispatcher->addEventListenerWithSceneGraphPriority(keys, this);

        auto fingers = EventListenerTouchAllAtOnce::create();
        fingers->onTouchesBegan = [this](const std::vector<Touch*>& touches, Event*) { report("fingers began " + std::to_string(touches.size())); };
        fingers->onTouchesEnded = [this](const std::vector<Touch*>& touches, Event*) { report("fingers ended " + std::to_string(touches.size())); };
        fingers->onTouchesCancelled = [this](const std::vector<Touch*>& touches, Event*) { report("fingers canceled " + std::to_string(touches.size())); };
        _eventDispatcher->addEventListenerWithSceneGraphPriority(fingers, this);
        return true;
    }

    virtual void editBoxEditingDidBegin(EditBox*) override { report("edit began"); }
    virtual void editBoxEditingDidEndWithAction(EditBox*, EditBoxEndAction) override { report("edit ended '" + std::string(edit->getText()) + "'"); }
    virtual void editBoxTextChanged(EditBox*, const std::string& text) override { report("edit changed '" + text + "'"); }
    virtual void editBoxReturn(EditBox*) override { report("edit returned"); }

    void report(const std::string& text)
    {
        log += text + "\n";
        if (onReport)
            onReport(text);
    }

    /** Where a point of a control is in the window, in pixels from the top left. */
    static Vec2 inWindow(const Vec2& point)
    {
        auto view = Director::getInstance()->getOpenGLView();
        const auto& area = view->getViewPortRect();
        return Vec2(point.x * view->getScaleX() + area.origin.x, view->getFrameSize().height - (point.y * view->getScaleY() + area.origin.y));
    }

    const std::map<std::string, Widget*>& controls() const { return _controls; }

    Button* button = nullptr;
    CheckBox* box = nullptr;
    Slider* slider = nullptr;
    ListView* list = nullptr;
    TextField* field = nullptr;
    EditBox* edit = nullptr;
    std::string log;
    std::function<void(const std::string&)> onReport;

private:
    std::map<std::string, Widget*> _controls;
};

Controls* showControls()
{
    auto scene = Scene::create();
    auto controls = Controls::create();
    scene->addChild(controls);
    if (Director::getInstance()->getRunningScene())
        Director::getInstance()->replaceScene(scene);
    else
        Director::getInstance()->runWithScene(scene);
    return controls;
}

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32

/** Uses the window like somebody with a mouse and a keyboard. It only gets messages, so the real ones are not disturbed. */
class Player
{
public:
    Player()
    : _window(static_cast<GLViewImpl*>(Director::getInstance()->getOpenGLView())->getWin32Window())
    {
    }

    void press(const Vec2& point)
    {
        send(WM_MOUSEMOVE, 0, position(point));
        send(WM_LBUTTONDOWN, MK_LBUTTON, position(point));
    }
    void moveTo(const Vec2& point) { send(WM_MOUSEMOVE, MK_LBUTTON, position(point)); }
    void release(const Vec2& point) { send(WM_LBUTTONUP, 0, position(point)); }
    void click(const Vec2& point)
    {
        press(point);
        release(point);
    }
    void drag(const Vec2& from, const Vec2& to)
    {
        press(from);
        for (int i = 1; i <= 8; ++i)
            moveTo(from + (to - from) * (i / 8.0f));
        release(to);
    }
    void type(const std::u16string& text)
    {
        for (auto letter : text)
            send(WM_CHAR, letter, 1);
    }
    void key(int code)
    {
        const auto scanCode = static_cast<LPARAM>(MapVirtualKeyW(code, MAPVK_VK_TO_VSC)) << 16;
        send(WM_KEYDOWN, code, scanCode | 1);
        send(WM_KEYUP, code, scanCode | 1 | (1 << 30) | (static_cast<LPARAM>(1) << 31));
    }
    /** The window in which Windows lets somebody edit text. */
    HWND editor() const
    {
        HWND result = nullptr;
        EnumChildWindows(_window, [](HWND child, LPARAM found) -> BOOL {
            wchar_t name[32] = {};
            GetClassNameW(child, name, 31);
            if (_wcsicmp(name, L"edit") != 0 || !(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE))
                return TRUE;
            *reinterpret_cast<HWND*>(found) = child;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&result));
        return result;
    }
    void typeInto(HWND window, const std::u16string& text)
    {
        for (auto letter : text)
        {
            PostMessageW(window, WM_CHAR, letter, 1);
            GoldenRunner::runFrames(1);
        }
    }

private:
    static LPARAM position(const Vec2& point)
    {
        const auto pixel = Controls::inWindow(point);
        return MAKELPARAM(static_cast<int>(pixel.x), static_cast<int>(pixel.y));
    }
    void send(UINT message, WPARAM first, LPARAM second)
    {
        PostMessageW(_window, message, first, second);
        GoldenRunner::runFrames(1);
    }

    HWND _window;
};

#endif

} // namespace

std::string InputCheck::run()
{
#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32
    RefPtr<Controls> controls = showControls();
    GoldenRunner::runFrames(2);
    Player player;
    std::string problem;
    const auto expect = [&](const std::string& action, const std::string& reports) {
        GoldenRunner::runFrames(2);
        if (problem.empty() && controls->log != reports)
            problem = action + ": \"" + controls->log + "\" instead of \"" + reports + "\"";
        controls->log.clear();
    };
    const auto at = [&](Widget* widget, float x = 0, float y = 0) { return widget->getParent()->convertToWorldSpace(widget->getPosition()) + Vec2(x, y); };

    player.click(at(controls->button));
    expect("clicking the button", "button began\nbutton ended\n");
    player.press(at(controls->button));
    player.moveTo(at(controls->button, 0, 120));
    player.release(at(controls->button, 0, 120));
    expect("leaving the button", "button began\nbutton canceled\n");
    player.click(at(controls->box));
    expect("the check box", "box selected\n");
    player.click(at(controls->box));
    expect("the check box again", "box unselected\n");
    player.click(at(controls->box));
    expect("the check box once more", "box selected\n");

    const float width = controls->slider->getContentSize().width;
    player.drag(at(controls->slider, -width / 2 + 1), at(controls->slider, width * 0.255f)); // between two values, whatever the size of the window
    expect("the slider", "slider 75\n");

    player.click(at(controls->list, 0, 60));
    expect("the first item of the list", "item 0\n");
    player.drag(at(controls->list, 0, -40), at(controls->list, 0, 50));
    expect("scrolling the list", "");
    player.click(at(controls->list, 0, 60));
    expect("an item after scrolling", "item 3\n");

    player.click(at(controls->field));
    expect("the text field", "field attached ''\n");
    player.type(u"ab\u4e2d");
    expect("typing", "field inserted 'a'\nfield inserted 'ab'\nfield inserted 'ab\xe4\xb8\xad'\n");
    player.key(VK_BACK);
    expect("deleting", "key 7 pressed\nfield deleted 'ab'\nkey 7 released\n");
    player.click(Vec2(240, 20));
    expect("leaving the text field", "fingers began 1\nfield detached 'ab'\nfingers ended 1\n");
    player.key('W');
    expect("a key", "key 146 pressed\nkey 146 released\n");

    player.click(at(controls->edit));
    expect("the edit box", "edit began\n");
    if (const auto editor = player.editor())
    {
        player.typeInto(editor, u"x\u4e2d1");
        expect("typing into the edit box", "edit changed 'x'\nedit changed 'x\xe4\xb8\xad'\nedit changed 'x\xe4\xb8\xad""1'\n");
        player.typeInto(editor, u"\r");
        expect("finishing the edit box", "edit ended 'x\xe4\xb8\xad""1'\nedit returned\n");
    }
    else if (problem.empty())
    {
        problem = "the edit box has no window";
    }
    std::replace(problem.begin(), problem.end(), '\n', '|'); // The result is one line.
    if (!problem.empty())
        return problem;

    // Everything looks as if it was set by the program.
    std::vector<unsigned char> actual, expected;
    int pixelWidth = 0, pixelHeight = 0;
    const auto offset = controls->list->getInnerContainerPosition();
    GoldenRunner::captureFrame(actual, pixelWidth, pixelHeight);
    auto fresh = showControls();
    fresh->box->setSelected(true);
    fresh->slider->setPercent(75);
    fresh->field->setString("ab");
    fresh->edit->setText("x\xe4\xb8\xad""1");
    fresh->list->forceDoLayout();
    fresh->list->setInnerContainerPosition(offset);
    GoldenRunner::runFrames(3);
    GoldenRunner::captureFrame(expected, pixelWidth, pixelHeight);
    int different = 0;
    for (size_t i = 0; i < expected.size(); i += 4)
        different += memcmp(&actual[i], &expected[i], 3) != 0;
    if (different)
    {
        for (const auto& picture : {std::make_pair("actual", &actual), std::make_pair("expected", &expected)})
        {
            auto image = new Image();
            image->initWithRawData(picture.second->data(), picture.second->size(), pixelWidth, pixelHeight, 8);
            image->saveToFile(GoldenRunner::option("CC_GOLDEN_OUT", ".") + "/input_" + picture.first + ".png", true);
            image->release();
        }
        return std::to_string(different) + " pixels differ from controls that were set by the program";
    }
    return "";
#else
    return "";
#endif
}

void InputCheck::hold()
{
    Director::getInstance()->setDisplayStats(false);
    auto controls = showControls();
    const auto path = FileUtils::getInstance()->getWritablePath();
    if (auto file = fopen((path + "input.txt").c_str(), "w"))
        fclose(file);
    controls->onReport = [path](const std::string& text) {
        if (auto file = fopen((path + "input.txt").c_str(), "a"))
        {
            fprintf(file, "%s\n", text.c_str());
            fclose(file);
        }
    };
    if (auto file = fopen((path + "controls.txt").c_str(), "w"))
    {
        for (const auto& control : controls->controls())
        {
            const auto position = Controls::inWindow(control.second->getPosition());
            const auto size = control.second->getContentSize() * Director::getInstance()->getOpenGLView()->getScaleX();
            fprintf(file, "%s %d %d %d %d\n", control.first.c_str(), static_cast<int>(position.x), static_cast<int>(position.y), static_cast<int>(size.width), static_cast<int>(size.height));
        }
        fclose(file);
    }
}
