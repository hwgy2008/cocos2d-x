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

#include "renderer/CCTrianglesBatcher.h"

#include "base/CCRefPtr.h"
#include "math/MathUtil.h"
#include "renderer/CCRenderer.h"
#include "renderer/ccShaders.h"
#include "renderer/backend/Backend.h"

#include <algorithm>
#include <cstring>

NS_CC_BEGIN

namespace {

/// Vertex of batches with different textures that are drawn at once.
struct MergedVertex
{
    V3F_C4B_T2F vertex;
    float textureIndex; ///< The slot of the texture, plus 8 times what it holds, plus 32 to multiply the color with the alpha.
};

bool isSameBlend(const backend::BlendDescriptor& a, const backend::BlendDescriptor& b)
{
    return a.blendEnabled == b.blendEnabled && a.writeMask == b.writeMask && a.rgbBlendOperation == b.rgbBlendOperation && a.alphaBlendOperation == b.alphaBlendOperation
        && a.sourceRGBBlendFactor == b.sourceRGBBlendFactor && a.destinationRGBBlendFactor == b.destinationRGBBlendFactor
        && a.sourceAlphaBlendFactor == b.sourceAlphaBlendFactor && a.destinationAlphaBlendFactor == b.destinationAlphaBlendFactor;
}

backend::BlendDescriptor createBlend(backend::BlendFactor source)
{
    backend::BlendDescriptor blend;
    blend.blendEnabled = true;
    blend.sourceRGBBlendFactor = blend.sourceAlphaBlendFactor = source;
    blend.destinationRGBBlendFactor = blend.destinationAlphaBlendFactor = backend::BlendFactor::ONE_MINUS_SRC_ALPHA;
    return blend;
}

// The usual ways to draw something transparent, with and without the color being multiplied with the alpha before.
const auto PREMULTIPLIED = createBlend(backend::BlendFactor::ONE);
const auto NON_PREMULTIPLIED = createBlend(backend::BlendFactor::SRC_ALPHA);

// Transforming and uploading fewer vertices takes no longer than the draw calls to keep them apart.
const unsigned int MIN_KEPT_VERTICES = 1024;
// So many vertices stay on the GPU at most, for a whole frame. That is about 8 MB, copies included.
const unsigned int MAX_KEPT_VERTICES = 2 * Renderer::VBO_SIZE;
const unsigned int MAX_UNUSED_FRAMES = 60;

/** Whether the content of a command is copied and compared. Those who promise to tell about changes are only checked. */
bool isCopied(const TrianglesCommand& command)
{
#if COCOS2D_DEBUG > 0
    return true;
#else
    return command.getContentRevision() == 0;
#endif
}

/** Creates a buffer if there is something for it. */
bool createBuffer(RefPtr<backend::Buffer>& buffer, size_t size, backend::BufferType type)
{
    if (!size)
        return true;
    buffer = backend::Device::getInstance()->newBuffer(size, type, backend::BufferUsage::DYNAMIC);
    CC_SAFE_RELEASE(buffer.get()); // newBuffer returns a reference the caller owns
    return buffer != nullptr;
}

} // namespace

/** Something that stands still. */
struct TrianglesBatcher::Kept
{
    std::vector<uint64_t> signature; // see describe()
    unsigned int unusedFrames = 0;
    unsigned int changes = 0;        // how often it changed without having been used again
    unsigned int waitingFrames = 0;  // so many until it is worth another try

    // What follows is empty unless the triangles are on the GPU.
    unsigned int heldVertices = 0;
    RefPtr<backend::Buffer> vertexBuffer, mergedVertexBuffer, indexBuffer;
    std::vector<V3F_C4B_T2F> vertices; // copies of the content that has no revision, to notice when it changes
    std::vector<unsigned short> indices;
};

TrianglesBatcher::TrianglesBatcher()
{
    _commands.reserve(Renderer::BATCH_TRIAGCOMMAND_RESERVED_SIZE);
}

TrianglesBatcher::~TrianglesBatcher()
{
    CC_SAFE_RELEASE(_mergedProgramState);
    CC_SAFE_RELEASE(_mergedProgram);
    CC_SAFE_RELEASE(_mergedVertexBuffer);
    CC_SAFE_RELEASE(_vertexBuffer);
    CC_SAFE_RELEASE(_indexBuffer);
}

