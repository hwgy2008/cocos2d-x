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

#include "Program.h"
#include "Device.h"
#include "ProgramCache.h"
#include "base/ccMacros.h"
#include "thread/FrameScheduler.h"

#include <cstring>

CC_BACKEND_BEGIN

namespace {
const UniformInfo NO_UNIFORM;
}

Program::Program(const std::string& vs, const std::string& fs)
: _vertexShader(vs)
, _fragmentShader(fs)
, _source(std::make_shared<const ProgramSource>(ProgramSource{vs, fs}))
, _reflection(std::make_shared<ProgramReflection>())
{
    std::fill(std::begin(_builtinAttributeLocation), std::end(_builtinAttributeLocation), -1);
    recordCreate();
}

Program::~Program()
{
    if (auto device = this->device())
    {
        device->forgetProgram(this);
        device->destroy(_handle);
    }
}

void Program::recordCreate()
{
    auto device = recordingDevice("create a program");
    if (!device)
        return;
    if (!_handle.isValid())
        _handle = device->allocateProgramHandle();
    auto& packet = device->scheduler().packet();
    _createdInPacket = packet.serial;
    if (auto command = packet.push<CreateProgramCommand>())
    {
        command->program = _handle;
        command->source = _source.get();
        command->reflection = _reflection.get();
        packet.keepAlive(std::const_pointer_cast<ProgramSource>(_source));
        packet.keepAlive(_reflection);
    }
}

void Program::restoreAfterContextLoss()
{
    // The locations and offsets that were handed out stay valid, the executor maps the new ones to them.
    if (!_resolved || _valid)
        recordCreate();
}

void Program::waitForReflection() const
{
    auto device = recordingDevice("inspect a program");
    if (!device)
        return;
    auto& scheduler = device->scheduler();
    if (!scheduler.waitFor(_createdInPacket))
    {
        // Nothing is drawn in the background, but the game may create nodes there. The program itself is created later.
        bool isInspected = false;
        scheduler.runOnExecutor([&] { isInspected = scheduler.executor().inspectProgram(*_source, *_reflection); });
        if (!isInspected)
        {
            CCLOGERROR("cocos2d: a program cannot be inspected while the app is in the background");
            return; // Asked for again the next time.
        }
    }
    _resolved = true;
    _valid = _reflection->linked;
    if (!_valid)
    {
        CCLOGERROR("cocos2d: ERROR: %s", _reflection->log.empty() ? "a program could not be created" : _reflection->log.c_str());
        return;
    }

    const std::vector<std::pair<std::string, UniformInfo>>* stages[] = {&_reflection->vertexUniforms, &_reflection->fragmentUniforms};
    for (int stage = 0; stage < 2; ++stage)
    {
        for (const auto& uniform : *stages[stage])
        {
            _uniformInfos[stage].insert(uniform);
            _uniformsByLocation[stage].emplace(uniform.second.location, uniform.second);
            _maxLocation[stage] = std::max(_maxLocation[stage], uniform.second.location + 1);
        }
    }
    for (const auto& attribute : _reflection->attributes)
        _attributes.emplace(attribute.attributeName, attribute);

    _builtinUniformLocation[Uniform::MVP_MATRIX] = getUniformLocation(UNIFORM_NAME_MVP_MATRIX);
    _builtinUniformLocation[Uniform::TEXTURE] = getUniformLocation(UNIFORM_NAME_TEXTURE);
    _builtinUniformLocation[Uniform::TEXTURE1] = getUniformLocation(UNIFORM_NAME_TEXTURE1);
    _builtinUniformLocation[Uniform::TEXT_COLOR] = getUniformLocation(UNIFORM_NAME_TEXT_COLOR);
    _builtinUniformLocation[Uniform::EFFECT_COLOR] = getUniformLocation(UNIFORM_NAME_EFFECT_COLOR);
    _builtinUniformLocation[Uniform::EFFECT_TYPE] = getUniformLocation(UNIFORM_NAME_EFFECT_TYPE);
    _builtinAttributeLocation[Attribute::POSITION] = getAttributeLocation(ATTRIBUTE_NAME_POSITION);
    _builtinAttributeLocation[Attribute::COLOR] = getAttributeLocation(ATTRIBUTE_NAME_COLOR);
    _builtinAttributeLocation[Attribute::TEXCOORD] = getAttributeLocation(ATTRIBUTE_NAME_TEXCOORD);
}

