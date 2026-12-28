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
#include <string>
#include <string_view>
#include <vector>

/** Shared by the engine and tools/ccshader, so it uses nothing of either. */
namespace ccshader {

/**
 * Names a program by its sources, because that is what the engine is asked for. Equal for sources that differ only in
 * comments, white space and the order of the macros in front. ccshader makes sure that no two programs of a package
 * share one by accident.
 */
struct ProgramKey
{
    uint64_t low = 0, high = 0;
    bool operator==(const ProgramKey& other) const { return low == other.low && high == other.high; }
    bool operator<(const ProgramKey& other) const { return high != other.high ? high < other.high : low < other.low; }
};
ProgramKey makeProgramKey(std::string_view vertex, std::string_view fragment);
/** What makeProgramKey() compares. */
std::string normalizeSource(std::string_view source);

/**
 * The file the game loads. All numbers are little endian. A string is its length and its bytes.
 *
 *   "CCSL", version, size of the content, checksum of the content (64 bits)
 *   content: platform, codes, programs
 *
 * Codes that several programs share are stored once.
 */
constexpr uint32_t PACKAGE_VERSION = 1;

struct PackagedUniform
{
    std::string name;
    std::string vertexName;   ///< In the generated text, empty if the stage does not use it.
    std::string fragmentName;
    std::string type;
    uint32_t count = 1;
    uint32_t isArray = 0;
    uint32_t offset = 0;      ///< Bytes into the uniform block; the texture slot of a sampler.
};

struct PackagedAttribute
{
    std::string name;
    std::string outputName;
    std::string type;
    uint32_t location = 0;
    uint32_t isUsed = 1; ///< Whether the vertex shader reads it.
};

struct PackagedProgram
{
    std::string name;
    ProgramKey key;
    std::string vertex, fragment; ///< What the platform needs: text, or the words of SPIR-V in little endian.
    /** The fragment shader needs to know whether the image is upside down, see GlslVersion::GLSL_450_VULKAN. */
    uint32_t dependsOnFlip = 0;
    uint32_t uniformBytes = 0;
    std::vector<PackagedUniform> uniforms, samplers;
    std::vector<PackagedAttribute> attributes;
};

struct Package
{
    std::string platform;
    std::vector<PackagedProgram> programs; ///< Sorted by name.
};

std::string serialize(const Package& package);
/** Returns false and a reason if the data is damaged or of another version. Never reads outside of the data. */
bool deserialize(std::string_view data, Package& package, std::string& problem);

}
