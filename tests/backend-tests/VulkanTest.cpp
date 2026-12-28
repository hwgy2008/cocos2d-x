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

#ifdef CC_USE_VULKAN

#include "TestSupport.h"
#include "renderer/backend/executor/SamplerRules.h"
#include "renderer/backend/shader/ShaderLibrary.h"
#include "renderer/backend/stream/Commands.h"
#include "renderer/backend/vulkan/RangeAllocator.h"
#include "renderer/backend/vulkan/VKConversions.h"
#include "renderer/backend/vulkan/VKPipelines.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <random>

using namespace cocos2d::backend;

// Parts of the Vulkan backend that need no device.

TEST(RangesNeverOverlap)
{
    // Compared with a list of all ranges, which knows the truth without any of the structures of the allocator.
    for (unsigned int seed = 1; seed <= 40; ++seed)
    {
        std::mt19937 random(seed);
        const uint32_t size = (1u << (8 + random() % 16)) + random() % 4096;
        RangeAllocator ranges(size);
        std::map<uint32_t, uint32_t> used; // Begin to size.
        std::vector<uint32_t> live;
        uint32_t sum = 0;
        for (int step = 0; step < 1500; ++step)
        {
            if (live.empty() || random() % 5 < 3)
            {
                const uint32_t wanted = random() % 8 == 0 ? random() % size + 1 : random() % 700 + 1, alignment = 1u << (random() % 10);
                const auto range = ranges.allocate(wanted, alignment);
                if (range == RangeAllocator::NONE)
                {
                    // Then there really is no gap that is big enough, except for what alignment needs in front.
                    const uint32_t needed = (wanted + 15) / 16 * 16 + (alignment > 16 ? alignment : 0);
                    uint32_t end = 0, biggest = 0;
                    for (const auto& item : used)
                    {
                        biggest = std::max(biggest, item.first - end);
                        end = item.first + item.second;
                    }
                    biggest = std::max(biggest, size / 16 * 16 - end);
                    CHECK(biggest < needed + needed / 8 + 16, "seed " << seed << ": " << wanted << " bytes were refused although " << biggest << " are free");
                    continue;
                }
                const uint32_t offset = ranges.offsetOf(range), bytes = ranges.sizeOf(range);
                CHECK(bytes >= wanted && offset % alignment == 0 && offset + bytes <= size, "seed " << seed << ": the range does not fit");
                const auto next = used.lower_bound(offset);
                CHECK(next == used.end() || offset + bytes <= next->first, "seed " << seed << ": overlaps with the next one");
                CHECK(next == used.begin() || std::prev(next)->first + std::prev(next)->second <= offset, "seed " << seed << ": overlaps with the one before");
                used[offset] = bytes;
                live.push_back(range);
                sum += bytes;
            }
            else
            {
                std::swap(live[random() % live.size()], live.back());
                sum -= ranges.sizeOf(live.back());
                used.erase(ranges.offsetOf(live.back()));
                ranges.free(live.back());
                live.pop_back();
            }
            CHECK_EQUAL(ranges.usedBytes(), sum, "seed " << seed);
            if (step % 16 == 0)
                CHECK(ranges.isConsistent(), "seed " << seed << " step " << step);
        }
        for (const auto range : live)
            ranges.free(range);
        CHECK(ranges.isEmpty() && ranges.isConsistent(), "seed " << seed << ": not one free range in the end");
        CHECK(ranges.allocate(size / 16 * 16, 1) != RangeAllocator::NONE, "seed " << seed << ": the whole space cannot be used again");
    }
}

TEST(RangeAllocatorHandlesTheEnds)
{
    RangeAllocator none(15), one(16);
    CHECK(none.allocate(1, 1) == RangeAllocator::NONE, "there is no space");
    const auto range = one.allocate(16, 1);
    CHECK(range != RangeAllocator::NONE && one.allocate(0, 1) == RangeAllocator::NONE, "one range is all there is");
    CHECK(one.allocate(17, 1) == RangeAllocator::NONE && one.allocate(~0u, 1) == RangeAllocator::NONE && one.allocate(16, 1u << 31) == RangeAllocator::NONE, "too much");
    one.free(range);
    CHECK(one.isConsistent() && one.isEmpty(), "empty again");
    RangeAllocator big(1u << 31);
    CHECK(big.allocate(1u << 31, 1) != RangeAllocator::NONE && big.isConsistent(), "2 GiB");
}

