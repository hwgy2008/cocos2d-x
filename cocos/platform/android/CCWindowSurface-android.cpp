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
#include "platform/android/CCWindowSurface-android.h"
#include "base/CCDirector.h"
#include "renderer/CCRenderer.h"
#include "renderer/backend/Device.h"
#include "renderer/backend/thread/FrameScheduler.h"
#ifdef CC_USE_VULKAN
#include "renderer/backend/vulkan/VKContext.h"
#endif

#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <cstdio>
#include <cstring>
#include <jni.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "WindowSurface", __VA_ARGS__)

NS_CC_BEGIN

#ifdef CC_USE_VULKAN
/** What takes the place of WindowSurface when Vulkan is used. */
static backend::VKWindow& vulkanWindow()
{
    static backend::VKWindow window;
    return window;
}
#endif

WindowSurface& WindowSurface::getInstance()
{
    static WindowSurface instance;
    return instance;
}

bool WindowSurface::usesVulkan() const
{
#ifdef CC_USE_VULKAN
    return backend::VKContext::active() != nullptr;
#else
    return false;
#endif
}

backend::SurfaceHost* WindowSurface::getHost()
{
#ifdef CC_USE_VULKAN
    if (usesVulkan())
        return &vulkanWindow();
#endif
    return this;
}

bool WindowSurface::wantsWindow()
{
    // Another view of a running app has to do what the first one did.
    if (backend::Device::getExistingInstance())
        return isAvailable();
#ifdef CC_USE_VULKAN
    if (Renderer::getPreferredRenderBackend() == RenderBackend::VULKAN && !_vulkan && !usesVulkan())
    {
        std::string problem;
        _vulkan = backend::VKContext::create(problem);
        if (!_vulkan)
            log("cocos2d: OpenGL ES is used instead of Vulkan: %s", problem.c_str());
    }
    if (_vulkan || usesVulkan())
        return true;
#endif
    return Renderer::prefersRenderThread();
}

void WindowSurface::setWindow(ANativeWindow* window, int owner, int configId, int clientVersion)
{
    if (!backend::Device::getExistingInstance())
    {
        _configId = configId;
        _clientVersion = clientVersion;
#ifdef CC_USE_VULKAN
        std::string problem;
        if (_vulkan && _vulkan->supportsWindow(window, problem))
        {
            vulkanWindow().setSampleCount(GLView::getGLContextAttrs().multisamplingCount);
            backend::VKContext::setActive(std::move(_vulkan));
        }
        else if (_vulkan)
        {
            log("cocos2d: OpenGL ES is used instead of Vulkan: %s", problem.c_str());
        }
        _vulkan.reset();
#endif
    }
    replaceWindow(window, owner);
}

void WindowSurface::removeWindow(int owner)
{
    if (owner == _windowOwner)
        replaceWindow(nullptr, 0);
}

void WindowSurface::replaceWindow(ANativeWindow* window, int owner)
{
    _windowOwner = owner;
    const auto replace = [this, window] {
        destroySurface();
        if (_window)
            ANativeWindow_release(_window);
        _window = window;
#ifdef CC_USE_VULKAN
        vulkanWindow().setWindow(window);
#endif
        createSurface();
    };

    auto device = backend::Device::getExistingInstance();
    if (!device)
    {
        replace();
        return;
    }
    auto& scheduler = device->scheduler();
    scheduler.adoptMainThread(); // A new view has a thread of its own, and this is the first it does.
    scheduler.waitIdle();
    if (usesVulkan())
    {
        scheduler.runOnExecutor([&] {
            scheduler.executor().releaseWindow();
            replace();
        });
        return;
    }
    if (!window && !_canGoWithoutSurface && _placeholder == EGL_NO_SURFACE)
        scheduler.suspend(); // Without any surface the context cannot be current, so work has to wait for the next window.
    scheduler.runOnExecutor(replace);
    if (window)
    {
        // The context may be gone after a long time in the background.
        scheduler.checkContext();
        scheduler.resume();
    }
}

