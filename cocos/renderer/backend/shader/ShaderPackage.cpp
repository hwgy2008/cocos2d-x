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


#include "ShaderPackage.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>

namespace ccshader {

namespace {

constexpr std::string_view MAGIC = "CCSL";

uint64_t checksum(std::string_view data)
{
    uint64_t hash = 14695981039346656037ull; // FNV-1a
    for (const char c : data)
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return hash;
}

/** Calculates in another way than checksum(), so texts that collide there do not collide here as well. */
uint64_t secondChecksum(std::string_view data)
{
    uint64_t hash = 0x9ae16a3b2f90404full;
    for (const char c : data)
        hash = ((hash << 27 | hash >> 37) + static_cast<unsigned char>(c)) * 0x9e3779b97f4a7c15ull;
    return hash ^ hash >> 32;
}

bool isSpace(char c)
{
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

/** Comments become one space, which is what they are to a compiler. */
std::string withoutComments(std::string_view source)
{
    std::string result;
    if (source.substr(0, 3) == "\xEF\xBB\xBF") // Some editors put this in front of UTF-8.
        source.remove_prefix(3);
    for (std::size_t i = 0; i < source.size(); ++i)
    {
        const auto pair = source.substr(i, 2);
        if (pair == "//")
        {
            i = std::min(source.find('\n', i), source.size());
            result += '\n';
        }
        else if (pair == "/*")
        {
            i = std::min(source.find("*/", i + 2), source.size() - 1) + 1;
            result += ' ';
        }
        else if (source[i] != '\r')
        {
            result += source[i];
        }
    }
    return result;
}

class Writer
{
public:
    void number(uint64_t value, int bytes = 4)
    {
        for (int i = 0; i < bytes; ++i)
            data += static_cast<char>(value >> (8 * i));
    }
    void string(std::string_view value)
    {
        number(value.size());
        data += value;
    }
    std::string data;
};

class Reader
{
public:
    explicit Reader(std::string_view data)
    : _data(data)
    {
    }

    uint64_t number(int bytes = 4)
    {
        uint64_t value = 0;
        if (!take(bytes))
            return 0;
        for (int i = 0; i < bytes; ++i)
            value |= static_cast<uint64_t>(static_cast<unsigned char>(_data[_next - bytes + i])) << (8 * i);
        return value;
    }
    std::string string()
    {
        const auto size = static_cast<std::size_t>(number());
        return take(size) ? std::string(_data.substr(_next - size, size)) : std::string();
    }
    /** A number of items. Each takes at least 4 bytes, so a damaged one cannot make us allocate much. */
    std::size_t count()
    {
        const auto value = static_cast<std::size_t>(number());
        if (value > (_data.size() - _next) / 4)
            _ok = false;
        return _ok ? value : 0;
    }
    void fail() { _ok = false; }
    bool isOk() const { return _ok; }
    bool isAtEnd() const { return _ok && _next == _data.size(); }

private:
    bool take(std::size_t bytes)
    {
        if (!_ok || bytes > _data.size() - _next)
            return _ok = false;
        _next += bytes;
        return true;
    }

    std::string_view _data;
    std::size_t _next = 0;
    bool _ok = true;
};

void write(Writer& writer, const std::vector<PackagedUniform>& uniforms)
{
    writer.number(uniforms.size());
    for (const auto& uniform : uniforms)
    {
        for (const auto text : {&uniform.name, &uniform.vertexName, &uniform.fragmentName, &uniform.type})
            writer.string(*text);
        writer.number(uniform.count);
        writer.number(uniform.isArray);
        writer.number(uniform.offset);
    }
}

void read(Reader& reader, std::vector<PackagedUniform>& uniforms)
{
    uniforms.resize(reader.count());
    for (auto& uniform : uniforms)
    {
        for (const auto text : {&uniform.name, &uniform.vertexName, &uniform.fragmentName, &uniform.type})
            *text = reader.string();
        uniform.count = static_cast<uint32_t>(reader.number());
        uniform.isArray = static_cast<uint32_t>(reader.number());
        uniform.offset = static_cast<uint32_t>(reader.number());
    }
}

}

std::string normalizeSource(std::string_view source)
{
    const auto text = withoutComments(source);
    std::vector<std::string> macros;
    std::string result;
    for (std::size_t begin = 0; begin < text.size();)
    {
        const auto end = std::min(text.find('\n', begin), text.size());
        std::string line;
        for (std::size_t i = begin; i < end; ++i)
            if (!isSpace(text[i]))
                line += text[i];
            else if (!line.empty() && line.back() != ' ')
                line += ' ';
        if (!line.empty() && line.back() == ' ')
            line.pop_back();
        begin = end + 1;
        if (line.empty())
            continue;
        // Only a directive needs a line of its own.
        if (line[0] != '#')
            result += (result.empty() || result.back() == '\n' ? "" : " ") + line;
        else if (result.empty() && line.compare(0, 8, "#define ") == 0)
            macros.push_back(line);
        else
            result += (result.empty() || result.back() == '\n' ? "" : "\n") + line + '\n';
    }
    std::sort(macros.begin(), macros.end());
    std::string head;
    for (const auto& macro : macros)
        head += macro + '\n';
    return head + result;
}

ProgramKey makeProgramKey(std::string_view vertex, std::string_view fragment)
{
    const auto text = normalizeSource(vertex) + '\0' + normalizeSource(fragment);
    return {checksum(text), secondChecksum(text)};
}

std::string serialize(const Package& package)
{
    std::vector<const std::string*> texts;
    std::unordered_map<std::string_view, std::size_t> indices;
    for (const auto& program : package.programs)
        for (const auto text : {&program.vertex, &program.fragment})
            if (indices.emplace(*text, texts.size()).second)
                texts.push_back(text);

    Writer content;
    content.string(package.platform);
    content.number(texts.size());
    for (const auto text : texts)
        content.string(*text);
    content.number(package.programs.size());
    for (const auto& program : package.programs)
    {
        content.string(program.name);
        content.number(program.key.low, 8);
        content.number(program.key.high, 8);
        content.number(indices[program.vertex]);
        content.number(indices[program.fragment]);
        content.number(program.dependsOnFlip);
        content.number(program.uniformBytes);
        write(content, program.uniforms);
        write(content, program.samplers);
        content.number(program.attributes.size());
        for (const auto& attribute : program.attributes)
        {
            content.string(attribute.name);
            content.string(attribute.outputName);
            content.string(attribute.type);
            content.number(attribute.location);
            content.number(attribute.isUsed);
        }
    }

    Writer file;
    file.data = MAGIC;
    file.number(PACKAGE_VERSION);
    file.number(content.data.size());
    file.number(checksum(content.data), 8);
    return file.data + content.data;
}

bool deserialize(std::string_view data, Package& package, std::string& problem)
{
    package = {};
    const auto fail = [&](const char* text) {
        package = {};
        problem = text;
        return false;
    };
    if (data.substr(0, MAGIC.size()) != MAGIC)
        return fail("not a shader package");
    Reader head(data.substr(MAGIC.size()));
    const auto version = head.number();
    const auto size = head.number();
    const auto expected = head.number(8);
    if (!head.isOk())
        return fail("the file is cut off");
    if (version != PACKAGE_VERSION)
        return fail("made for another version of the engine");
    const auto content = data.substr(MAGIC.size() + 16);
    if (content.size() != size || checksum(content) != expected)
        return fail("the file is damaged");

    Reader reader(content);
    package.platform = reader.string();
    std::vector<std::string> texts(reader.count());
    for (auto& text : texts)
        text = reader.string();
    package.programs.resize(reader.count());
    for (auto& program : package.programs)
    {
        program.name = reader.string();
        program.key.low = reader.number(8);
        program.key.high = reader.number(8);
        for (const auto text : {&program.vertex, &program.fragment})
        {
            const auto index = reader.number();
            if (index < texts.size())
                *text = texts[index];
            else
                reader.fail();
        }
        program.dependsOnFlip = static_cast<uint32_t>(reader.number());
        program.uniformBytes = static_cast<uint32_t>(reader.number());
        read(reader, program.uniforms);
        read(reader, program.samplers);
        program.attributes.resize(reader.count());
        for (auto& attribute : program.attributes)
        {
            attribute.name = reader.string();
            attribute.outputName = reader.string();
            attribute.type = reader.string();
            attribute.location = static_cast<uint32_t>(reader.number());
            attribute.isUsed = static_cast<uint32_t>(reader.number());
        }
    }
    return reader.isAtEnd() ? true : fail("the file is damaged");
}

}