const void* Program::shareUniforms(FramePacket& packet, const void* values, std::size_t size, uint32_t contentId)
{
    if (_sharedPacket == packet.serial && ((contentId && contentId == _sharedContentId) || std::memcmp(_sharedUniforms, values, size) == 0))
        return _sharedUniforms;
    const auto copy = packet.copyData(values, size);
    _sharedUniforms = copy;
    _sharedPacket = copy ? packet.serial : 0;
    _sharedContentId = contentId;
    return copy;
}

bool Program::isValid() const
{
    resolve();
    return _valid;
}

bool Program::hasSeparateStages() const
{
    resolve();
    return _reflection->separateStages;
}

UniformLocation Program::getUniformLocation(const std::string& uniform) const
{
    resolve();
    UniformLocation result;
    const auto vertex = _uniformInfos[0].find(uniform);
    if (!_reflection->separateStages)
    {
        if (vertex != _uniformInfos[0].end())
        {
            result.location[0] = vertex->second.location;
            result.location[1] = static_cast<int>(vertex->second.bufferOffset);
        }
        return result;
    }

    const auto fragment = _uniformInfos[1].find(uniform);
    const bool inVertex = vertex != _uniformInfos[0].end(), inFragment = fragment != _uniformInfos[1].end();
    result.shaderStage = inVertex && inFragment ? ShaderStage::VERTEX_AND_FRAGMENT : inVertex ? ShaderStage::VERTEX
                                                                                              : ShaderStage::FRAGMENT;
    if (inVertex)
        result.location[0] = vertex->second.location;
    if (inFragment)
        result.location[1] = fragment->second.location;
    return result;
}

UniformLocation Program::getUniformLocation(backend::Uniform name) const
{
    resolve();
    return _builtinUniformLocation[name];
}

int Program::getAttributeLocation(const std::string& name) const
{
    resolve();
    const auto found = _attributes.find(name);
    return found == _attributes.end() ? -1 : found->second.location;
}

int Program::getAttributeLocation(backend::Attribute name) const
{
    resolve();
    return _builtinAttributeLocation[name];
}

int Program::getMaxVertexLocation() const
{
    resolve();
    return _maxLocation[0];
}

int Program::getMaxFragmentLocation() const
{
    resolve();
    return _maxLocation[_reflection->separateStages ? 1 : 0];
}

const std::unordered_map<std::string, AttributeBindInfo>& Program::getActiveAttributes() const
{
    resolve();
    return _attributes;
}

std::size_t Program::getUniformBufferSize(ShaderStage stage) const
{
    resolve();
    return stage == ShaderStage::VERTEX ? _reflection->vertexUniformBytes : _reflection->fragmentUniformBytes;
}

const UniformInfo& Program::getActiveUniformInfo(ShaderStage stage, int location) const
{
    resolve();
    const auto& infos = _uniformsByLocation[stage == ShaderStage::VERTEX ? 0 : 1];
    const auto found = infos.find(location);
    return found == infos.end() ? NO_UNIFORM : found->second;
}

const std::unordered_map<std::string, UniformInfo>& Program::getAllActiveUniformInfo(ShaderStage stage) const
{
    resolve();
    return _uniformInfos[stage == ShaderStage::VERTEX ? 0 : 1];
}

void Program::setProgramType(ProgramType type)
{
    _programType = type;
}

Program* Program::getBuiltinProgram(ProgramType type)
{
    return ProgramCache::getInstance()->getBuiltinProgram(type);
}

std::string Program::describe() const
{
    return "program " + std::to_string(static_cast<int>(_programType));
}

CC_BACKEND_END