void TrianglesBatcher::init()
{
    releaseKept();
    CC_SAFE_RELEASE(_vertexBuffer);
    CC_SAFE_RELEASE(_indexBuffer);
    CC_SAFE_RELEASE_NULL(_mergedProgramState);
    CC_SAFE_RELEASE_NULL(_mergedProgram);
    CC_SAFE_RELEASE_NULL(_mergedVertexBuffer);
    auto device = backend::Device::getInstance();
#ifndef CC_USE_METAL
    // Compiled now rather than when it is needed in the middle of a game.
    _mergedProgram = device->newProgram(positionTextureColorIndex_vert, positionTextureColorIndex_frag);
#endif
    _vertexBuffer = device->newBuffer(Renderer::VBO_SIZE * sizeof(V3F_C4B_T2F), backend::BufferType::VERTEX, backend::BufferUsage::DYNAMIC);
    _indexBuffer = device->newBuffer(Renderer::INDEX_VBO_SIZE * sizeof(unsigned short), backend::BufferType::INDEX, backend::BufferUsage::DYNAMIC);
}

void TrianglesBatcher::beginFrame()
{
    for (size_t i = 0; i < _kept.size(); ++i)
        _kept[i].unusedFrames = i < _nextKept ? 0 : _kept[i].unusedFrames + 1;
    // They are used in the same order in every frame, so the unused ones are at the end.
    while (!_kept.empty() && _kept.back().unusedFrames > MAX_UNUSED_FRAMES)
        _kept.pop_back();
    _nextKept = 0;
}

void TrianglesBatcher::releaseKept()
{
    _kept.clear();
    _nextKept = 0;
}

/** Lets a batch end after so many commands. The others follow as a batch that is drawn in the same way. */
void TrianglesBatcher::cutBatch(size_t index, unsigned int commandCount)
{
    size_t firstCommand = 0;
    for (size_t i = 0; i < index; ++i)
        firstCommand += _batches[i].commandCount;
    auto rest = _batches[index];
    auto& batch = _batches[index];
    batch.commandCount = commandCount;
    batch.vertexCount = batch.indexCount = 0;
    for (size_t i = firstCommand; i < firstCommand + commandCount; ++i)
    {
        batch.vertexCount += static_cast<unsigned int>(_commands[i]->getVertexCount());
        batch.indexCount += static_cast<unsigned int>(_commands[i]->getIndexCount());
    }
    rest.commandCount -= batch.commandCount;
    rest.vertexCount -= batch.vertexCount;
    rest.indexCount -= batch.indexCount;
    rest.mergedBatches = rest.isMerged ? 0 : 1;
    _batches.insert(_batches.begin() + index + 1, rest);
}

/**
 * Separates what stands still from the rest. How batches are drawn is decided already and does not change, or the picture
 * would depend on what happened before.
 */
void TrianglesBatcher::splitBatches()
{
    _segments.clear();
    size_t batch = 0, command = 0;
    const auto add = [&](size_t end, bool isStill) {
        Segment segment;
        segment.firstBatch = batch;
        segment.firstCommand = command;
        segment.isStill = isStill;
        while (command < end)
        {
            if (command + _batches[batch].commandCount > end)
                cutBatch(batch, static_cast<unsigned int>(end - command));
            const auto& added = _batches[batch++];
            (added.isMerged ? segment.mergedVertexCount : segment.vertexCount) += added.vertexCount;
            segment.indexCount += added.indexCount;
            command += added.commandCount;
        }
        segment.endBatch = batch;
        segment.endCommand = command;
        _segments.push_back(segment);
    };

    size_t firstStill = 0;
    unsigned int stillVertices = 0;
    for (size_t i = 0; _keepsStill && _stillVertexCount >= MIN_KEPT_VERTICES && i <= _commands.size(); ++i)
    {
        if (i < _commands.size() && _commands[i]->isStill())
        {
            if (!stillVertices)
                firstStill = i;
            stillVertices += static_cast<unsigned int>(_commands[i]->getVertexCount());
            continue;
        }
        if (stillVertices >= MIN_KEPT_VERTICES)
        {
            if (firstStill > command)
                add(firstStill, false);
            add(i, true);
        }
        stillVertices = 0;
    }
    if (command < _commands.size())
        add(_commands.size(), false);
}

