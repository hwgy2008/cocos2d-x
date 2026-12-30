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

#include "platform/CCPlatformMacros.h"
#include "renderer/backend/SurfaceHost.h"

#include <EGL/egl.h>
#include <android/native_window.h>
#include <functional>
#include <memory>
#include <vector>

NS_CC_BEGIN

namespace backend
{
class VKContext;
}

/**
 * The window and the graphics context that draws into it, for use by the render thread.
 *
 * GLSurfaceView gives its own thread a context and a surface. When there is a render thread, Cocos2dxGLSurfaceView
 * makes that surface an invisible placeholder and passes the window to this class instead. The context lives as long
 * as the process: when the app goes to the background only the window is taken away from it, so no resource is lost.
 *
 * Vulkan needs the window for itself in every threading mode. Then this class only passes it on and has no context.
 */
class WindowSurface final : public backend::SurfaceHost
{
public:
    static WindowSurface& getInstance();

    /**
     * Replaces the window. When this returns nobody uses the previous one any more.
     * @param owner Names the view that shows the window. There can be a new one before the old one is gone.
     * @param configId The EGL_CONFIG_ID to create the context with. Ignored once there is a context.
     * @param clientVersion See getContextAttributes(). Ignored once there is a context.
     */
    void setWindow(ANativeWindow* window, int owner, int configId, int clientVersion);
    /** Takes the window away, unless another view has replaced it already. When this returns nobody uses it any more. */
    void removeWindow(int owner);
    /** How many refreshes of the display a frame stays at least, 1 by default. 0 does not wait for the display. */
    void setSwapInterval(int interval);
    /** For tests: the next present() behaves as if the driver had lost the context. Call on the thread that presents. */
    void simulateContextLoss() { _isLossSimulated = true; }

    /**
     * Reports once when OpenGL was called on the thread of the view although the window belongs to the render thread.
     * Such calls reach a context nobody sees and are lost silently. Call on the main thread, debug builds do so every frame.
     */
    void reportStrayCalls();
    /** False if the view keeps the window for itself. */
    bool isAvailable() const { return _configId != 0; }
    /** Whether the view has to pass its window to this class. Decided once, before the first window. */
    bool wantsWindow();
    /** What frames are shown through. Only valid if isAvailable(). */
    backend::SurfaceHost* getHost();

    /**
     * Call on the thread of the view before every frame. An app can have several views, which all have a thread of their
     * own, and a context as well if they keep their windows. When another one shows the game from now on, the engine moves
     * to its thread and creates the resources in its context.
     * @param isNew Whether the context was just created. It can look the same as one that is gone.
     */
    void followView(bool isNew);

    /**
     * Runs the work with a graphics context that is destroyed afterwards, for a thread that has none at the moment.
     * Returns false if there could not be one.
     */
    static bool runWithTemporaryContext(const std::function<void()>& work);

    /**
     * What to create a context with, so that it has the newest version of OpenGL ES there is: 3.2, 3.1, 3.0 or 2.0. Start with attempt 0 and go on
     * while eglCreateContext fails. A driver can give a newer version than it was asked for, so what a context can do is only told by GL_VERSION.
     *
     * Use what worked again if the context has to be replaced. The engine has decided by its version what to use, and another attempt could
     * give an older one if the driver fails for a reason of its own.
     * @param clientVersion The major version the app wants, 0 for the newest.
     * @return Attributes for eglCreateContext, empty if there is nothing left to try.
     */
    static std::vector<EGLint> getContextAttributes(int clientVersion, int attempt);

    bool attachToThread() override;
    void detachFromThread() override;
    bool sharesMainThread() const override { return true; }
    bool present() override;
    bool ensureContext() override;

private:
    WindowSurface() = default;

    void replaceWindow(ANativeWindow* window, int owner);
    bool usesVulkan() const;
    /** Returns EGL_NO_CONTEXT if it fails. Otherwise `attributes` is what worked, and the only thing that is tried if it was not empty before. */
    static EGLContext createContext(EGLDisplay display, EGLConfig config, int clientVersion, std::vector<EGLint>& attributes);
    bool createContext();
    bool replaceContext();
    void createSurface();
    void destroySurface();
    EGLint makeCurrent();

    int _configId = 0;
    int _clientVersion = 0;
    std::vector<EGLint> _contextAttributes; ///< What the first context was created with. Only kept in memory, the next start of the app tries again.
    int _swapInterval = 1;
    ANativeWindow* _window = nullptr;
    int _windowOwner = 0;
    EGLDisplay _display = EGL_NO_DISPLAY;
    EGLConfig _config = nullptr;
    EGLContext _context = EGL_NO_CONTEXT;
    EGLSurface _surface = EGL_NO_SURFACE;     ///< Shows the window, EGL_NO_SURFACE while there is none.
    EGLSurface _placeholder = EGL_NO_SURFACE; ///< Keeps the context usable without a window.
    bool _canGoWithoutSurface = false;
    bool _isLossSimulated = false;

#ifdef CC_USE_VULKAN
    std::shared_ptr<backend::VKContext> _vulkan; ///< Until the first window shows whether it can be used.
#endif

    EGLContext _viewContext = EGL_NO_CONTEXT; ///< Of the view the engine draws in, if that keeps its window.

    // What the view had made current on the thread that called attachToThread.
    EGLContext _previousContext = EGL_NO_CONTEXT;
    EGLSurface _previousDraw = EGL_NO_SURFACE;
    EGLSurface _previousRead = EGL_NO_SURFACE;
};

NS_CC_END
