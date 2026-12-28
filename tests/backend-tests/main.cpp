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

#include "TestSupport.h"

#include <chrono>
#include <cstring>

/** Runs all tests, or those whose name contains one of the arguments. The exit code is the number of failed tests. */
int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    int failed = 0, ran = 0;
    for (const auto& test : TestRegistry::tests())
    {
        bool selected = argc < 2;
        for (int i = 1; i < argc; ++i)
            selected = selected || strstr(test.name.c_str(), argv[i]);
        if (!selected)
            continue;
        const int failuresBefore = TestRegistry::failures(), checksBefore = TestRegistry::checks();
        const auto begin = std::chrono::steady_clock::now();
        printf("%s\n", test.name.c_str());
        test.body();
        const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
        const int failures = TestRegistry::failures() - failuresBefore;
        printf("    %s, %d checks, %d ms\n", failures ? "FAILED" : "ok", TestRegistry::checks() - checksBefore, static_cast<int>(milliseconds));
        ++ran;
        failed += failures ? 1 : 0;
    }
    printf("%d tests, %d failed\n", ran, failed);
    return ran ? failed : 1;
}