/** Lists everything the result depends on, except for content without a revision. */
void TrianglesBatcher::describe(const Segment& segment, std::vector<uint64_t>& signature) const
{
    signature.clear();
    auto command = _commands.cbegin() + segment.firstCommand;
    for (size_t i = segment.firstBatch; i < segment.endBatch; ++i)
    {
        const auto& batch = _batches[i];
        signature.push_back(static_cast<uint64_t>(batch.commandCount) << 32 | batch.textureSlot << 2 | (batch.isPremultiplied ? 2 : 0) | (batch.isMerged ? 1 : 0));
        for (unsigned int k = 0; k < batch.commandCount; ++k)
            signature.push_back((*command++)->getRevision());
    }
}

bool TrianglesBatcher::hasSameContent(const Kept& kept, const Segment& segment) const
{
    // All buffers are lost together with the graphics context.
    if (kept.indexBuffer->isContentLost())
        return false;
    auto vertices = kept.vertices.data();
    auto indices = kept.indices.data();
    for (size_t i = segment.firstCommand; i < segment.endCommand; ++i)
    {
        const auto command = _commands[i];
        if (!isCopied(*command))
            continue;
        if (memcmp(vertices, command->getVertices(), command->getVertexCount() * sizeof(*vertices)) != 0 || memcmp(indices, command->getIndices(), command->getIndexCount() * sizeof(*indices)) != 0)
        {
            CCASSERT(!command->getContentRevision(), "The triangles changed, but not the revision of their content");
            return false;
        }
        vertices += command->getVertexCount();
        indices += command->getIndexCount();
    }
    return true;
}

/** Makes room for the segment. False if there is no memory. */
bool TrianglesBatcher::hold(Kept& kept, const Segment& segment)
{
    if (!segment.indexCount || !createBuffer(kept.vertexBuffer, segment.vertexCount * sizeof(V3F_C4B_T2F), backend::BufferType::VERTEX)
        || !createBuffer(kept.mergedVertexBuffer, segment.mergedVertexCount * sizeof(MergedVertex), backend::BufferType::VERTEX)
        || !createBuffer(kept.indexBuffer, segment.indexCount * sizeof(unsigned short), backend::BufferType::INDEX))
    {
        drop(kept);
        return false;
    }
    for (size_t i = segment.firstCommand; i < segment.endCommand; ++i)
    {
        const auto command = _commands[i];
        if (!isCopied(*command))
            continue;
        kept.vertices.insert(kept.vertices.end(), command->getVertices(), command->getVertices() + command->getVertexCount());
        kept.indices.insert(kept.indices.end(), command->getIndices(), command->getIndices() + command->getIndexCount());
    }
    kept.heldVertices = segment.vertexCount + segment.mergedVertexCount;
    return true;
}

/** Frees everything but what is needed to notice a change. */
void TrianglesBatcher::drop(Kept& kept)
{
    kept.heldVertices = 0;
    kept.vertexBuffer = kept.mergedVertexBuffer = kept.indexBuffer = nullptr;
    std::vector<V3F_C4B_T2F>().swap(kept.vertices);
    std::vector<unsigned short>().swap(kept.indices);
}

/** Decides where the triangles of a segment that stands still are, and whether they are there already. */
void TrianglesBatcher::useKept(Kept& kept, Segment& segment)
{
    describe(segment, _signature);
    const bool isSame = kept.signature == _signature;
    if (!isSame)
        kept.signature.swap(_signature);

    if (kept.heldVertices)
    {
        segment.isFilled = isSame && hasSameContent(kept, segment);
        if (!segment.isFilled)
        {
            // Something began to move and the segments are others now, or colors fade. Keeping it again and again would only cost time.
            drop(kept);
            kept.waitingFrames = 1u << std::min(++kept.changes, 5u);
            return;
        }
        kept.changes = 0;
    }
    else if (kept.waitingFrames)
    {
        --kept.waitingFrames;
        return;
    }
    else
    {
        unsigned int heldVertices = segment.vertexCount + segment.mergedVertexCount;
        for (const auto& other : _kept)
            heldVertices += other.heldVertices;
        if (heldVertices > MAX_KEPT_VERTICES || !hold(kept, segment))
            return;
    }
    segment.isShared = false;
    segment.buffers = {kept.vertexBuffer, kept.mergedVertexBuffer, kept.indexBuffer};
}

bool TrianglesBatcher::canDrawText() const
{
    return _multiTextureBatching && _mergedProgram && _mergedProgram->isValid();
}

