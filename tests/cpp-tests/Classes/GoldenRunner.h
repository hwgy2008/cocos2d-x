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

#include <string>
#include <vector>

namespace cocos2d
{
class GLView;
}

/**
 * Deterministic test runner: fixed delta time, fixed random seeds, no wall clock.
 * Runs every cpp-tests case plus the workload scenes, then either writes a screenshot per case and runs
 * the checks of RenderRegression (mode=capture) or reports frame times of the workload scenes (mode=bench).
 *
 * Options come from environment variables, or from "golden.cfg" (key=value lines) in the writable
 * path on platforms where a process cannot be given an environment:
 *   CC_GOLDEN_MODE    capture | bench | hold (keeps showing RenderRegression::hold instead of running cases)
 *   CC_GOLDEN_HOLD    idle | busy
 *   CC_GOLDEN_OUT     output directory, must exist
 *   CC_GOLDEN_FILTER  comma separated substrings of "Suite/Case"; empty runs everything
 *   CC_GOLDEN_SHARD   i/n, run only cases whose index % n == i
 *   CC_GOLDEN_START   skip cases with a smaller index
 *   CC_GOLDEN_FRAMES  frames to run per case
 *   CC_GOLDEN_SAVE    0 records only the hash of a screenshot
 *   CC_GOLDEN_THREADS single | multi | view, ignored by engine versions without a render thread. "view" asks for a
 *                     render thread but uses a GLView that does not support one, as projects may have written it
 *   CC_GOLDEN_LOSE_CONTEXT 1 destroys the graphics context halfway through every case; the pictures must not change
 *   CC_GOLDEN_VSYNC   1 waits for the display like a game does, to see how evenly frames arrive
 *   CC_GOLDEN_FULLSCREEN 1 also runs the cases that cover the whole screen
 *   CC_GOLDEN_SPINE   n also runs a workload for each mode of spine. The skeletons are n times as large as with 1, where the
 *                     GPU has little to do
 *   CC_GOLDEN_COUNT   n also runs the workloads that need a number of nodes, such as Battle and Streaks
 *   CC_GOLDEN_CORES   Android only: a hexadecimal mask of the cores that bench runs on
 *   CC_GOLDEN_HINT    1 turns on Renderer::setPerformanceHintEnabled
 */
class GoldenRunner
{
public:
    /** True when a mode was requested. Safe to call before the GLView exists. */
    static bool isRequested();
    /** Desktop only: the next window stays hidden. Call before creating the GLView. */
    static void hideWindow();
    /** Desktop only: turns vertical sync off. Call after creating the GLView and before Director::setOpenGLView. */
    static void disableVerticalSync(cocos2d::GLView* view);
    /**
     * Desktop only, for CC_GOLDEN_UPRIGHT with OpenGL: draws into a texture instead of the window. The first row of windows
     * is the highest one, that of textures the lowest one, and pixels that lie exactly on an edge depend on it. Call it
     * together with disableVerticalSync().
     */
    static void drawUpright(cocos2d::GLView* view);
    /** Applies CC_GOLDEN_THREADS. Call from AppDelegate::initGLContextAttrs, later is too late on Android. */
    static void selectRenderThreadMode();
    /** Runs all selected cases on the calling thread. Returns the number of cases that ran. */
    static int run();
#if CC_TARGET_PLATFORM == CC_PLATFORM_ANDROID
    /// Runs once the window is on the screen, and ends the program afterwards. Before that nothing is put together with
    /// the rest of the screen, so measured times would not contain it.
    static void runWhenVisible();
#endif
    static std::string option(const char* name, const std::string& fallback);
    static void runFrames(int count);
    /** Draws one more frame and returns its pixels, RGBA with the first row on top. */
    static bool captureFrame(std::vector<unsigned char>& pixels, int& width, int& height);
};
