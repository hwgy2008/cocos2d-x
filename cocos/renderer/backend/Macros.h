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

#define CC_BACKEND_BEGIN  namespace cocos2d{ namespace backend{
#define CC_BACKEND_END    }}

#define MAX_COLOR_ATTCHMENT 1

#define MAX_INFLIGHT_BUFFER 3

// Which lock protects what is shared between threads. Clang checks it with -Wthread-safety and
// _LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS, which the Android build turns on; other compilers ignore it.
#if defined(__clang__)
    #define CC_GUARDED_BY(lock) __attribute__((guarded_by(lock)))
    #define CC_REQUIRES(lock) __attribute__((requires_capability(lock)))
    #define CC_SCOPED_LOCK __attribute__((scoped_lockable))
    #define CC_ACQUIRES(lock) __attribute__((acquire_capability(lock)))
    #define CC_RELEASES() __attribute__((release_capability()))
#else
    #define CC_GUARDED_BY(lock)
    #define CC_REQUIRES(lock)
    #define CC_SCOPED_LOCK
    #define CC_ACQUIRES(lock)
    #define CC_RELEASES()
#endif