bool TrianglesBatcher::hasSpace(const TrianglesCommand& command) const
{
    return _vertexCount + command.getVertexCount() <= Renderer::VBO_SIZE && _indexCount + command.getIndexCount() <= Renderer::INDEX_VBO_SIZE;
}

void TrianglesBatcher::queue(TrianglesCommand* command)
{
    // in the same batch as the command before?
    const auto last = _batches.empty() ? nullptr : _batches.back().command;
    if (!last || last->isSkipBatching() || command->isSkipBatching() || last->getMaterialID() != command->getMaterialID()
        || !command->getPipelineDescriptor().programState->hasSameContent(*last->getPipelineDescriptor().programState))
        _batches.emplace_back();

    auto& batch = _batches.back();
    batch.command = command;
    ++batch.commandCount;
    batch.vertexCount += static_cast<unsigned int>(command->getVertexCount());
    batch.indexCount += static_cast<unsigned int>(command->getIndexCount());
    batch.hasText |= command->getTextureContent() != TrianglesCommand::TextureContent::COLOR;

    _commands.push_back(command);
    _vertexCount += static_cast<unsigned int>(command->getVertexCount());
    _indexCount += static_cast<unsigned int>(command->getIndexCount());
    if (command->isStill())
        _stillVertexCount += static_cast<unsigned int>(command->getVertexCount());
}

void TrianglesBatcher::clear()
{
    _batches.clear();
    _commands.clear();
    _vertexCount = _indexCount = _stillVertexCount = 0;
}

bool TrianglesBatcher::prepareMergedProgram()
{
    if (_mergedProgramState)
        return true;
    if (!_mergedProgram || !_mergedProgram->isValid())
        return false;

    _mergedProgramState = new (std::nothrow) backend::ProgramState(_mergedProgram);
    _mergedMvpLocation = _mergedProgram->getUniformLocation(backend::Uniform::MVP_MATRIX);
    for (unsigned int i = 0; i < MAX_MERGED_TEXTURES; ++i)
        _mergedTextureLocations[i] = _mergedProgram->getUniformLocation("u_texture" + std::to_string(i));
    auto layout = _mergedProgramState->getVertexLayout();
    layout->setAttribute(backend::ATTRIBUTE_NAME_POSITION, _mergedProgram->getAttributeLocation(backend::Attribute::POSITION), backend::VertexFormat::FLOAT3, offsetof(MergedVertex, vertex.vertices), false);
    layout->setAttribute(backend::ATTRIBUTE_NAME_COLOR, _mergedProgram->getAttributeLocation(backend::Attribute::COLOR), backend::VertexFormat::UBYTE4, offsetof(MergedVertex, vertex.colors), true);
    layout->setAttribute(backend::ATTRIBUTE_NAME_TEXCOORD, _mergedProgram->getAttributeLocation(backend::Attribute::TEXCOORD), backend::VertexFormat::FLOAT2, offsetof(MergedVertex, vertex.texCoords), false);
    layout->setAttribute("a_textureIndex", _mergedProgram->getAttributeLocation("a_textureIndex"), backend::VertexFormat::FLOAT, offsetof(MergedVertex, textureIndex), false);
    layout->setLayout(sizeof(MergedVertex));
    _mergedVertexBuffer = backend::Device::getInstance()->newBuffer(Renderer::VBO_SIZE * sizeof(MergedVertex), backend::BufferType::VERTEX, backend::BufferUsage::DYNAMIC);
    return true;
}

uint32_t TrianglesBatcher::getContentId(const Batch& batch) const
{
    const auto programState = batch.command->getPipelineDescriptor().programState;
    const bool builtin = !batch.command->isSkipBatching() && programState->getProgram()->getProgramType() == backend::ProgramType::POSITION_TEXTURE_COLOR;
    return builtin ? programState->getMergeableContentId() : 0;
}

