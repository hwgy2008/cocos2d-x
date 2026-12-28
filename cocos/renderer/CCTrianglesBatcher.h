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

#include "renderer/CCTrianglesCommand.h"
#include "renderer/backend/Types.h"

#include <array>
#include <vector>

NS_CC_BEGIN

namespace backend
{
class Buffer;
class CommandBuffer;
class Program;
class ProgramState;
}

/**
 * Draws the triangles of 2D nodes with as few draw calls as possible. The order never changes: consecutive commands with
 * the same material become one call, and with a shader for several textures also commands that only differ in those.
 *
 * Triangles that stand still stay on the GPU: they are neither transformed nor uploaded again. What moves between them is
 * drawn from other buffers, which takes more draw calls, but every pixel is the same.
 */
class TrianglesBatcher
{
public:
    TrianglesBatcher();
    ~TrianglesBatcher();

    /** Creates the graphics resources. */
    void init();
    /** Call before the first triangles of a frame. */
    void beginFrame();
    /** Frees what is on the GPU in case the next frame needs it. */
    void releaseKept();

    /** Whether triangles that stand still stay on the GPU. */
    void setStillTrianglesKept(bool kept)
    {
        _keepsStill = kept;
        if (!kept)
            releaseKept();
    }
    bool areStillTrianglesKept() const { return _keepsStill; }

    void setMultiTextureBatchingEnabled(bool enabled) { _multiTextureBatching = enabled; }
    bool isMultiTextureBatchingEnabled() const { return _multiTextureBatching; }
    /** Whether commands are possible whose texture holds something else than colors, see TrianglesCommand::setTextureContent(). */
    bool canDrawText() const;

    bool isEmpty() const { return _commands.empty(); }
    /** Whether there is space for a command until the others are drawn. */
    bool hasSpace(const TrianglesCommand& command) const;
    void queue(TrianglesCommand* command);
    void clear();
    unsigned int getIndexCount() const { return _indexCount; }

    /**
     * Transforms everything that is queued. Returns the first command, nullptr if there is nothing to draw.
     * @param isAlphaUsed Whether someone may look at the alpha of the render target. For the window nobody does.
     */
    TrianglesCommand* prepare(bool isAlphaUsed);
    /** Draws what prepare() prepared and empties the queue. Returns the number of draw calls. */
    unsigned int draw(backend::CommandBuffer& commandBuffer);

private:
    /** Commands with the same material. */
    struct Batch
    {
        TrianglesCommand* command = nullptr; // needed for the Material
        unsigned int commandCount = 0;       // so many of _commands
        unsigned int vertexCount = 0;
        unsigned int indexCount = 0;
        unsigned int mergedBatches = 1;      // 0 if this is drawn at once with the batch before, or in the same way in another segment
        unsigned int textureSlot = 0;        // for merged batches
        bool isMerged = false;
        bool isMixed = false;                // whether batches with different blending are merged
        bool isPremultiplied = false;        // by the shader, for that
        bool hasText = false;                // which only the shader of merged batches can draw
    };

    /** Batches that can be drawn at once. */
    struct Run
    {
        size_t end = 0; // behind the last one
        size_t vertexCount = 0;
        size_t blendChanges = 0;
        size_t firstText = 0;
        size_t lastText = 0;
    };
    Run findRun(size_t first, bool mixesBlending);

    struct Buffers
    {
        backend::Buffer* vertices = nullptr;
        backend::Buffer* mergedVertices = nullptr;
        backend::Buffer* indices = nullptr;
    };

    /** Batches whose vertices and indices are in the same buffers. */
    struct Segment
    {
        size_t firstBatch = 0, endBatch = 0;
        size_t firstCommand = 0, endCommand = 0;
        unsigned int vertexCount = 0; // of batches that are not merged
        unsigned int mergedVertexCount = 0;
        unsigned int indexCount = 0;
        size_t firstIndex = 0;        // in the index buffer
        bool isStill = false;
        bool isFilled = false;        // whether the buffers have everything already
        bool isShared = true;         // whether the buffers are those for everything that moves
        Buffers buffers;
    };
    void splitBatches();
    void cutBatch(size_t index, unsigned int commandCount);

    struct Kept;
    void describe(const Segment& segment, std::vector<uint64_t>& signature) const;
    bool hasSameContent(const Kept& kept, const Segment& segment) const;
    void useKept(Kept& kept, Segment& segment);
    bool hold(Kept& kept, const Segment& segment);
    static void drop(Kept& kept);
    bool fillBuffers();
    void setMergedTextures(size_t first);
    unsigned int mergeBatches(bool isAlphaUsed); // Decides which batches are drawn at once, returns how many vertices these have.
    bool prepareMergedProgram();
    uint32_t getContentId(const Batch& batch) const;

    static const unsigned int MAX_MERGED_TEXTURES = 8; // what OpenGL ES 2.0 guarantees

    std::vector<TrianglesCommand*> _commands;
    std::vector<Batch> _batches;
    unsigned int _vertexCount = 0;
    unsigned int _indexCount = 0;
    unsigned int _stillVertexCount = 0; // of commands that did not change for some frames
    bool _usesMergedProgram = false;

#ifdef CC_USE_METAL
    bool _keepsStill = false; // has not been run there yet
#else
    bool _keepsStill = true;
#endif
    std::vector<Segment> _segments; // what draw() draws
    std::vector<Kept> _kept; // a frame has one for every segment that stands still, in this order
    size_t _nextKept = 0;
    std::vector<uint64_t> _signature; // only used by useKept()

    // For everything that moves, or is not worth keeping.
    backend::Buffer* _vertexBuffer = nullptr;
    backend::Buffer* _indexBuffer = nullptr;

    // for batches with different textures that are drawn at once
    bool _multiTextureBatching = true;
    backend::Program* _mergedProgram = nullptr;
    backend::ProgramState* _mergedProgramState = nullptr;
    backend::Buffer* _mergedVertexBuffer = nullptr;
    backend::UniformLocation _mergedMvpLocation;
    std::array<backend::UniformLocation, MAX_MERGED_TEXTURES> _mergedTextureLocations;
};

NS_CC_END