TEST(UniformsAreMovedToStd140)
{
    // The rules of the specification, written down a second time: where the element and column of a value has to be.
    const std::pair<uint32_t, uint32_t> shapes[] = {{1, 1}, {1, 2}, {1, 3}, {1, 4}, {2, 2}, {3, 3}, {4, 4}};
    std::mt19937 random(7);
    for (int round = 0; round < 300; ++round)
    {
        std::vector<UniformCopy> copies;
        std::vector<float> source;
        std::vector<std::pair<std::size_t, float>> expected; // Position in floats and value.
        uint32_t sourceBytes = 0, targetBytes = 0;
        for (unsigned int uniform = 0; uniform < 1 + random() % 6; ++uniform)
        {
            const auto [columns, rows] = shapes[random() % std::size(shapes)];
            const bool isArray = random() % 3 == 0;
            const uint32_t count = isArray ? 1 + random() % 5 : 1;
            const uint32_t alignment = isArray || columns > 1 || rows > 2 ? 16 : rows * 4;
            targetBytes = (targetBytes + alignment - 1) / alignment * alignment;
            for (uint32_t element = 0; element < count; ++element)
            {
                for (uint32_t column = 0; column < columns; ++column)
                {
                    for (uint32_t row = 0; row < rows; ++row)
                    {
                        const std::size_t position = targetBytes / 4 + (std::size_t(element) * columns + column) * 4 * (isArray || columns > 1) + row;
                        source.push_back(static_cast<float>(source.size() + 1));
                        expected.push_back({position, source.back()});
                    }
                }
            }
            sourceBytes += appendUniformCopies({columns, rows, count, isArray}, sourceBytes, targetBytes, copies);
            targetBytes += isArray || columns > 1 ? 16 * columns * count : rows * 4;
        }
        CHECK_EQUAL(sourceBytes, static_cast<uint32_t>(source.size() * 4), "bytes of the game");
        std::vector<float> target(targetBytes / 4 + 4, 0.0f), wanted = target;
        for (const auto& item : expected)
            wanted[item.first] = item.second;
        for (const auto& copy : copies)
            std::memcpy(reinterpret_cast<char*>(target.data()) + copy.target, reinterpret_cast<const char*>(source.data()) + copy.source, copy.size);
        CHECK(target == wanted, "round " << round);
    }
    std::vector<UniformCopy> joined;
    appendUniformCopies({4, 4, 1, false}, 0, 0, joined);
    appendUniformCopies({1, 4, 3, true}, 64, 64, joined);
    CHECK(joined.size() == 1 && joined[0].size == 112, "values that stay together are one copy");
}

static bool startsWith(const uint8_t* bytes, std::initializer_list<uint8_t> expected)
{
    return std::equal(expected.begin(), expected.end(), bytes);
}

TEST(PixelsAreConvertedAsOpenGLDoes)
{
    VKPixelFormat format;
    uint8_t result[8];
    const uint8_t rgb[] = {1, 2, 3, 250, 251, 252};
    format.conversion = VKPixelFormat::Conversion::RGB888;
    convertPixels(format, rgb, result, 2);
    CHECK(startsWith(result, {1, 2, 3, 255, 250, 251, 252, 255}), "RGB888");

    // Every value of the small formats: rounded to the nearest of 256 steps.
    const auto check = [&](VKPixelFormat::Conversion conversion, VkFormat stored, const int (&bits)[4], const char* name) {
        format.conversion = conversion;
        const bool movesAlpha = conversion == VKPixelFormat::Conversion::RGB5A1;
        bool isRight = true;
        for (uint32_t value = 0; value < 65536; ++value)
        {
            const uint16_t packed = static_cast<uint16_t>(value);
            uint8_t converted[4], read[4];
            convertPixels(format, reinterpret_cast<const uint8_t*>(&packed), converted, 1);
            readPixels(stored, {}, movesAlpha ? converted : reinterpret_cast<const uint8_t*>(&packed), read, 1);
            if (movesAlpha)
                std::copy(read, read + 4, converted);
            int shift = 16;
            for (int channel = 0; channel < 4; ++channel)
            {
                shift -= bits[channel];
                const int maximum = (1 << bits[channel]) - 1;
                const int expected = bits[channel] ? static_cast<int>(((value >> shift) & maximum) * 255.0 / maximum + 0.5) : 255;
                isRight = isRight && converted[channel] == expected && read[channel] == expected;
            }
        }
        CHECK(isRight, name);
    };
    check(VKPixelFormat::Conversion::RGBA4444, VK_FORMAT_R4G4B4A4_UNORM_PACK16, {4, 4, 4, 4}, "RGBA4444");
    check(VKPixelFormat::Conversion::RGB5A1, VK_FORMAT_A1R5G5B5_UNORM_PACK16, {5, 5, 5, 1}, "RGB5A1");
    check(VKPixelFormat::Conversion::RGB565, VK_FORMAT_R5G6B5_UNORM_PACK16, {5, 6, 5, 0}, "RGB565");

    const uint8_t stored[] = {10, 20, 30, 40};
    readPixels(VK_FORMAT_B8G8R8A8_UNORM, {}, stored, result, 1);
    CHECK(startsWith(result, {30, 20, 10, 40}), "BGRA8888");
    readPixels(VK_FORMAT_R8G8_UNORM, {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G}, stored, result, 1);
    CHECK(startsWith(result, {10, 10, 10, 20}), "AI88");
    readPixels(VK_FORMAT_R8_UNORM, {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R}, stored, result, 1);
    CHECK(startsWith(result, {0, 0, 0, 10}), "A8");
    readPixels(VK_FORMAT_R8G8B8A8_UNORM, {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_ONE}, stored, result, 1);
    CHECK(startsWith(result, {10, 20, 30, 255}), "RGB888 that was drawn to");
    CHECK(!readPixels(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, {}, stored, result, 1), "compressed pixels cannot be read");
}