/** Finds out how many batches from `first` on can be drawn at once and gives their textures slots. */
TrianglesBatcher::Run TrianglesBatcher::findRun(size_t first, bool mixesBlending)
{
    Run run;
    run.end = first;
    run.firstText = _batches.size();
    const auto contentId = getContentId(_batches[first]);
    const auto& blend = _batches[first].command->getPipelineDescriptor().blendDescriptor;
    const auto isUsual = [](const backend::BlendDescriptor& other) { return isSameBlend(other, PREMULTIPLIED) || isSameBlend(other, NON_PREMULTIPLIED); };
    const bool canMix = mixesBlending && isUsual(blend);
    const backend::BlendDescriptor* lastBlend = &blend;
    bool hasPremultiplied = false, hasPlainImages = false;
    std::array<backend::TextureBackend*, MAX_MERGED_TEXTURES> textures;
    auto texturesEnd = textures.begin();
    for (; contentId && run.end < _batches.size(); ++run.end)
    {
        auto& batch = _batches[run.end];
        const auto& batchBlend = batch.command->getPipelineDescriptor().blendDescriptor;
        if (getContentId(batch) != contentId || !(isSameBlend(batchBlend, blend) || (canMix && isUsual(batchBlend))))
            break;
        if (canMix)
        {
            // Only the colors of text are multiplied by the shader. The images of particles, for example, can lie on top of
            // each other many times, and every layer would round once more.
            const bool isPremultiplied = isSameBlend(batchBlend, PREMULTIPLIED);
            hasPremultiplied |= isPremultiplied;
            hasPlainImages |= !isPremultiplied && !batch.hasText;
            if (hasPremultiplied && hasPlainImages)
                break;
        }
        const auto texture = batch.command->getPipelineDescriptor().programState->getMergeableTexture();
        const auto slot = std::find(textures.begin(), texturesEnd, texture);
        if (slot == texturesEnd)
        {
            if (texturesEnd == textures.end())
                break;
            *texturesEnd++ = texture;
        }
        batch.textureSlot = static_cast<unsigned int>(slot - textures.begin());
        run.vertexCount += batch.vertexCount;
        run.blendChanges += !isSameBlend(batchBlend, *lastBlend);
        lastBlend = &batchBlend;
        if (batch.hasText)
        {
            run.firstText = std::min(run.firstText, run.end);
            run.lastText = run.end;
        }
    }
    return run;
}

unsigned int TrianglesBatcher::mergeBatches(bool isAlphaUsed)
{
    // Saving a few draw calls is not worth the more expensive shader, and neither are batches that are big already.
    static const size_t MIN_MERGED_BATCHES = MAX_MERGED_TEXTURES;
    static const size_t MAX_AVERAGE_VERTICES = 400;
    // Text is usually blended in another way than images. If the shader multiplies the color with the alpha, they can be
    // drawn together. That rounds once more, as it is always the case for images, so it has to save something. It also
    // gives the target another alpha, which nobody sees in a window.
    static const size_t MIN_BLEND_CHANGES = 4;

    const auto batchCount = _batches.size();
    const bool hasText = std::any_of(_batches.begin(), _batches.end(), [](const Batch& batch) { return batch.hasText; });
    if (!hasText && (!_multiTextureBatching || batchCount < MIN_MERGED_BATCHES))
        return 0;

    unsigned int mergedVertices = 0;
    for (size_t first = 0; first < batchCount;)
    {
        auto run = findRun(first, !isAlphaUsed);
        if (run.blendChanges && run.blendChanges < MIN_BLEND_CHANGES)
            run = findRun(first, false);

        size_t begin = first, end = run.end;
        if (end - begin < MIN_MERGED_BATCHES || run.vertexCount > (end - begin) * MAX_AVERAGE_VERTICES)
        {
            // Text needs the shader anyway, so what is between two texts goes along.
            begin = std::min(run.firstText, run.end);
            end = begin < run.end ? run.lastText + 1 : begin;
        }
        if (begin < end && prepareMergedProgram())
        {
            const auto isNonPremultiplied = [](const Batch& batch) { return isSameBlend(batch.command->getPipelineDescriptor().blendDescriptor, NON_PREMULTIPLIED); };
            const auto nonPremultiplied = std::count_if(_batches.begin() + begin, _batches.begin() + end, isNonPremultiplied);
            const bool isMixed = nonPremultiplied > 0 && nonPremultiplied < static_cast<std::ptrdiff_t>(end - begin);
            // The slots are used from the first one on, in the order of the batches.
            std::array<unsigned int, MAX_MERGED_TEXTURES> slots;
            slots.fill(MAX_MERGED_TEXTURES);
            unsigned int usedSlots = 0;
            for (size_t i = begin; i < end; ++i)
            {
                auto& batch = _batches[i];
                if (slots[batch.textureSlot] == MAX_MERGED_TEXTURES)
                    slots[batch.textureSlot] = usedSlots++;
                batch.textureSlot = slots[batch.textureSlot];
                batch.mergedBatches = 0;
                batch.isMerged = true;
                batch.isMixed = isMixed;
                batch.isPremultiplied = isMixed && isNonPremultiplied(batch);
                mergedVertices += batch.vertexCount;
            }
            _batches[begin].mergedBatches = static_cast<unsigned int>(end - begin);
        }
        first = std::max(run.end, first + 1);
    }
    return mergedVertices;
}

