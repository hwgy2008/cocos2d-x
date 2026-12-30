#include "Shader.h"

#include <algorithm>
#include <set>

namespace ccshader {

namespace {

const TypeInfo TYPES[] = {
    {"float", 1, 1}, {"vec2", 1, 2}, {"vec3", 1, 3}, {"vec4", 1, 4},
    {"int", 1, 1}, {"ivec2", 1, 2}, {"ivec3", 1, 3}, {"ivec4", 1, 4},
    {"bool", 1, 1}, {"bvec2", 1, 2}, {"bvec3", 1, 3}, {"bvec4", 1, 4},
    {"mat2", 2, 2}, {"mat3", 3, 3}, {"mat4", 4, 4},
    {"sampler2D", 1, 0}, {"samplerCube", 1, 0}};

/** Valid names in OpenGL ES 2.0 that newer languages reserve. */
bool isReservedLater(const std::string& name)
{
    static const std::set<std::string> NAMES = {"sample", "patch", "buffer", "shared", "centroid", "flat", "smooth", "noperspective", "layout", "coherent", "restrict", "readonly", "writeonly", "subroutine", "precise", "resource", "texture", "textureLod", "textureProj", "uint", "uvec2", "uvec3", "uvec4", "switch", "case", "default", "isnan", "isinf", "round", "trunc", "inverse", "transpose", "determinant"};
    return NAMES.count(name) != 0;
}

class StageParser
{
public:
    StageParser(Stage stage, const ShaderSource& source, const Macros& macros, Diagnostics& diagnostics)
    : _source(source)
    , _diagnostics(diagnostics)
    {
        _result.stage = stage;
        _result.file = source.file;
        auto preprocessed = preprocess(source.file, source.text, macros, diagnostics);
        _tokens = std::move(preprocessed.tokens);
        _result.extensions = std::move(preprocessed.extensions);
        _result.checksForHighp = preprocessed.conditionNames.count("GL_FRAGMENT_PRECISION_HIGH") != 0;
    }

    ParsedStage run()
    {
        int depth = 0;
        while (_next < _tokens.size())
        {
            const Token& token = _tokens[_next];
            if (depth == 0 && isDeclaration())
            {
                declaration();
                continue;
            }
            if (depth == 0 && token.is("precision"))
            {
                precision();
                continue;
            }
            if (depth == 0 && token.is("const"))
                constant();
            if (token.is("{") || token.is("("))
                ++depth;
            else if (token.is("}") || token.is(")"))
                --depth;
            if (depth < 0)
            {
                error(token.line, "'" + token.text + "' closes nothing");
                depth = 0;
            }
            if (token.kind == Token::Kind::IDENTIFIER && (token.is("uniform") || token.is("attribute") || token.is("varying")))
                error(token.line, "'" + token.text + "' is only allowed outside of functions");
            _result.body.push_back(token);
            ++_next;
        }
        if (depth > 0)
            error(_tokens.back().line, "a bracket is not closed");
        renameReserved();
        return std::move(_result);
    }

private:
    void error(int line, std::string text) { _diagnostics.error(_source.file, line, std::move(text)); }

    bool isDeclaration() const
    {
        const auto isKeyword = [this](std::size_t i) { return i < _tokens.size() && (_tokens[i].is("uniform") || _tokens[i].is("attribute") || _tokens[i].is("varying")); };
        return isKeyword(_next) || (_tokens[_next].is("invariant") && isKeyword(_next + 1));
    }

    /** Moves past the next ';' and returns the tokens before it. */
    bool statement(Tokens& tokens)
    {
        const int line = _tokens[_next].line;
        for (; _next < _tokens.size(); ++_next)
        {
            const Token& token = _tokens[_next];
            if (token.is(";"))
            {
                ++_next;
                return true;
            }
            // A missing ';' swallows the next statement, which starts in a new line with a name.
            if (token.is("{") || token.is("(") || token.kind == Token::Kind::DIRECTIVE
                || (token.line != line && token.kind == Token::Kind::IDENTIFIER && !tokens.empty() && !tokens.back().is(",") && tokens.size() > 2))
                break;
            tokens.push_back(token);
        }
        error(tokens.empty() ? line : tokens.back().line, "expected ';' at the end of this line");
        return false;
    }

