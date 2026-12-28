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

#include "TestSupport.h"
#include "renderer/backend/executor/RenderExecutor.h"

#include <chrono>
#include <map>
#include <set>
#include <thread>

/**
 * An executor without a graphics API. It keeps the content of every resource as bytes and reduces each draw to a
 * hash of everything the draw depends on, so two runs that would draw the same picture leave the same trace.
 */
class ModelExecutor final : public cocos2d::backend::RenderExecutor
{
public:
    /** Deliberate mistakes. A test that still passes with one of them would not notice the real thing. */
    enum class Fault
    {
        NONE,
        SWAP_COMMANDS,  ///< Executes two neighbouring commands in the wrong order.
        DROP_UPDATE,    ///< Loses one buffer update.
        STALE_UNIFORMS, ///< Draws once with the uniforms of the draw before.
        SKIP_COMMAND,   ///< Loses one draw.
    };

    struct Shared
    {
        std::vector<uint64_t> trace;
        std::set<std::thread::id> threads;
        std::vector<std::string> errors;
        int presents = 0;
        int nativeCalls = 0;
        std::atomic<int> packetsExecuted{0};
        std::atomic<int> resources{0};      ///< Buffers and textures that exist.
        std::atomic<bool> blocked{false};   ///< Holds the executor before the next packet while true.
        unsigned int delaySeed = 0;         ///< Not 0: waits for a random time before packets.
        bool separateStages = false;
        Fault fault = Fault::NONE;
        int faultPosition = 0;
        bool faultHappened = false;
    };
    /** The executor belongs to the device; what tests look at has to outlive it. */
    static Shared& shared();
    static void reset()
    {
        shared().~Shared();
        new (&shared()) Shared();
    }

    explicit ModelExecutor(cocos2d::backend::ExecutorReports& reports);

    const cocos2d::backend::DeviceCaps& caps() const override { return _caps; }
    void execute(cocos2d::backend::FramePacket& packet) override;
    bool inspectProgram(const cocos2d::backend::ProgramSource& source, cocos2d::backend::ProgramReflection& reflection) override;

    void execute(const cocos2d::backend::CreateBufferCommand& command);
    void execute(const cocos2d::backend::UpdateBufferCommand& command);
    void execute(const cocos2d::backend::DestroyBufferCommand& command);
    void execute(const cocos2d::backend::CreateTextureCommand& command);
    void execute(const cocos2d::backend::UploadTextureCommand& command);
    void execute(const cocos2d::backend::UpdateSamplerCommand& command);
    void execute(const cocos2d::backend::GenerateMipmapsCommand& command);
    void execute(const cocos2d::backend::DestroyTextureCommand& command);
    void execute(const cocos2d::backend::CreateProgramCommand& command);
    void execute(const cocos2d::backend::DestroyProgramCommand& command);
    void execute(const cocos2d::backend::BeginPassCommand& command);
    void execute(const cocos2d::backend::DrawCommand& command);
    void execute(const cocos2d::backend::ReadTextureCommand& command);
    void execute(const cocos2d::backend::CaptureScreenCommand& command);
    void execute(const cocos2d::backend::SetFrameBufferOnlyCommand&) {}
    void execute(const cocos2d::backend::NativeCallCommand& command);
    void execute(const cocos2d::backend::PresentCommand&) { ++shared().presents; }
    void reportCorruptPacket(uint32_t type, uint32_t size);

    /** The uniforms every model program has. */
    static constexpr int MVP_LOCATION = 1, COLOR_LOCATION = 2, TEXTURE_LOCATION = 3, TEXTURE1_LOCATION = 4;
    static constexpr std::size_t UNIFORM_BYTES = 64 + 16 + 4 + 4;

private:
    struct BufferModel
    {
        std::vector<unsigned char> content;
    };
    struct TextureModel
    {
        uint32_t width = 0, height = 0, bytesPerPixel = 0;
        std::vector<unsigned char> content; ///< First level.
        uint64_t drawn = 0;                 ///< Changes with every draw or clear that targets the texture.
        uint64_t hash() const { return Hash().bytes(content.data(), content.size()).add(drawn).value(); }
    };
    struct ProgramModel
    {
        uint64_t source = 0;
    };

    uint64_t& targetContent();
    void error(const std::string& message) { shared().errors.push_back(message); }

    cocos2d::backend::DeviceCaps _caps;
    cocos2d::backend::FramePacket* _packet = nullptr;
    cocos2d::backend::ResourceTable<cocos2d::backend::BufferHandle, BufferModel> _buffers;
    cocos2d::backend::ResourceTable<cocos2d::backend::TextureHandle, TextureModel> _textures;
    cocos2d::backend::ResourceTable<cocos2d::backend::ProgramHandle, ProgramModel> _programs;
    cocos2d::backend::TextureHandle _target;
    uint64_t _windowContent = 0;
    uint64_t _lostContent = 0;
    int _position = 0;
    std::vector<unsigned char> _previousUniforms;
    unsigned int _random = 0;
};
