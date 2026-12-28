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

#include "platform/CCPlatformConfig.h"

#if CC_TARGET_PLATFORM == CC_PLATFORM_WIN32

#include "platform/CCGL.h"

#include <windows.h>
#include <intrin.h>

#include <cstdio>
#include <string>

/**
 * Writes down or times every OpenGL call of a program on Windows. It replaces the entries the program calls OpenGL
 * through, so all engine versions are looked at in the same way. Included by GoldenRunner.cpp only.
 */
namespace GLProbe {

// The functions engines call while they draw. Loading needs more, but that is not looked at.
#define GL_PROBE_BUILTIN(X) \
    X(glDrawElements) X(glDrawArrays) X(glEnable) X(glDisable) X(glBlendFunc) X(glColorMask) X(glDepthFunc) X(glDepthMask) \
    X(glStencilFunc) X(glStencilOp) X(glStencilMask) X(glScissor) X(glViewport) X(glCullFace) X(glFrontFace) X(glLineWidth) \
    X(glClear) X(glClearColor) X(glClearDepth) X(glClearStencil) X(glBindTexture) X(glTexParameteri) X(glTexImage2D) \
    X(glTexSubImage2D) X(glPixelStorei) X(glGetIntegerv) X(glGetFloatv) X(glGetBooleanv) X(glIsEnabled) X(glGetError)

#define GL_PROBE_EXTENSION(X) \
    X(glActiveTexture) X(glBlendFuncSeparate) X(glBlendEquation) X(glBlendEquationSeparate) X(glStencilFuncSeparate) \
    X(glStencilOpSeparate) X(glStencilMaskSeparate) X(glUseProgram) X(glUniform1i) X(glUniform1f) X(glUniform2f) \
    X(glUniform3f) X(glUniform4f) X(glUniform1iv) X(glUniform2iv) X(glUniform3iv) X(glUniform4iv) X(glUniform1fv) \
    X(glUniform2fv) X(glUniform3fv) X(glUniform4fv) X(glUniformMatrix2fv) X(glUniformMatrix3fv) X(glUniformMatrix4fv) \
    X(glBindBuffer) X(glBufferData) X(glBufferSubData) X(glMapBuffer) X(glUnmapBuffer) X(glEnableVertexAttribArray) \
    X(glDisableVertexAttribArray) X(glVertexAttribPointer) X(glBindVertexArray) X(glBindFramebuffer) \
    X(glFramebufferTexture2D) X(glFramebufferRenderbuffer) X(glBindRenderbuffer) X(glCompressedTexImage2D)

enum Function
{
#define X(name) ID_##name,
    GL_PROBE_BUILTIN(X) GL_PROBE_EXTENSION(X)
#undef X
    FUNCTION_COUNT
};

enum class Mode
{
    OFF,
    LOG,  ///< Every call with its arguments.
    TIME, ///< How long the calls take.
};

/** What one thread spent in OpenGL. */
struct Side
{
    unsigned long long ticks = 0;
    unsigned int calls = 0;
    LARGE_INTEGER firstCall = {}; ///< Of the current frame, 0 if there was none yet.
};

Mode s_mode = Mode::OFF;
FILE* s_file = nullptr;
DWORD s_mainThread = 0;
DWORD s_otherThread = 0; ///< The render thread, if there is one.
Side s_sides[2];         ///< Main thread, render thread.

inline std::string text(const void* value) { return std::to_string(static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(value))); }
inline std::string text(double value) { return std::to_string(value); }
inline std::string text(float value) { return std::to_string(value); }
template <typename T>
std::string text(T value) { return std::to_string(value); }
template <typename T>
std::string text(T* value) { return text(static_cast<const void*>(value)); }

inline void append(std::string&) {}
template <typename First, typename... Rest>
void append(std::string& line, First first, Rest... rest)
{
    line += ' ';
    line += text(first);
    append(line, rest...);
}

/** Tells apart calls that pass other data at the same address. */
inline std::string content(const void* data, size_t size)
{
    if (!data)
        return " #none";
    unsigned int hash = 2166136261u;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ static_cast<const unsigned char*>(data)[i]) * 16777619u;
    return " #" + std::to_string(hash);
}