    void precision()
    {
        Tokens tokens;
        const int line = _tokens[_next].line;
        if (!statement(tokens))
            return;
        if (tokens.size() != 3)
            return error(line, "cannot read this precision statement");
        if (tokens[2].is("float"))
            _result.floatPrecision = tokens[1].text;
        else if (tokens[2].is("int"))
            _result.intPrecision = tokens[1].text;
        // Samplers have their own default, which nothing needs to change.
    }

    /** Remembers "const int NAME = value;" for array sizes. It stays in the body. */
    void constant()
    {
        std::size_t i = _next + 1;
        if (i < _tokens.size() && (_tokens[i].is("lowp") || _tokens[i].is("mediump") || _tokens[i].is("highp")))
            ++i;
        if (i + 3 >= _tokens.size() || !_tokens[i].is("int") || !_tokens[i + 2].is("="))
            return;
        Tokens expression;
        for (std::size_t k = i + 3; k < _tokens.size() && !_tokens[k].is(";"); ++k)
            expression.push_back(_tokens[k]);
        long long value = 0;
        if (evaluateConstant(expression, _constants, value))
            _constants[_tokens[i + 1].text] = std::to_string(value);
    }

    void declaration()
    {
        Tokens tokens;
        const int line = _tokens[_next].line;
        if (!statement(tokens))
            return;
        std::size_t i = 0;
        Declaration first;
        first.line = line;
        if (tokens[i].is("invariant"))
        {
            first.isInvariant = true;
            ++i;
        }
        const std::string kind = tokens[i++].text;
        if (i < tokens.size() && (tokens[i].is("lowp") || tokens[i].is("mediump") || tokens[i].is("highp")))
            first.precision = tokens[i++].text;
        if (i + 1 >= tokens.size())
            return error(line, "cannot read this declaration");
        first.type = findType(tokens[i].text);
        if (!first.type)
            return error(line, "'" + tokens[i].text + "' cannot be used for a " + kind);
        if (first.type->isSampler() && kind != "uniform")
            return error(line, "a sampler has to be a uniform");
        if (kind == "attribute" && _result.stage == Stage::FRAGMENT)
            return error(line, "a fragment shader has no attributes");
        ++i;

        while (i < tokens.size())
        {
            Declaration item = first;
            if (tokens[i].kind != Token::Kind::IDENTIFIER)
                return error(tokens[i].line, "expected a name instead of '" + tokens[i].text + "'");
            item.name = item.outputName = tokens[i].text;
            item.line = tokens[i].line;
            ++i;
            if (i < tokens.size() && tokens[i].is("["))
            {
                Tokens size;
                for (++i; i < tokens.size() && !tokens[i].is("]"); ++i)
                    size.push_back(tokens[i]);
                long long value = 0;
                if (i >= tokens.size() || !evaluateConstant(size, _constants, value) || value < 1 || value > 65535)
                    return error(line, "the size of '" + item.name + "' is not a constant number");
                item.arraySize = static_cast<uint32_t>(value);
                ++i;
            }
            auto& list = kind == "uniform" ? _result.uniforms : kind == "attribute" ? _result.attributes : _result.varyings;
            if (std::any_of(list.begin(), list.end(), [&item](const Declaration& other) { return other.name == item.name; }))
                error(item.line, "'" + item.name + "' is declared twice");
            else
                list.push_back(item);
            if (i < tokens.size() && (!tokens[i].is(",") || i + 1 == tokens.size()))
                return error(tokens[i].line, "expected ',' or ';' instead of '" + tokens[i].text + "'");
            ++i;
        }
    }