TEST(SamplersFollowTheRulesOfOpenGLES)
{
    const SamplerDescriptor start;
    const SamplerDescriptor repeat(SamplerFilter::NEAREST, SamplerFilter::LINEAR_MIPMAP_LINEAR, SamplerAddressMode::REPEAT, SamplerAddressMode::MIRROR_REPEAT);
    const auto usual = resolveSampler(start, repeat, true, true), odd = resolveSampler(start, repeat, true, false), plain = resolveSampler(start, repeat, false, false);
    CHECK(usual.magFilter == SamplerFilter::NEAREST && usual.minFilter == SamplerFilter::LINEAR_MIPMAP_LINEAR && usual.sAddressMode == SamplerAddressMode::REPEAT && usual.tAddressMode == SamplerAddressMode::MIRROR_REPEAT, "a power of two");
    CHECK(odd.minFilter == SamplerFilter::NEAREST && odd.sAddressMode == SamplerAddressMode::CLAMP_TO_EDGE && odd.tAddressMode == SamplerAddressMode::CLAMP_TO_EDGE, "another size cannot repeat and has no mipmaps");
    CHECK(plain.minFilter == SamplerFilter::LINEAR_MIPMAP_LINEAR, "without mipmaps the filter stays");
    const SamplerDescriptor nothing(SamplerFilter::DONT_CARE, SamplerFilter::DONT_CARE, SamplerAddressMode::DONT_CARE, SamplerAddressMode::DONT_CARE);
    const auto same = resolveSampler(usual, nothing, true, false);
    CHECK(same.magFilter == usual.magFilter && same.minFilter == usual.minFilter && same.sAddressMode == usual.sAddressMode && same.tAddressMode == usual.tAddressMode, "nothing changes");
}

TEST(PipelineCacheFindsDamage)
{
    std::string data(300, '\0');
    for (std::size_t i = 0; i < data.size(); ++i)
        data[i] = static_cast<char>(i * 7);
    const auto file = VKPipelines::wrapCache(data);
    std::string read;
    CHECK(VKPipelines::unwrapCache(file, read) && read == data, "what was written is read");
    for (std::size_t i = 0; i < file.size(); ++i)
    {
        auto damaged = file;
        damaged[i] ^= 0x20;
        CHECK(!VKPipelines::unwrapCache(damaged, read), "byte " << i << " is damaged");
        CHECK(!VKPipelines::unwrapCache(file.substr(0, i), read), "cut off at " << i);
    }
    CHECK(!VKPipelines::unwrapCache(file + "x", read), "too long");
}

TEST(ShaderPackagesReplaceEachOther)
{
    const auto make = [](const std::string& platform, const std::string& code) {
        ccshader::Package package;
        package.platform = platform;
        auto& program = package.programs.emplace_back();
        program.name = "a";
        program.key = ccshader::makeProgramKey("void main() {}", "uniform vec4 a;\nvoid main() { gl_FragColor = a; }");
        program.vertex = program.fragment = code;
        return ccshader::serialize(package);
    };
    ShaderLibrary library;
    std::string problem;
    CHECK(library.add(make("p", "new"), "p", problem) && library.add(make("p", "old"), "p", problem), "both are fine");
    const auto found = library.find({"void main() {}", "uniform vec4 a; // color\r\nvoid main() { gl_FragColor = a; }\r\n"});
    CHECK(found && found->vertex == "new", "the first one wins");
    CHECK(!library.find({"void main() {}", "void main() {}"}), "an unknown program");
    CHECK(!library.add(make("q", "x"), "p", problem) && problem.find("q") != std::string::npos, "another platform");
    CHECK(!library.add("nonsense", "p", problem) && !problem.empty(), "not a package");
    CHECK_EQUAL(library.size(), std::size_t(1), "programs");
}

#endif