void WindowSurface::setSwapInterval(int interval)
{
    const auto apply = [&] {
        _swapInterval = interval;
        if (_surface != EGL_NO_SURFACE)
            eglSwapInterval(_display, interval);
#ifdef CC_USE_VULKAN
        vulkanWindow().setSwapInterval(interval);
#endif
    };
    if (auto device = backend::Device::getExistingInstance())
        device->scheduler().runOnExecutor(apply);
    else
        apply();
}

void WindowSurface::followView(bool isNew)
{
    const auto context = eglGetCurrentContext();
    if (!isNew && (isAvailable() || context == _viewContext))
        return;

    _viewContext = context;
    auto director = Director::getInstance();
    if (!backend::Device::getExistingInstance() || !director->getOpenGLView())
        return; // The game is about to start.

    auto& scheduler = backend::Device::getInstance()->scheduler();
    scheduler.adoptMainThread();
    director->resetMatrixStack();
    director->setProjection(director->getProjection());
    if (!isAvailable()) // The context of the render thread is still there.
        scheduler.executor().onContextLost();
    director->getRenderer()->recoverContext();
}

void WindowSurface::reportStrayCalls()
{
    static bool reported = false;
    if (reported || !isAvailable() || eglGetCurrentContext() == _context)
        return;
    GLint program = 0, texture = 0, buffer = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    if (!program && !texture && !buffer)
        return;
    reported = true;
    if (usesVulkan())
        LOGE("OpenGL was called, but the engine draws with Vulkan, so nothing of it is seen.");
    else
        LOGE("OpenGL was called on the main thread, but only the render thread can draw. Use NativeRenderCommand, or set "
             "RenderThreadMode::SINGLE_THREADED in AppDelegate::initGLContextAttrs.");
}

std::vector<EGLint> WindowSurface::getContextAttributes(int clientVersion, int attempt)
{
    static const EGLint VERSIONS[][2] = {{3, 2}, {3, 1}, {3, 0}, {2, 0}};
    // Before EGL 1.5 only the major version can be asked for, unless there is an extension. Anything else is an error then.
    const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    const auto version = eglQueryString(display, EGL_VERSION), extensions = eglQueryString(display, EGL_EXTENSIONS);
    int major = 0, minor = 0;
    const bool isKnown = version && sscanf(version, "%d.%d", &major, &minor) == 2;
    const bool hasMinorVersion = (isKnown && (major > 1 || minor >= 5)) || (extensions && strstr(extensions, "EGL_KHR_create_context"));
    for (const auto& item : VERSIONS)
    {
        if ((clientVersion && item[0] != clientVersion) || (item[1] && !hasMinorVersion) || attempt-- > 0)
            continue;
        if (item[1])
            return {EGL_CONTEXT_CLIENT_VERSION, item[0], EGL_CONTEXT_MINOR_VERSION_KHR, item[1], EGL_NONE};
        return {EGL_CONTEXT_CLIENT_VERSION, item[0], EGL_NONE};
    }
    return {};
}

EGLContext WindowSurface::createContext(EGLDisplay display, EGLConfig config, int clientVersion, std::vector<EGLint>& attributes)
{
    if (!attributes.empty())
        return eglCreateContext(display, config, EGL_NO_CONTEXT, attributes.data());
    for (int attempt = 0;; ++attempt)
    {
        auto candidate = getContextAttributes(clientVersion, attempt);
        if (candidate.empty())
            return EGL_NO_CONTEXT;
        const auto context = eglCreateContext(display, config, EGL_NO_CONTEXT, candidate.data());
        if (context == EGL_NO_CONTEXT)
            continue;
        attributes = std::move(candidate);
        return context;
    }
}

