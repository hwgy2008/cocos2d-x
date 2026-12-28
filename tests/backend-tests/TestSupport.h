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

#include <cstdint>
#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

/** A failed check is reported with its values and does not stop the test, so one run shows every problem. */
class TestRegistry
{
public:
    struct Test
    {
        std::string name;
        std::function<void()> body;
    };

    static std::vector<Test>& tests()
    {
        static std::vector<Test> list;
        return list;
    }
    static int& failures()
    {
        static int count = 0;
        return count;
    }
    static int& checks()
    {
        static int count = 0;
        return count;
    }
    static void fail(const char* file, int line, const std::string& message)
    {
        ++failures();
        printf("    FAILED %s:%d: %s\n", file, line, message.c_str());
    }
};

struct TestRegistrar
{
    TestRegistrar(const char* name, std::function<void()> body)
    {
        TestRegistry::tests().push_back({name, std::move(body)});
    }
};

#define TEST(name)                                      \
    static void name();                                 \
    static TestRegistrar registrar_##name(#name, name); \
    static void name()

#define CHECK(condition, message)                               \
    do                                                          \
    {                                                           \
        ++TestRegistry::checks();                               \
        if (!(condition))                                       \
        {                                                       \
            std::ostringstream text;                            \
            text << message << " [" #condition "]";             \
            TestRegistry::fail(__FILE__, __LINE__, text.str()); \
        }                                                       \
    } while (false)

#define CHECK_EQUAL(actual, expected, message)                                            \
    do                                                                                    \
    {                                                                                     \
        ++TestRegistry::checks();                                                         \
        const auto actualValue = (actual);                                                \
        const auto expectedValue = (expected);                                            \
        if (!(actualValue == expectedValue))                                              \
        {                                                                                 \
            std::ostringstream text;                                                      \
            text << message << ": expected " << expectedValue << ", got " << actualValue; \
            TestRegistry::fail(__FILE__, __LINE__, text.str());                           \
        }                                                                                 \
    } while (false)

/** FNV-1a, used by the reference model and by the recording executor on data each of them keeps on its own. */
class Hash
{
public:
    Hash& bytes(const void* data, std::size_t size)
    {
        auto p = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i)
            _value = (_value ^ p[i]) * 1099511628211ull;
        return *this;
    }
    template <typename T>
    Hash& add(T value)
    {
        const uint64_t wide = static_cast<uint64_t>(value);
        return bytes(&wide, sizeof(wide));
    }
    uint64_t value() const { return _value; }

private:
    uint64_t _value = 1469598103934665603ull;
};
