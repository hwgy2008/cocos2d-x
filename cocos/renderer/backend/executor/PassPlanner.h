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

#include "renderer/backend/stream/Commands.h"

CC_BACKEND_BEGIN

/** What the draws of a pass go to. */
struct PassTarget
{
    TextureHandle color, depth, stencil; ///< None of them is valid for the window.
    bool isWindow = true;
    bool usesColor = true, usesDepth = true, usesStencil = true; ///< Without one of these, draws neither test nor change it.

    static PassTarget of(const BeginPassCommand& command);
    bool contains(TextureHandle texture) const { return texture.isValid() && (texture == color || texture == depth || texture == stencil); }
    bool operator==(const PassTarget&) const = default;
};

/** What a pass starts with instead of what is there. */
struct PassClear
{
    bool color = false, depth = false, stencil = false;
    float colorValue[4] = {};
    float depthValue = 1;
    uint32_t stencilValue = 0;

    /** Only what the target uses, because the rest may belong to draws before it. */
    static PassClear of(const BeginPassCommand& command, const PassTarget& target);
    bool any() const { return color || depth || stencil; }
    /** Does also what `next` says, which wins. */
    void add(const PassClear& next);
};

/**
 * Decides which draws share a pass of the graphics API. Mobile GPUs write their tiles to memory at the end of a pass and read them
 * back for the next one, so passes are joined where the picture stays the same.
 *
 * A pass is only announced at first, and opened by its first draw. Until then clears are collected, and it can get more
 * attachments. An open pass goes on if the next one needs nothing it does not have.
 */
class PassPlanner
{
public:
    /** What the draws that follow use. */
    const PassTarget& target() const { return _target; }
    /** Changes whenever target() does. */
    uint32_t targetId() const { return _targetId; }
    /** What the pass has. This can be more, if a pass before it needed that. */
    const PassTarget& attachments() const { return _attachments; }
    const PassClear& clear() const { return _clear; }
    bool isOpen() const { return _isOpen; }

    /** Whether the pass can go on with another target. Otherwise it has to be closed before start(). */
    bool canJoin(const PassTarget& next) const;
    /** Goes on with another target. `clear` is what is left to do when the pass opens. */
    void join(const PassTarget& next, const PassClear& clear);
    void start(const PassTarget& next, const PassClear& clear);

    void opened();
    /** The next draw opens the pass again, with what its target needs. */
    void closed();
    void dropClear() { _clear = PassClear(); }

private:
    void setTarget(const PassTarget& target)
    {
        _targetId += !(target == _target);
        _target = target;
    }

    PassTarget _target, _attachments;
    uint32_t _targetId = 0;
    PassClear _clear;
    bool _isOpen = false;
};

CC_BACKEND_END