bool WindowSurface::createContext()
{
    _display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (_display == EGL_NO_DISPLAY || !eglInitialize(_display, nullptr, nullptr))
    {
        LOGE("eglInitialize failed: %#x", eglGetError());
        return false;
    }

    const EGLint configAttributes[] = {EGL_CONFIG_ID, _configId, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(_display, configAttributes, &_config, 1, &count) || count == 0)
    {
        LOGE("the config %d of the view does not exist: %#x", _configId, eglGetError());
        return false;
    }

    _context = createContext(_display, _config, _clientVersion, _contextAttributes);
    if (_context == EGL_NO_CONTEXT)
    {
        LOGE("eglCreateContext failed: %#x", eglGetError());
        return false;
    }

    const auto extensions = eglQueryString(_display, EGL_EXTENSIONS);
    _canGoWithoutSurface = extensions && strstr(extensions, "EGL_KHR_surfaceless_context");
    EGLint surfaceTypes = 0;
    eglGetConfigAttrib(_display, _config, EGL_SURFACE_TYPE, &surfaceTypes);
    if (!_canGoWithoutSurface && (surfaceTypes & EGL_PBUFFER_BIT))
    {
        const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        _placeholder = eglCreatePbufferSurface(_display, _config, size);
    }
    return true;
}

bool WindowSurface::runWithTemporaryContext(const std::function<void()>& work)
{
    const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    const EGLint configAttributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    const EGLint surfaceAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint count = 0;
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) || !eglChooseConfig(display, configAttributes, &config, 1, &count) || count == 0)
        return false;

    // The same version as the real one, because it decides how shaders are compiled. The config is another one, so it may not work with that.
    auto attributes = getInstance()._contextAttributes;
    auto context = createContext(display, config, getInstance()._clientVersion, attributes);
    if (context == EGL_NO_CONTEXT && !attributes.empty())
    {
        attributes.clear();
        context = createContext(display, config, getInstance()._clientVersion, attributes);
    }
    const auto surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
    const bool isUsable = context != EGL_NO_CONTEXT && surface != EGL_NO_SURFACE && eglMakeCurrent(display, surface, surface, context);
    if (isUsable)
    {
        work();
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (surface != EGL_NO_SURFACE)
        eglDestroySurface(display, surface);
    if (context != EGL_NO_CONTEXT)
        eglDestroyContext(display, context);
    return isUsable;
}

void WindowSurface::createSurface()
{
    if (!_window || _context == EGL_NO_CONTEXT)
        return;
    _surface = eglCreateWindowSurface(_display, _config, _window, nullptr);
    if (_surface == EGL_NO_SURFACE)
        LOGE("eglCreateWindowSurface failed: %#x", eglGetError()); // Tried again when the next frame is shown.
    else
        makeCurrent();
}

void WindowSurface::destroySurface()
{
    if (_surface == EGL_NO_SURFACE)
        return;
    // A surface that is current would live on, and with it the use of the window.
    const auto surface = _surface;
    _surface = EGL_NO_SURFACE;
    makeCurrent();
    eglDestroySurface(_display, surface);
}

/** Returns what went wrong. */
EGLint WindowSurface::makeCurrent()
{
    const auto surface = _surface != EGL_NO_SURFACE ? _surface : _placeholder;
    const bool isUsable = surface != EGL_NO_SURFACE || _canGoWithoutSurface;
    if (!eglMakeCurrent(_display, surface, surface, isUsable ? _context : EGL_NO_CONTEXT))
    {
        const auto problem = eglGetError();
        LOGE("eglMakeCurrent failed: %#x", problem);
        return problem;
    }
    if (_surface != EGL_NO_SURFACE)
        eglSwapInterval(_display, _swapInterval); // belongs to the surface
    return EGL_SUCCESS;
}