TrianglesCommand* TrianglesBatcher::prepare(bool isAlphaUsed)
{
    if (!_indexCount)
    {
        clear();
        return nullptr;
    }

    _usesMergedProgram = mergeBatches(isAlphaUsed) > 0;
    splitBatches();
    size_t keptCount = _nextKept;
    for (const auto& segment : _segments)
        keptCount += segment.isStill;
    if (keptCount > _kept.size())
        _kept.resize(keptCount);
    for (auto& segment : _segments)
    {
        segment.buffers = {_vertexBuffer, _mergedVertexBuffer, _indexBuffer};
        if (segment.isStill)
            useKept(_kept[_nextKept++], segment);
    }
    if (!fillBuffers())
    {
        // Out of memory: the triangles are dropped, the frame goes on.
        releaseKept();
        clear();
        return nullptr;
    }
    return _batches.front().command;
}

/** Transforms everything that is not in its buffers yet. False if there is no memory. */
bool TrianglesBatcher::fillBuffers()
{
    /** Where the next vertices and indices go. */
    struct Target
    {
        V3F_C4B_T2F* vertices = nullptr;
        MergedVertex* mergedVertices = nullptr;
        unsigned short* indices = nullptr;
        unsigned int filledVertices = 0, filledMergedVertices = 0;
        size_t filledIndices = 0;

        // The memory belongs to the frame packet: it is written once in order and never read back.
        bool allocate(const Buffers& buffers, unsigned int vertexCount, unsigned int mergedVertexCount, unsigned int indexCount)
        {
            vertices = static_cast<V3F_C4B_T2F*>(vertexCount ? buffers.vertices->replaceData(vertexCount * sizeof(V3F_C4B_T2F)) : nullptr);
            mergedVertices = static_cast<MergedVertex*>(mergedVertexCount ? buffers.mergedVertices->replaceData(mergedVertexCount * sizeof(MergedVertex)) : nullptr);
            indices = static_cast<unsigned short*>(indexCount ? buffers.indices->replaceData(indexCount * sizeof(unsigned short)) : nullptr);
            return indices && (vertices || !vertexCount) && (mergedVertices || !mergedVertexCount);
        }
    };

    unsigned int vertexCount = 0, mergedVertexCount = 0, indexCount = 0;
    for (const auto& segment : _segments)
    {
        if (!segment.isShared)
            continue;
        vertexCount += segment.vertexCount;
        mergedVertexCount += segment.mergedVertexCount;
        indexCount += segment.indexCount;
    }
    Target shared;
    if (indexCount && !shared.allocate({_vertexBuffer, _mergedVertexBuffer, _indexBuffer}, vertexCount, mergedVertexCount, indexCount))
        return false;

    for (auto& segment : _segments)
    {
        if (segment.isFilled)
            continue;
        Target own;
        if (!segment.isShared && !own.allocate(segment.buffers, segment.vertexCount, segment.mergedVertexCount, segment.indexCount))
            return false;
        auto& target = segment.isShared ? shared : own;
        segment.firstIndex = target.filledIndices;
        auto command = _commands.cbegin() + segment.firstCommand;
        for (size_t batchIndex = segment.firstBatch; batchIndex < segment.endBatch; ++batchIndex)
        {
            const auto& batch = _batches[batchIndex];
            for (unsigned int i = 0; i < batch.commandCount; ++i)
            {
                const TrianglesCommand* cmd = *command++;
                const auto count = static_cast<unsigned int>(cmd->getVertexCount());
                const auto firstVertex = batch.isMerged ? target.filledMergedVertices : target.filledVertices;
                if (batch.isMerged)
                {
                    auto merged = target.mergedVertices + firstVertex;
                    MathUtil::transformVertices(&merged->vertex, cmd->getVertices(), count, cmd->getModelView(), sizeof(MergedVertex));
                    const auto textureIndex = static_cast<float>(batch.textureSlot + 8 * static_cast<unsigned int>(cmd->getTextureContent()) + (batch.isPremultiplied ? 32 : 0));
                    for (unsigned int k = 0; k < count; ++k)
                        merged[k].textureIndex = textureIndex;
                    const auto& tint = cmd->getTint();
                    if (tint != Color4B::WHITE)
                    {
                        const auto source = cmd->getVertices();
                        for (unsigned int k = 0; k < count; ++k)
                        {
                            const auto& color = source[k].colors;
                            merged[k].vertex.colors = Color4B(color.r * tint.r / 255, color.g * tint.g / 255, color.b * tint.b / 255, color.a * tint.a / 255);
                        }
                    }
                    target.filledMergedVertices += count;
                }
                else
                {
                    MathUtil::transformVertices(target.vertices + firstVertex, cmd->getVertices(), count, cmd->getModelView());
                    target.filledVertices += count;
                }
                const unsigned short* source = cmd->getIndices();
                const size_t sourceCount = cmd->getIndexCount();
                auto indices = target.indices + target.filledIndices;
                for (size_t k = 0; k < sourceCount; ++k)
                    indices[k] = static_cast<unsigned short>(firstVertex + source[k]);
                target.filledIndices += sourceCount;
            }
        }
    }
    return true;
}

