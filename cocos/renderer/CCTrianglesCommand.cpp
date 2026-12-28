/****************************************************************************
 Copyright (c) 2013-2016 Chukong Technologies Inc.
 Copyright (c) 2017-2018 Xiamen Yaji Software Co., Ltd.
 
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
#include "renderer/CCTrianglesCommand.h"
#include "xxhash.h"
#include "renderer/CCRenderer.h"
#include "renderer/CCTexture2D.h"
#include "base//ccUtils.h"

NS_CC_BEGIN

namespace {

bool isSameMatrix(const Mat4& a, const Mat4& b)
{
    // Bit by bit: the result has to be the same, not only equal.
    uint64_t left[8], right[8];
    static_assert(sizeof(left) == sizeof(a.m), "a matrix consists of 16 floats");
    memcpy(left, a.m, sizeof(left));
    memcpy(right, b.m, sizeof(right));
    for (int i = 0; i < 8; ++i)
        if (left[i] != right[i])
            return false;
    return true;
}

} // namespace

uint64_t TrianglesCommand::s_lastRevision = 0;

TrianglesCommand::TrianglesCommand()
{
    _type = RenderCommand::Type::TRIANGLES_COMMAND;
}

void TrianglesCommand::init(float globalOrder, Texture2D* texture, const BlendFunc& blendType, const Triangles& triangles, const Mat4& mv, uint32_t flags)
{
    RenderCommand::init(globalOrder, mv, flags);

    if (_revision == 0 || !isSameMatrix(_mv, mv) || _triangles.verts != triangles.verts || _triangles.indices != triangles.indices
        || _triangles.vertCount != triangles.vertCount || _triangles.indexCount != triangles.indexCount / 3 * 3)
        setChanged();
    else
        ++_stillFrames;
    _triangles = triangles;
    if(_triangles.indexCount % 3 != 0)
    {
        unsigned int count = _triangles.indexCount;
        _triangles.indexCount = count / 3 * 3;
        CCLOGERROR("Resize indexCount from %d to %d, size must be multiple times of 3", count, _triangles.indexCount);
    }
    _mv = mv;

    if (_programType != _pipelineDescriptor.programState->getProgram()->getProgramType() ||
        _texture != texture->getBackendTexture() ||
        _blendType != blendType)
    {
        _programType = _pipelineDescriptor.programState->getProgram()->getProgramType();
        _texture = texture->getBackendTexture();
        _blendType = blendType;
        
        //since it would be too expensive to check the uniforms, simplify enable batching for built-in program.
        if(_programType == backend::ProgramType::CUSTOM_PROGRAM)
            setSkipBatching(true);
        
        //TODO: minggo set it in Node?
        auto& blendDescriptor = _pipelineDescriptor.blendDescriptor;
        blendDescriptor.blendEnabled = true;
        blendDescriptor.sourceRGBBlendFactor = blendDescriptor.sourceAlphaBlendFactor = blendType.src;
        blendDescriptor.destinationRGBBlendFactor = blendDescriptor.destinationAlphaBlendFactor = blendType.dst;

        if(!isSkipBatching())
            generateMaterialID();
    }
}

void TrianglesCommand::updateMaterialID()
{
    setSkipBatching(false);
    generateMaterialID();
}

TrianglesCommand::~TrianglesCommand()
{
}

void TrianglesCommand::generateMaterialID()
{
    struct
    {
        void* texture;
        backend::ProgramType programType;
        backend::BlendFactor src;
        backend::BlendFactor dst;
    }hashMe;

    // NOTE: Initialize hashMe struct to make the value of padding bytes be filled with zero.
    // It's important since XXH32 below will also consider the padding bytes which probably
    // are set to random values by different compilers.
    memset(&hashMe, 0, sizeof(hashMe));

    hashMe.texture = _texture;
    hashMe.src = _blendType.src;
    hashMe.dst = _blendType.dst;
    hashMe.programType = _programType;
    _materialID = XXH32((const void*)&hashMe, sizeof(hashMe), 0);
}

void TrianglesCommand::setVertexLayout(backend::ProgramState* programState)
{
    auto& spriteLayout = programState->getProgram()->spriteLayout();
    const auto current = programState->readVertexLayout();
    const bool isPlain = !current || current == spriteLayout.get();
    if (isPlain && spriteLayout)
    {
        programState->shareVertexLayout(spriteLayout);
        return;
    }

    auto vertexLayout = programState->getVertexLayout();
    ///a_position
    vertexLayout->setAttribute(backend::ATTRIBUTE_NAME_POSITION,
                              programState->getAttributeLocation(backend::Attribute::POSITION),
                              backend::VertexFormat::FLOAT3,
                              0,
                              false);
    ///a_texCoord
    vertexLayout->setAttribute(backend::ATTRIBUTE_NAME_TEXCOORD,
                              programState->getAttributeLocation(backend::Attribute::TEXCOORD),
                              backend::VertexFormat::FLOAT2,
                              offsetof(V3F_C4B_T2F, texCoords),
                              false);

    ///a_color
    vertexLayout->setAttribute(backend::ATTRIBUTE_NAME_COLOR,
                              programState->getAttributeLocation(backend::Attribute::COLOR),
                              backend::VertexFormat::UBYTE4,
                              offsetof(V3F_C4B_T2F, colors),
                              true);
    vertexLayout->setLayout(sizeof(V3F_C4B_T2F));
    if (isPlain)
    {
        spriteLayout = vertexLayout;
        programState->shareVertexLayout(spriteLayout);
    }
}

NS_CC_END