template <int function>
struct Id
{
};
template <int function, typename... Arguments>
std::string describeData(Id<function>, Arguments...) { return ""; }
inline std::string describeData(Id<ID_glBufferData>, GLenum, GLsizeiptr size, const void* data, GLenum) { return content(data, size); }
inline std::string describeData(Id<ID_glBufferSubData>, GLenum, GLintptr, GLsizeiptr size, const void* data) { return content(data, size); }
#define X(name, type, count) \
    inline std::string describeData(Id<ID_##name>, GLint, GLsizei n, const type* data) { return content(data, n * count * sizeof(type)); }
X(glUniform1iv, GLint, 1) X(glUniform2iv, GLint, 2) X(glUniform3iv, GLint, 3) X(glUniform4iv, GLint, 4)
X(glUniform1fv, GLfloat, 1) X(glUniform2fv, GLfloat, 2) X(glUniform3fv, GLfloat, 3) X(glUniform4fv, GLfloat, 4)
#undef X
#define X(name, count) \
    inline std::string describeData(Id<ID_##name>, GLint, GLsizei n, GLboolean, const GLfloat* data) { return content(data, n * count * sizeof(GLfloat)); }
X(glUniformMatrix2fv, 4) X(glUniformMatrix3fv, 9) X(glUniformMatrix4fv, 16)
#undef X

inline const char* nameOf(int function)
{
    static const char* names[] = {
#define X(name) #name,
        GL_PROBE_BUILTIN(X) GL_PROBE_EXTENSION(X)
#undef X
    };
    return names[function];
}

/** Times the calls of the enclosing scope. */
class Timer
{
public:
    Timer()
    : _side(s_sides[GetCurrentThreadId() != s_mainThread])
    {
        if (!_side.firstCall.QuadPart)
        {
            QueryPerformanceCounter(&_side.firstCall);
            if (&_side == s_sides + 1)
                s_otherThread = GetCurrentThreadId();
        }
        _begin = __rdtsc();
    }
    ~Timer()
    {
        _side.ticks += __rdtsc() - _begin;
        ++_side.calls;
    }

private:
    Side& _side;
    unsigned long long _begin;
};

template <int function, typename Pointer>
struct Hook;

template <int function, typename Result, typename... Arguments>
struct Hook<function, Result(__stdcall*)(Arguments...)>
{
    static Result(__stdcall* s_original)(Arguments...);

    static Result __stdcall call(Arguments... arguments)
    {
        if (s_mode == Mode::TIME)
        {
            Timer timer;
            return s_original(arguments...);
        }
        if (s_mode == Mode::LOG && s_file)
        {
            std::string line = nameOf(function);
            append(line, arguments...);
            line += describeData(Id<function>(), arguments...);
            fprintf(s_file, "%s\n", line.c_str());
        }
        return s_original(arguments...);
    }
};

template <int function, typename Result, typename... Arguments>
Result(__stdcall* Hook<function, Result(__stdcall*)(Arguments...)>::s_original)(Arguments...) = nullptr;

/** Replaces a function the program imports from opengl32.dll. */
inline bool replaceImport(void* original, void* replacement)
{
    bool found = false;
    auto base = reinterpret_cast<BYTE*>(GetModuleHandle(nullptr));
    auto headers = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto imports = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; imports->Name; ++imports)
    {
        for (auto entry = reinterpret_cast<void**>(base + imports->FirstThunk); *entry; ++entry)
        {
            if (*entry != original)
                continue;
            DWORD protection;
            VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &protection);
            *entry = replacement;
            VirtualProtect(entry, sizeof(*entry), protection, &protection);
            found = true;
        }
    }
    return found;
}

/** Call once, on the main thread, after the window was created. */
inline void install()
{
    if (s_mainThread)
        return;
    s_mainThread = GetCurrentThreadId();
    const auto library = GetModuleHandleA("opengl32.dll");
#define X(name)                                                                                   \
    {                                                                                             \
        typedef Hook<ID_##name, decltype(&::name)> Replacement;                                   \
        Replacement::s_original = reinterpret_cast<decltype(&::name)>(GetProcAddress(library, #name)); \
        replaceImport(reinterpret_cast<void*>(Replacement::s_original), reinterpret_cast<void*>(&Replacement::call)); \
    }
    GL_PROBE_BUILTIN(X)
#undef X
#define X(name)                                                        \
    if (name)                                                          \
    {                                                                  \
        typedef Hook<ID_##name, std::decay<decltype(name)>::type> Replacement; \
        Replacement::s_original = name;                                \
        name = &Replacement::call;                                     \
    }
    GL_PROBE_EXTENSION(X)
#undef X
}

inline double ticksPerMicrosecond()
{
    static const double result = [] {
        LARGE_INTEGER frequency, begin, now;
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&begin);
        const auto ticks = __rdtsc();
        do
            QueryPerformanceCounter(&now);
        while (now.QuadPart - begin.QuadPart < frequency.QuadPart / 50);
        return (__rdtsc() - ticks) / 20000.0;
    }();
    return result;
}

inline void __stdcall doNothing(GLenum) {}

/** What timing adds to one call: to the measured time itself, and to the time of the caller. In microseconds. */
inline void measureOverhead(double& inside, double& outside)
{
    typedef Hook<FUNCTION_COUNT, void(__stdcall*)(GLenum)> Empty;
    Empty::s_original = &doNothing;
    void(__stdcall* volatile direct)(GLenum) = &doNothing;
    void(__stdcall* volatile hooked)(GLenum) = &Empty::call;
    const int count = 200000;
    const Side before = s_sides[0];
    const auto begin = __rdtsc();
    for (int i = 0; i < count; ++i)
        direct(0);
    const auto middle = __rdtsc();
    s_mode = Mode::TIME;
    for (int i = 0; i < count; ++i)
        hooked(0);
    s_mode = Mode::OFF;
    const auto end = __rdtsc();
    inside = (s_sides[0].ticks - before.ticks) / ticksPerMicrosecond() / count;
    outside = (static_cast<double>(end - middle) - static_cast<double>(middle - begin)) / ticksPerMicrosecond() / count;
    s_sides[0] = before;
}

} // namespace GLProbe

#endif