/** Sets everything the shader of merged batches needs for those that are drawn together with this one. */
void TrianglesBatcher::setMergedTextures(size_t first)
{
    const auto programState = _batches[first].command->getPipelineDescriptor().programState;
    char* values = nullptr;
    size_t size = 0;
    programState->getVertexUniformBuffer(&values, size);
    _mergedProgramState->setSharedUniform(_mergedMvpLocation, values, size, programState->getMergeableContentId());
    unsigned int slots = 0;
    for (size_t i = first; i < _batches.size() && (i == first || (_batches[i].isMerged && !_batches[i].mergedBatches)); ++i)
    {
        const auto& merged = _batches[i];
        if (merged.textureSlot < slots)
            continue;
        _mergedProgramState->setTexture(_mergedTextureLocations[slots], slots, merged.command->getPipelineDescriptor().programState->getMergeableTexture());
        ++slots;
    }
    for (; slots < MAX_MERGED_TEXTURES; ++slots)
        _mergedProgramState->setTexture(_mergedTextureLocations[slots], slots, nullptr);
}

unsigned int TrianglesBatcher::draw(backend::CommandBuffer& commandBuffer)
{
    unsigned int draws = 0;
    for (const auto& segment : _segments)
    {
        commandBuffer.setIndexBuffer(segment.buffers.indices);
        size_t offset = segment.firstIndex;
        for (size_t i = segment.firstBatch; i < segment.endBatch;)
        {
            // Blending, the program state and the vertex buffer are all that differs between draws.
            const auto& batch = _batches[i];
            const auto& pipelineDescriptor = batch.command->getPipelineDescriptor();
            auto programState = pipelineDescriptor.programState;
            auto indexCount = batch.indexCount;
            commandBuffer.setVertexBuffer(batch.isMerged ? segment.buffers.mergedVertices : segment.buffers.vertices);
            if (batch.isMerged)
            {
                // Batches that are drawn at once can go on in the next segment. What is set here stays the same then.
                if (batch.mergedBatches)
                    setMergedTextures(i);
                while (i + 1 < segment.endBatch && _batches[i + 1].isMerged && !_batches[i + 1].mergedBatches)
                    indexCount += _batches[++i].indexCount;
                programState = _mergedProgramState;
            }
            commandBuffer.setBlend(batch.isMixed ? PREMULTIPLIED : pipelineDescriptor.blendDescriptor);
            commandBuffer.setProgramState(programState);
            commandBuffer.drawElements(backend::PrimitiveType::TRIANGLE, backend::IndexFormat::U_SHORT, indexCount, offset * sizeof(unsigned short));

            offset += indexCount;
            ++draws;
            ++i;
        }
    }

    if (_usesMergedProgram)
    {
        // Do not keep textures alive that the game releases.
        for (unsigned int i = 0; i < MAX_MERGED_TEXTURES; ++i)
            _mergedProgramState->setTexture(_mergedTextureLocations[i], i, nullptr);
    }
    clear();
    return draws;
}

NS_CC_END
