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
 
#include "VertexLayout.h"
#include "Device.h"
#include "stream/Commands.h"
#include "base/ccMacros.h"
#include <algorithm>
#include <cassert>

CC_BACKEND_BEGIN

void VertexLayout::setAttribute(const std::string &name, std::size_t index, VertexFormat format, std::size_t offset, bool needToBeNormallized)
{
    if(index == -1)
        return;
    
    auto existing = std::find_if(_attributes.begin(), _attributes.end(), [&](const Attribute& attribute) { return attribute.name == name; });
    if (existing != _attributes.end())
    {
        *existing = { name, index, format, offset, needToBeNormallized };
    }
    else
    {
        if (_attributes.empty()) _attributes.reserve(4);
        _attributes.push_back({ name, index, format, offset, needToBeNormallized });
    }
    if (_attributesByName) (*_attributesByName)[name] = { name, index, format, offset, needToBeNormallized };
    _shared = nullptr;
}

VertexLayout::VertexLayout(const VertexLayout& other)
{
    *this = other;
}

VertexLayout& VertexLayout::operator=(const VertexLayout& other)
{
    if (this != &other)
    {
        _attributes = other._attributes;
        _stride = other._stride;
        _stepMode = other._stepMode;
        _shared = nullptr;
        _attributesByName.reset();
    }
    return *this;
}

const std::unordered_map<std::string, VertexLayout::Attribute>& VertexLayout::getAttributes() const
{
    if (!_attributesByName)
    {
        _attributesByName.reset(new std::unordered_map<std::string, Attribute>());
        for (const auto& attribute : _attributes) (*_attributesByName)[attribute.name] = attribute;
    }
    return *_attributesByName;
}

void VertexLayout::setLayout(std::size_t stride)
{
    _stride = stride;
    _shared = nullptr;
}

const VertexLayoutData* VertexLayout::getShared() const
{
    auto device = Device::getInstance();
    if (_shared && _sharedEpoch == device->getEpoch()) return _shared;

    VertexLayoutData data;
    data.stride = static_cast<uint32_t>(_stride);
    data.stepMode = _stepMode;
    for (const auto& attribute : _attributes)
    {
        if (attribute.index >= MAX_VERTEX_ATTRIBUTES || data.attributeCount == MAX_VERTEX_ATTRIBUTES) continue;
        data.attributes[data.attributeCount++] = {static_cast<uint32_t>(attribute.index), attribute.format, static_cast<uint32_t>(attribute.offset), attribute.needToBeNormallized};
    }
    // Sorting makes layouts compare equal that were filled in a different order.
    std::sort(data.attributes.begin(), data.attributes.begin() + data.attributeCount, [](const auto& a, const auto& b) { return a.index < b.index; });
    _shared = device->shareLayout(data);
    _sharedEpoch = device->getEpoch();
    return _shared;
}

CC_BACKEND_END