    void renameReserved()
    {
        std::set<std::string> renamed;
        for (auto list : {&_result.uniforms, &_result.attributes, &_result.varyings})
            for (auto& declaration : *list)
                if (isReservedLater(declaration.name))
                    declaration.outputName = "cc_" + declaration.name;
        for (std::size_t i = 0; i < _result.body.size(); ++i)
        {
            auto& token = _result.body[i];
            if (token.kind == Token::Kind::IDENTIFIER && isReservedLater(token.text) && !(i && _result.body[i - 1].is(".")))
                token.text = "cc_" + token.text;
        }
    }

    const ShaderSource& _source;
    Diagnostics& _diagnostics;
    ParsedStage _result;
    Tokens _tokens;
    Macros _constants;
    std::size_t _next = 0;
};

bool isSameType(const Declaration& a, const Declaration& b)
{
    return a.type == b.type && a.arraySize == b.arraySize;
}

/** The fragment shader may declare what it does not use; what it uses has to come from the vertex shader. */
void matchVaryings(const ParsedStage& vertex, ParsedStage& fragment, Diagnostics& diagnostics)
{
    std::erase_if(fragment.varyings, [&](const Declaration& varying) {
        const auto source = std::find_if(vertex.varyings.begin(), vertex.varyings.end(), [&](const Declaration& other) { return other.name == varying.name; });
        if (source != vertex.varyings.end())
        {
            if (!isSameType(*source, varying))
                diagnostics.error(fragment.file, varying.line, "'" + varying.name + "' has another type in " + vertex.file);
            return false;
        }
        if (fragment.uses(varying.outputName))
            diagnostics.error(fragment.file, varying.line, "'" + varying.name + "' is not set by " + vertex.file + "; name the right vertex shader with \"// @vertex file\"");
        return true;
    });
}

void layoutUniforms(ParsedProgram& program, Diagnostics& diagnostics)
{
    const auto align = [&program](uint32_t alignment) { program.uniformBytes = (program.uniformBytes + alignment - 1) / alignment * alignment; };
    for (const auto stage : {&program.vertex, &program.fragment})
    {
        for (const auto& uniform : stage->uniforms)
        {
            const Declaration* known = nullptr;
            for (const auto& member : program.uniforms)
                if (member.declaration.name == uniform.name)
                    known = &member.declaration;
            for (const auto& sampler : program.samplers)
                if (sampler.name == uniform.name)
                    known = &sampler;
            if (known)
            {
                if (!isSameType(*known, uniform))
                    diagnostics.error(stage->file, uniform.line, "'" + uniform.name + "' has another type in " + program.vertex.file);
                continue;
            }
            if (uniform.type->isSampler())
            {
                program.samplers.push_back(uniform);
                continue;
            }
            const bool isPadded = uniform.arraySize || uniform.type->columns > 1;
            align(isPadded || uniform.type->rows > 2 ? 16 : uniform.type->rows * 4);
            program.uniforms.push_back({uniform, program.uniformBytes});
            program.uniformBytes += isPadded ? 16 * uniform.type->columns * std::max(uniform.arraySize, 1u) : uniform.type->rows * 4;
        }
    }
    align(16);
}

/** Rows of four values. An upper bound: a driver may pack smaller values together. */
uint32_t countVectors(const std::vector<Declaration>& declarations)
{
    uint32_t count = 0;
    for (const auto& declaration : declarations)
        if (!declaration.type->isSampler())
            count += declaration.type->columns * std::max(declaration.arraySize, 1u);
    return count;
}

/** "for (int i = 0; i < 4; ++i)": start and limit have to be constant. */
void checkLoops(const ParsedStage& stage, Diagnostics& diagnostics)
{
    const auto& body = stage.body;
    std::set<std::string> constants;
    for (std::size_t i = 0; i + 2 < body.size(); ++i)
        if (body[i].is("const"))
            constants.insert(body[i + 2].text);
    for (std::size_t i = 0; i + 1 < body.size(); ++i)
    {
        if (body[i].is("while") || body[i].is("do"))
            diagnostics.warning(stage.file, body[i].line, "OpenGL ES 2.0 devices need not support this loop, use \"for\" with constant limits");
        if (!body[i].is("for") || !body[i + 1].is("("))
            continue;
        std::string counter;
        int part = 0, depth = 0;
        bool isConstant = true;
        for (std::size_t k = i + 2; k < body.size() && part < 2; ++k)
        {
            if (body[k].is(";"))
                ++part;
            depth += body[k].is("(") - body[k].is(")");
            if (depth < 0)
                break;
            if (body[k].kind != Token::Kind::IDENTIFIER || findType(body[k].text))
                continue;
            if (counter.empty())
                counter = body[k].text;
            else if (body[k].text != counter && !constants.count(body[k].text))
                isConstant = false;
        }
        if (!isConstant)
            diagnostics.warning(stage.file, body[i].line, "OpenGL ES 2.0 devices need not support a loop without constant limits");
    }
}

}

const TypeInfo* findType(std::string_view name)
{
    for (const auto& type : TYPES)
        if (name == type.name)
            return &type;
    return nullptr;
}

bool ParsedStage::uses(const std::string& name) const
{
    return std::any_of(body.begin(), body.end(), [&name](const Token& token) {
        return token.kind == Token::Kind::DIRECTIVE ? token.text.find(name) != std::string::npos : token.text == name;
    });
}

ParsedProgram parseProgram(const ShaderSource& vertex, const ShaderSource& fragment, const Macros& macros, Diagnostics& diagnostics)
{
    ParsedProgram program;
    program.vertex = StageParser(Stage::VERTEX, vertex, macros, diagnostics).run();
    program.fragment = StageParser(Stage::FRAGMENT, fragment, macros, diagnostics).run();
    if (diagnostics.hasErrors())
        return program;
    matchVaryings(program.vertex, program.fragment, diagnostics);
    layoutUniforms(program, diagnostics);
    return program;
}

void checkBaseLevel(const ParsedProgram& program, Diagnostics& diagnostics)
{
    // The smallest limits the OpenGL ES 2.0 specification allows.
    constexpr uint32_t MAX_VERTEX_UNIFORMS = 128, MAX_FRAGMENT_UNIFORMS = 16, MAX_VARYINGS = 8, MAX_ATTRIBUTES = 8, MAX_TEXTURES = 8;
    const auto limit = [&diagnostics](const std::string& file, const char* what, uint32_t count, uint32_t maximum) {
        if (count > maximum)
            diagnostics.warning(file, 0, "uses " + std::to_string(count) + " " + what + ", OpenGL ES 2.0 devices need not support more than " + std::to_string(maximum));
    };
    limit(program.vertex.file, "uniform vectors", countVectors(program.vertex.uniforms), MAX_VERTEX_UNIFORMS);
    limit(program.fragment.file, "uniform vectors", countVectors(program.fragment.uniforms), MAX_FRAGMENT_UNIFORMS);
    limit(program.vertex.file, "varying vectors", countVectors(program.vertex.varyings), MAX_VARYINGS);
    limit(program.vertex.file, "attributes", countVectors(program.vertex.attributes), MAX_ATTRIBUTES);
    limit(program.fragment.file, "textures", static_cast<uint32_t>(program.samplers.size()), MAX_TEXTURES);

    // highp itself is fine, it is the only precision that is the same with every backend. Without the check the shader does not compile on some devices.
    if (program.fragment.floatPrecision == "highp" && !program.fragment.checksForHighp)
        diagnostics.warning(program.fragment.file, 0, "asks for highp by default without checking GL_FRAGMENT_PRECISION_HIGH, but not every OpenGL ES 2.0 device has it in fragment shaders");
    for (const auto stage : {&program.vertex, &program.fragment})
    {
        checkLoops(*stage, diagnostics);
        for (const auto& token : stage->body)
            if (token.is("<<") || token.is(">>") || token.is("&") || token.is("|") || token.is("^") || token.is("~") || token.is("%"))
                diagnostics.error(stage->file, token.line, "OpenGL ES 2.0 has no operator '" + token.text + "'");
    }
}

}
