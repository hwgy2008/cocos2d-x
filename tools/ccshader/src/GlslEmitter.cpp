#include "GlslEmitter.h"

#include <algorithm>
#include <cctype>
#include <map>

namespace ccshader {

namespace {

struct Dialect
{
    const char* version;
    bool isModern;     ///< "in" and "out" instead of "attribute" and "varying".
    bool hasPrecision;
    bool hasBlock;     ///< Uniforms are members of one block.
    bool hasLocations; ///< Everything between stages and to the game has a number.
    bool isVulkan;
};

const Dialect& dialectOf(GlslVersion version)
{
    static const Dialect DIALECTS[] = {
        {"#version 330", true, false, false, false, false},
        {"#version 100", false, true, false, false, false},
        {"#version 300 es", true, true, false, false, false},
        {"#version 450", true, true, true, true, false},
        {"#version 450", true, false, true, true, true},
        {"#version 450", true, true, true, true, true}};
    return DIALECTS[static_cast<int>(version)];
}

const Declaration* findUniform(const ParsedStage& stage, const std::string& name)
{
    for (const auto& uniform : stage.uniforms)
        if (uniform.name == name)
            return &uniform;
    return nullptr;
}

std::string defaultPrecision(const ParsedStage& stage, bool isFloat)
{
    const auto& given = isFloat ? stage.floatPrecision : stage.intPrecision;
    if (!given.empty())
        return given;
    // What the engine puts in front of every shader on Android.
    return stage.stage == Stage::VERTEX ? "highp" : "mediump";
}

/**
 * Newer languages have no gl_FragColor, so the output is declared here and the author cannot give it a precision. It follows the default one of
 * the shader: whoever asks for highp would otherwise still get a color that was rounded to mediump in the last step. gl_FragColor is
 * mediump in OpenGL ES 2.0, so it is never less than that.
 */
std::string outputPrecision(const ParsedStage& fragment)
{
    return defaultPrecision(fragment, true) == "highp" ? "highp" : "mediump";
}

std::string effectivePrecision(const ParsedStage& stage, const Declaration& declaration)
{
    const std::string type = declaration.type->name;
    return declaration.precision.empty() ? defaultPrecision(stage, type[0] != 'i') : declaration.precision;
}

class Writer
{
public:
    void line(const std::string& text, int source = 0)
    {
        _result.text += text + '\n';
        _result.lines.push_back(source);
    }
    GeneratedText take() { return std::move(_result); }

private:
    GeneratedText _result;
};

/** Replaces whole names in text that was not split into tokens. */
std::string replaceNames(const std::string& text, const std::map<std::string, std::string>& names)
{
    std::string result, word;
    const auto flush = [&] {
        const auto name = names.find(word);
        result += name == names.end() ? word : name->second;
        word.clear();
    };
    for (const char c : text)
    {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
        {
            word += c;
            continue;
        }
        flush();
        result += c;
    }
    flush();
    return result;
}

std::string declare(const Declaration& declaration, const std::string& name, bool hasPrecision)
{
    std::string text;
    if (hasPrecision && !declaration.precision.empty())
        text += declaration.precision + ' ';
    text += std::string(declaration.type->name) + ' ' + name;
    if (declaration.arraySize)
        text += '[' + std::to_string(declaration.arraySize) + ']';
    return text;
}

uint32_t locationsOf(const Declaration& declaration)
{
    return declaration.type->columns * (declaration.arraySize ? declaration.arraySize : 1);
}

/** What the fragment shader uses instead of names whose direction depends on the target, and how it is calculated. */
struct FlippedName
{
    const char* name;
    const char* replacement;
    const char* declaration;
    const char* start; ///< Runs before the shader.
};
// cc_Flip is (1, 0) for textures, whose first row is the lowest one as in OpenGL. It is (-1, height) for the window.
const FlippedName FLIPPED_NAMES[] = {
    {"gl_FragCoord", "cc_FragCoord", "highp vec4 cc_FragCoord;", "cc_FragCoord = vec4(gl_FragCoord.x, gl_FragCoord.y * cc_Flip.x + cc_Flip.y, gl_FragCoord.zw);"},
    {"gl_PointCoord", "cc_PointCoord", "highp vec2 cc_PointCoord;", "cc_PointCoord = vec2(gl_PointCoord.x, cc_Flip.x < 0.0 ? gl_PointCoord.y : 1.0 - gl_PointCoord.y);"},
    {"dFdy", "cc_dFdy", "float cc_dFdy(float v) { return dFdy(v) * cc_Flip.x; }  vec2 cc_dFdy(vec2 v) { return dFdy(v) * cc_Flip.x; }  "
                        "vec3 cc_dFdy(vec3 v) { return dFdy(v) * cc_Flip.x; }  vec4 cc_dFdy(vec4 v) { return dFdy(v) * cc_Flip.x; }", ""}};

}

bool dependsOnFlip(const ParsedProgram& program)
{
    return std::any_of(std::begin(FLIPPED_NAMES), std::end(FLIPPED_NAMES), [&program](const FlippedName& item) { return program.fragment.uses(item.name); });
}

std::string vertexUniformName(const ParsedProgram& program, const Declaration& uniform, GlslVersion version)
{
    if (version != GlslVersion::ESSL_100 && version != GlslVersion::ESSL_300)
        return uniform.outputName;
    const auto vertex = findUniform(program.vertex, uniform.name);
    const auto fragment = findUniform(program.fragment, uniform.name);
    if (!vertex || !fragment || uniform.type->isSampler() || effectivePrecision(program.vertex, *vertex) == effectivePrecision(program.fragment, *fragment))
        return uniform.outputName;
    return uniform.outputName + "_vs";
}

GeneratedText emitGlsl(const ParsedProgram& program, Stage stage, GlslVersion version)
{
    const Dialect& dialect = dialectOf(version);
    const bool isVertex = stage == Stage::VERTEX;
    const ParsedStage& source = isVertex ? program.vertex : program.fragment;
    std::map<std::string, std::string> names;
    Writer writer;

    writer.line(dialect.version);
    if (version == GlslVersion::ESSL_100)
        for (const auto& extension : source.extensions)
            writer.line(extension);
    if (dialect.hasPrecision)
    {
        writer.line("precision " + defaultPrecision(source, true) + " float;");
        writer.line("precision " + defaultPrecision(source, false) + " int;");
    }

    if (dialect.hasBlock && !program.uniforms.empty())
    {
        writer.line("layout(set = 0, binding = 0, std140) uniform Uniforms");
        writer.line("{");
        for (const auto& member : program.uniforms)
            writer.line("    " + declare(member.declaration, member.declaration.outputName, false) + ";", findUniform(source, member.declaration.name) ? member.declaration.line : 0);
        writer.line("};");
    }
    for (const auto& uniform : source.uniforms)
    {
        std::string prefix;
        if (dialect.hasBlock && !uniform.type->isSampler())
            continue;
        if (dialect.hasBlock)
        {
            uint32_t slot = 0;
            while (program.samplers[slot].name != uniform.name)
                ++slot;
            prefix = dialect.isVulkan ? "layout(set = 1, binding = " + std::to_string(slot) + ") " : "layout(set = 0, binding = " + std::to_string(slot + 1) + ") ";
        }
        const auto name = isVertex ? vertexUniformName(program, uniform, version) : uniform.outputName;
        if (name != uniform.outputName)
            names[uniform.outputName] = name;
        writer.line(prefix + "uniform " + declare(uniform, name, dialect.hasPrecision) + ";", uniform.line);
    }

    uint32_t location = 0;
    for (const auto& attribute : source.attributes)
    {
        const std::string prefix = dialect.isModern ? "layout(location = " + std::to_string(location) + ") in " : "attribute ";
        writer.line(prefix + declare(attribute, attribute.outputName, dialect.hasPrecision) + ";", attribute.line);
        location += locationsOf(attribute);
    }
    // The vertex shader decides the locations, because it has every varying.
    for (const auto& varying : source.varyings)
    {
        std::string prefix;
        if (dialect.hasLocations)
        {
            location = 0;
            for (const auto& other : program.vertex.varyings)
            {
                if (other.name == varying.name)
                    break;
                location += locationsOf(other);
            }
            prefix = "layout(location = " + std::to_string(location) + ") ";
        }
        if (varying.isInvariant && (isVertex || !dialect.isModern))
            prefix += "invariant ";
        prefix += dialect.isModern ? (isVertex ? "out " : "in ") : "varying ";
        writer.line(prefix + declare(varying, varying.outputName, dialect.hasPrecision) + ";", varying.line);
    }

    if (dialect.isModern)
    {
        if (!isVertex)
            writer.line("layout(location = 0) out " + (dialect.hasPrecision ? outputPrecision(source) + ' ' : "") + "vec4 cc_FragColor;");
        names.insert({{"texture2D", "texture"}, {"textureCube", "texture"}, {"texture2DProj", "textureProj"}, {"texture2DLod", "textureLod"}, {"textureCubeLod", "textureLod"},
            {"texture2DProjLod", "textureProjLod"}, {"texture2DLodEXT", "textureLod"}, {"textureCubeLodEXT", "textureLod"}, {"gl_FragColor", "cc_FragColor"}});
    }

    std::string start, end;
    if (dialect.isVulkan)
    {
        names["main"] = "cc_main";
        if (isVertex)
        {
            // Not needed if the device can do it itself, which gives exactly the depth of OpenGL.
            writer.line("layout(constant_id = 1) const bool cc_ConvertsDepth = true;");
            end = " if (cc_ConvertsDepth) gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;";
        }
        if (isVertex && !source.uses("gl_PointSize"))
        {
            // Only pipelines that draw points set it. Mobile GPUs lose an optimization if the size is always written.
            writer.line("layout(constant_id = 0) const bool cc_DrawsPoints = false;");
            start = " if (cc_DrawsPoints) gl_PointSize = 1.0;";
        }
        if (!isVertex)
        {
            if (dependsOnFlip(program))
                writer.line("layout(push_constant) uniform cc_Target { highp vec2 cc_Flip; };");
            for (const auto& item : FLIPPED_NAMES)
            {
                if (!source.uses(item.name))
                    continue;
                names[item.name] = item.replacement;
                writer.line(item.declaration);
                start += std::string(" ") + item.start;
            }
        }
    }

    std::string text;
    int line = 0;
    for (const auto& token : source.body)
    {
        if (token.line != line && line)
        {
            writer.line(text, line);
            text.clear();
        }
        line = token.line;
        text += token.space + replaceNames(token.text, names);
    }
    if (line)
        writer.line(text, line);
    if (dialect.isVulkan)
        writer.line("void main() {" + start + " cc_main();" + end + " }");
    return writer.take();
}

}
