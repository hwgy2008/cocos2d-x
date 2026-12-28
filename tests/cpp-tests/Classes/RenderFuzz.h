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
#include <string>

/**
 * Scenes put together at random. The regression checks look at one control at a time, these look at how controls work
 * together: clipping in lists in clipping, scrolling by touch, nodes that come and go, and the order of events.
 *
 * A number always makes the same scene, so the pictures and traces of two builds or two modes can be compared.
 */
class RenderFuzz
{
public:
    /** Shows a scene, changes it several times and calls `onPicture` after each change. */
    static void runScene(int seed, const std::function<void(int)>& onPicture);

    /** Adds, removes and pauses listeners and dispatches events, also from inside of callbacks. Returns what was called. */
    static std::string traceEvents(int seed);

    /** Returns in which order a frame calls the game: updates, actions, nodes, render callbacks and frame events. */
    static std::string traceFrame(int seed);

    /** Lets nodes come and go in every way while the app goes through everything. Returns what is wrong afterwards. */
    static std::string checkLifetimes(int seed);

    /** Finds kinds of nodes that leave graphics resources behind when they are destroyed. */
    static std::string checkLeaks();
};
