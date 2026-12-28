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

#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

/**
 * Rendering checks that decide by themselves whether they pass, so they need no reference screenshots and
 * run on every platform. GoldenRunner runs them after the test cases of the menu.
 *
 * Most of them compare two ways to reach the same picture. The property checks change a node at random
 * for several frames and expect exactly the picture of a new node that was given the final values at once:
 * a cache that is not refreshed, or data that reaches the wrong frame, makes the two differ.
 */
class RenderRegression
{
public:
    struct Case
    {
        std::string name;
        /** Returns an empty string on success, otherwise what went wrong. */
        std::function<std::string()> run;
    };

    static const std::vector<Case>& cases();

    /**
     * Destroys everything the graphics API holds, as when Android takes the graphics context away. The engine has to
     * bring it back within the next frames. Returns false where the engine does not support that.
     */
    static bool loseContext();

    /** What happens to the engine when the app goes to the background, where nothing can be executed, and comes back. */
    static void enterBackground();
    static void leaveBackground();

    /** How many buffers, textures and programs exist. Always 0 where the engine cannot tell. */
    static size_t countResources();
    static std::map<std::string, int> listResources();

    /** Returns when everything recorded so far has been executed. */
    static void waitForRenderThread();
    /** One line for every command that is recorded and not executed yet, to see what a frame consists of. */
    static std::string describePacket();
    /** Memory and pipelines of the Vulkan backend. Empty if another one draws. */
    static std::string describeVulkan();

    /**
     * Stops the main thread and the render thread at random points for up to a few milliseconds. Whatever depends on which
     * of them is faster comes out differently then. Without a render thread it does nothing.
     */
    static void disturbThreads(bool enabled);

    /**
     * Shows a scene with one of everything and keeps running like a game, so a script can send the app to the background
     * and compare the screen before and after. If `busy`, it loads images, reads textures back and takes screenshots all
     * the time and writes to "hold.txt" how many of these requests were answered.
     */
    static void hold(bool busy);
};
