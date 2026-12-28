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

#include "Macros.h"

#include <cstdint>
#include <cstring>
#include <type_traits>

CC_BACKEND_BEGIN

/**
 * A list of plain values that stores the first N of them in the object itself. For lists every node owns and that
 * nearly always have the same few elements, where a std::vector costs an allocation and a cache miss each.
 */
template <typename T, uint32_t N>
class SmallVector
{
    static_assert(std::is_trivially_copyable<T>::value, "elements are moved as bytes");

public:
    SmallVector() = default;
    SmallVector(const SmallVector& other) { *this = other; }
    ~SmallVector()
    {
        if (_data != _local)
            delete[] _data;
    }
    SmallVector& operator=(const SmallVector& other)
    {
        if (this == &other)
            return *this;
        _size = 0;
        reserve(other._size);
        std::memcpy(_data, other._data, other._size * sizeof(T));
        _size = other._size;
        return *this;
    }

    T* begin() { return _data; }
    T* end() { return _data + _size; }
    const T* begin() const { return _data; }
    const T* end() const { return _data + _size; }
    std::size_t size() const { return _size; }
    void push_back(const T& value)
    {
        const T copy = value; // It can be an element of this list.
        if (_size == _capacity)
            reserve(_capacity * 2);
        _data[_size++] = copy;
    }
    /** Removes the last elements so that size are left. */
    void shrink(std::size_t size) { _size = size < _size ? static_cast<uint32_t>(size) : _size; }

private:
    void reserve(uint32_t capacity)
    {
        if (capacity <= _capacity)
            return;
        auto data = new T[capacity];
        std::memcpy(data, _data, _size * sizeof(T));
        if (_data != _local)
            delete[] _data;
        _data = data;
        _capacity = capacity;
    }

    T _local[N];
    T* _data = _local;
    uint32_t _size = 0;
    uint32_t _capacity = N;
};

CC_BACKEND_END
