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

#include "PassPlanner.h"

#include <algorithm>

CC_BACKEND_BEGIN

PassTarget PassTarget::of(const BeginPassCommand& command)
{
    PassTarget target;
    target.usesColor = command.useColor != 0;
    target.usesDepth = command.useDepth != 0;
    target.usesStencil = command.useStencil != 0;
    if (target.usesColor)
        target.color = command.color;
    if (target.usesDepth)
        target.depth = command.depth;
    if (target.usesStencil)
        target.stencil = command.stencil;
    target.isWindow = !target.color.isValid() && !target.depth.isValid() && !target.stencil.isValid();
    if (!target.isWindow)
    {
        // The window has everything, other targets only what was given to them.
        target.usesColor = target.color.isValid();
        target.usesDepth = target.depth.isValid();
        target.usesStencil = target.stencil.isValid();
    }
    return target;
}

PassClear PassClear::of(const BeginPassCommand& command, const PassTarget& target)
{
    PassClear clear;
    clear.color = command.clearColor && target.usesColor;
    clear.depth = command.clearDepth && (target.usesDepth || target.isWindow);
    clear.stencil = command.clearStencil && (target.usesStencil || target.isWindow);
    std::copy(std::begin(command.colorValue), std::end(command.colorValue), clear.colorValue);
    clear.depthValue = std::min(std::max(0.0f, command.depthValue), 1.0f); // In this order also for what is not a number.
    clear.stencilValue = command.stencilValue & 0xFF;
    return clear;
}

void PassClear::add(const PassClear& next)
{
    if (next.color)
        std::copy(std::begin(next.colorValue), std::end(next.colorValue), colorValue);
    if (next.depth)
        depthValue = next.depthValue;
    if (next.stencil)
        stencilValue = next.stencilValue;
    color |= next.color;
    depth |= next.depth;
    stencil |= next.stencil;
}

bool PassPlanner::canJoin(const PassTarget& next) const
{
    if (next.isWindow != _attachments.isWindow || next.color != _attachments.color)
        return false;
    const auto fits = [this](TextureHandle has, TextureHandle needs, bool isCleared) { return !needs.isValid() || has == needs || (!_isOpen && !(has.isValid() && isCleared)); };
    return fits(_attachments.depth, next.depth, _clear.depth) && fits(_attachments.stencil, next.stencil, _clear.stencil);
}

void PassPlanner::join(const PassTarget& next, const PassClear& clear)
{
    setTarget(next);
    if (_isOpen)
        return;
    // Nothing was drawn yet, so the only attachments to keep are those that still have to be cleared.
    const auto previous = _attachments;
    _attachments = next;
    if (_clear.depth && !next.depth.isValid())
        _attachments.depth = previous.depth;
    if (_clear.stencil && !next.stencil.isValid())
        _attachments.stencil = previous.stencil;
    _clear.add(clear);
}

void PassPlanner::start(const PassTarget& next, const PassClear& clear)
{
    setTarget(next);
    _attachments = next;
    _clear = clear;
    _isOpen = false;
}

void PassPlanner::opened()
{
    _isOpen = true;
    _clear = PassClear();
}

void PassPlanner::closed()
{
    _isOpen = false;
    _clear = PassClear();
    _attachments = _target;
}

CC_BACKEND_END
