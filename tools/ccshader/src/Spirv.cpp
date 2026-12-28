#include "Spirv.h"

#include "SPIRV/GlslangToSpv.h"
#include "glslang/Public/ResourceLimits.h"
#include "glslang/Public/ShaderLang.h"
#include "spirv_msl.hpp"

#include <cstdlib>
#include <memory>
#include <sstream>

namespace ccshader {

namespace {

/** glslang has to be set up once before threads use it. */
struct GlslangProcess
{
    GlslangProcess() { glslang::InitializeProcess(); }
    ~GlslangProcess() { glslang::FinalizeProcess(); }
};

void prepareGlslang()
{
    static const GlslangProcess process;
}

/** "ERROR: 0:12: 'x' : undeclared identifier" to a line of the source. */
void reportLog(const std::string& log, const ParsedStage& stage, const GeneratedText& generated, Diagnostics& diagnostics)
{
    std::istringstream lines(log);
    bool isReported = false;
    for (std::string line; std::getline(lines, line);)
    {
        if (line.compare(0, 6, "ERROR:") != 0)
            continue;
        std::string text = line.substr(6);
        int source = 0;
        char* end = nullptr;
        const auto colon = text.find(':');
        if (colon != std::string::npos)
        {
            const long number = std::strtol(text.c_str() + colon + 1, &end, 10);
            if (*end == ':')
            {
                text = end + 1;
                if (number > 0 && static_cast<std::size_t>(number) <= generated.lines.size())
                    source = generated.lines[number - 1];
            }
        }
        if (isReported && (text.find("compilation terminated") != std::string::npos || text.find("compilation errors") != std::string::npos))
            continue;
        while (!text.empty() && (text[0] == ' ' || text.compare(0, 5, "'' : ") == 0))
            text.erase(0, text[0] == ' ' ? 1 : 5);
        diagnostics.error(stage.file, source, text);
        isReported = true;
    }
    if (!isReported)
        diagnostics.error(stage.file, 0, "cannot be compiled: " + log);
}

/** glslang puts members where std140 says. If we ever disagree, the game would write to the wrong place. */
bool checkOffsets(const ParsedProgram& program, const std::vector<uint32_t>& spirv, const std::string& file, Diagnostics& diagnostics)
{
    const spirv_cross::Compiler compiler(spirv);
    for (const auto& block : compiler.get_shader_resources().uniform_buffers)
    {
        const auto& type = compiler.get_type(block.base_type_id);
        bool isSame = type.member_types.size() == program.uniforms.size();
        for (uint32_t i = 0; isSame && i < program.uniforms.size(); ++i)
            isSame = compiler.type_struct_member_offset(type, i) == program.uniforms[i].offset;
        if (!isSame)
        {
            diagnostics.error(file, 0, "internal error: uniforms are not where they are expected");
            return false;
        }
    }
    return true;
}

}

bool compileSpirv(const ParsedProgram& program, GlslVersion version, SpirvProgram& result, Diagnostics& diagnostics)
{
    prepareGlslang();
    constexpr auto MESSAGES = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    std::unique_ptr<glslang::TShader> shaders[2];
    glslang::TProgram linked;
    for (const auto stage : {Stage::VERTEX, Stage::FRAGMENT})
    {
        const auto& parsed = stage == Stage::VERTEX ? program.vertex : program.fragment;
        const auto language = stage == Stage::VERTEX ? EShLangVertex : EShLangFragment;
        const auto generated = emitGlsl(program, stage, version);
        auto& shader = shaders[static_cast<int>(stage)];
        shader = std::make_unique<glslang::TShader>(language);
        const char* text = generated.text.c_str();
        shader->setStrings(&text, 1);
        shader->setEnvInput(glslang::EShSourceGlsl, language, glslang::EShClientVulkan, 100);
        shader->setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
        shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!shader->parse(GetDefaultResources(), 450, false, MESSAGES))
            reportLog(shader->getInfoLog(), parsed, generated, diagnostics);
        else
            linked.addShader(shader.get());
    }
    if (diagnostics.hasErrors())
        return false;
    if (!linked.link(MESSAGES))
    {
        diagnostics.error(program.fragment.file, 0, std::string("does not fit to ") + program.vertex.file + ": " + linked.getInfoLog());
        return false;
    }
    glslang::GlslangToSpv(*linked.getIntermediate(EShLangVertex), result.vertex);
    glslang::GlslangToSpv(*linked.getIntermediate(EShLangFragment), result.fragment);
    return checkOffsets(program, result.vertex, program.vertex.file, diagnostics) && checkOffsets(program, result.fragment, program.fragment.file, diagnostics);
}

bool checkGlsl(const ParsedStage& stage, const GeneratedText& generated, GlslVersion version, Diagnostics& diagnostics)
{
    prepareGlslang();
    const bool isEmbedded = version == GlslVersion::ESSL_100 || version == GlslVersion::ESSL_300;
    glslang::TShader shader(stage.stage == Stage::VERTEX ? EShLangVertex : EShLangFragment);
    const char* text = generated.text.c_str();
    shader.setStrings(&text, 1);
    if (!shader.parse(GetDefaultResources(), isEmbedded ? 100 : 330, isEmbedded ? EEsProfile : ECoreProfile, false, false, EShMsgDefault))
        reportLog(shader.getInfoLog(), stage, generated, diagnostics);
    return !diagnostics.hasErrors();
}

bool translateToMetal(const ParsedProgram& program, const SpirvProgram& spirv, std::string& vertex, std::string& fragment, Diagnostics& diagnostics)
{
    for (const auto stage : {Stage::VERTEX, Stage::FRAGMENT})
    {
        const bool isVertex = stage == Stage::VERTEX;
        try
        {
            spirv_cross::CompilerMSL compiler(isVertex ? spirv.vertex : spirv.fragment);
            auto common = compiler.get_common_options();
            common.vertex.fixup_clipspace = true; // The depth of OpenGL is -1 to 1, that of Metal 0 to 1.
            compiler.set_common_options(common);
            auto options = compiler.get_msl_options();
            options.set_msl_version(2, 0);
            compiler.set_msl_options(options);
            for (uint32_t slot = 0; slot < program.samplers.size(); ++slot)
            {
                spirv_cross::MSLResourceBinding binding;
                binding.stage = isVertex ? spv::ExecutionModelVertex : spv::ExecutionModelFragment;
                binding.binding = slot + 1;
                binding.msl_texture = binding.msl_sampler = slot;
                compiler.add_msl_resource_binding(binding);
            }
            (isVertex ? vertex : fragment) = compiler.compile();
        }
        catch (const std::exception& exception)
        {
            diagnostics.error(isVertex ? program.vertex.file : program.fragment.file, 0, std::string("cannot be translated to Metal: ") + exception.what());
        }
    }
    return !diagnostics.hasErrors();
}

}
