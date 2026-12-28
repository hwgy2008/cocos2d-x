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

#include "ShaderPackage.h"
#include "renderer/backend/Macros.h"

#include <map>

CC_BACKEND_BEGIN

struct ProgramSource;

/** The programs that were built ahead by tools/ccshader, for backends that cannot compile GLSL. */
class ShaderLibrary
{
public:
    /**
     * Adds the programs of a package. A program that is known already stays, so what is added first wins. Returns false
     * and a reason if the package is damaged or made for another platform.
     */
    bool add(std::string_view package, std::string_view platform, std::string& problem);
    /** nullptr if no package contains it. */
    const ccshader::PackagedProgram* find(const ProgramSource& source) const;
    std::size_t size() const { return _programs.size(); }

private:
    std::map<ccshader::ProgramKey, ccshader::PackagedProgram> _programs;
};

CC_BACKEND_END
