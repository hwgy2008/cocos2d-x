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

#include "RenderExecutor.h"

#include <set>

CC_BACKEND_BEGIN

/** What a game can do wrong. */
enum class Mistake : uint32_t
{
    DESTROYED_BUFFER,
    BUFFER_RANGE,
    EMPTY_BUFFER,
    OUTDATED_BUFFER,
    INDEX_RANGE,
    INDEX_ALIGNMENT,
    VERTEX_RANGE,
    MISSING_LAYOUT,
    UNIFORM_SIZE,
    DESTROYED_TEXTURE,
    TEXTURE_KIND,
    TEXTURE_UNIT,
    TEXTURE_READS_TARGET,
    UPLOAD_RANGE,
    UPLOAD_SIZE,
    DESTROYED_TARGET,
    NO_TARGET,
    SEPARATE_STENCIL,
    READ_RANGE,
    READ_FORMAT,
    NATIVE_CALL,
};

/**
 * Tells the main thread about problems, each of them once. What is wrong in one frame is usually wrong in all that follow, and
 * the first message says everything.
 */
class ErrorLog
{
public:
    explicit ErrorLog(ExecutorReports& reports)
    : _reports(reports)
    {
    }

    /** `subject` tells objects with the same problem apart. The text is only made if it is needed. */
    template <typename Tag, typename Describe>
    void report(Mistake mistake, Handle<Tag> subject, Describe&& describe)
    {
        if (isNew(static_cast<uint64_t>(mistake) + 1, uint64_t(subject.generation) << 32 | subject.index))
            _reports.error(describe());
    }
    void report(const std::string& message)
    {
        if (isNew(0, std::hash<std::string>()(message)))
            _reports.error(message);
    }
    /** The graphics device is a new one, so everything can happen again. */
    void clear() { _known.clear(); }

private:
    static constexpr std::size_t LIMIT = 256;
    bool isNew(uint64_t kind, uint64_t subject)
    {
        if (_known.size() > LIMIT || !_known.emplace(kind, subject).second)
            return false;
        if (_known.size() <= LIMIT)
            return true;
        _reports.error("there were too many different problems, new ones are not shown any more");
        return false;
    }

    ExecutorReports& _reports;
    std::set<std::pair<uint64_t, uint64_t>> _known;
};

CC_BACKEND_END