bool WindowSurface::attachToThread()
{
    if (usesVulkan())
        return true;
    _previousContext = eglGetCurrentContext();
    _previousDraw = eglGetCurrentSurface(EGL_DRAW);
    _previousRead = eglGetCurrentSurface(EGL_READ);
    if (_context == EGL_NO_CONTEXT)
    {
        if (!createContext())
            return false;
        createSurface();
    }
    return makeCurrent() == EGL_SUCCESS;
}

void WindowSurface::detachFromThread()
{
    // GLSurfaceView expects to find its own context on its thread.
    const auto display = _display != EGL_NO_DISPLAY ? _display : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglMakeCurrent(display, _previousDraw, _previousRead, _previousContext);
    _previousContext = EGL_NO_CONTEXT;
    _previousDraw = _previousRead = EGL_NO_SURFACE;
}

bool WindowSurface::present()
{
    if (_context == EGL_NO_CONTEXT || _isLossSimulated)
        return replaceContext();
    if (_surface == EGL_NO_SURFACE)
    {
        createSurface();
        return true;
    }
    if (eglSwapBuffers(_display, _surface))
        return true;

    const auto problem = eglGetError();
    LOGE("eglSwapBuffers failed: %#x", problem);
    if (problem == EGL_CONTEXT_LOST)
        return replaceContext();
    destroySurface(); // The window is going away, then the next one is announced. Otherwise it gets a new surface.
    return true;
}

bool WindowSurface::ensureContext()
{
    if (_context != EGL_NO_CONTEXT && !_isLossSimulated && makeCurrent() != EGL_CONTEXT_LOST)
        return true;
    return replaceContext();
}

/** Returns false when there is a new context. Otherwise it is tried again when the next frame is shown. */
bool WindowSurface::replaceContext()
{
    LOGE("the graphics context was lost");
    _isLossSimulated = false;
    if (_display != EGL_NO_DISPLAY)
    {
        eglMakeCurrent(_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (_surface != EGL_NO_SURFACE)
            eglDestroySurface(_display, _surface);
        if (_placeholder != EGL_NO_SURFACE)
            eglDestroySurface(_display, _placeholder);
        if (_context != EGL_NO_CONTEXT)
            eglDestroyContext(_display, _context);
    }
    _surface = _placeholder = EGL_NO_SURFACE;
    _context = EGL_NO_CONTEXT;
    if (!createContext())
        return true;
    createSurface();
    if (_surface == EGL_NO_SURFACE)
        makeCurrent();
    return false;
}

NS_CC_END

extern "C"
{

JNIEXPORT jboolean JNICALL Java_org_cocos2dx_lib_Cocos2dxGLSurfaceView_nativeUsesRenderThread(JNIEnv*, jclass)
{
    return cocos2d::WindowSurface::getInstance().wantsWindow();
}

JNIEXPORT jintArray JNICALL Java_org_cocos2dx_lib_Cocos2dxGLSurfaceView_nativeGetContextAttributes(JNIEnv* env, jclass, jint clientVersion, jint attempt)
{
    const auto attributes = cocos2d::WindowSurface::getContextAttributes(clientVersion, attempt);
    if (attributes.empty())
        return nullptr;
    const auto result = env->NewIntArray(static_cast<jsize>(attributes.size()));
    if (result)
        env->SetIntArrayRegion(result, 0, static_cast<jsize>(attributes.size()), attributes.data());
    return result;
}

JNIEXPORT void JNICALL Java_org_cocos2dx_lib_Cocos2dxGLSurfaceView_nativeSetWindow(JNIEnv* env, jclass, jobject surface, jint owner, jint configId, jint clientVersion)
{
    cocos2d::WindowSurface::getInstance().setWindow(ANativeWindow_fromSurface(env, surface), owner, configId, clientVersion);
}

JNIEXPORT void JNICALL Java_org_cocos2dx_lib_Cocos2dxGLSurfaceView_nativeRemoveWindow(JNIEnv*, jclass, jint owner)
{
    cocos2d::WindowSurface::getInstance().removeWindow(owner);
}

}
