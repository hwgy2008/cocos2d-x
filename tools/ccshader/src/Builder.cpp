#include "Builder.h"

#include "GlslEmitter.h"
#include "Spirv.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <map>
#include <thread>

namespace fs = std::filesystem;

namespace ccshader {

namespace {

struct Platform
{
    const char* name;
    Macros macros; ///< What a compiler of this platform defines.
    GlslVersion version;
    enum class Output
    {
        GLSL,
        METAL,
        SPIRV
    } output;
};

const std::vector<Platform>& platforms()
{
    // Devices with OpenGL ES define GL_FRAGMENT_PRECISION_HIGH if their fragment shaders have highp. Vulkan always has it. Without the macro a
    // shader that checks it would get less precision there than with OpenGL ES on the same device, and other colors.
    // "android" does not define it, because its result has to work on devices without highp, too.
    static const std::vector<Platform> PLATFORMS = {
        {"windows", {}, GlslVersion::GLSL_330, Platform::Output::GLSL},
        {"windows-vulkan", {}, GlslVersion::GLSL_450_VULKAN, Platform::Output::SPIRV},
        {"linux", {}, GlslVersion::GLSL_330, Platform::Output::GLSL},
        {"android", {{"GL_ES", "1"}}, GlslVersion::ESSL_100, Platform::Output::GLSL},
        {"android-vulkan", {{"GL_ES", "1"}, {"GL_FRAGMENT_PRECISION_HIGH", "1"}}, GlslVersion::GLSL_450_VULKAN_MOBILE, Platform::Output::SPIRV},
        {"ios", {{"METAL", ""}}, GlslVersion::GLSL_450, Platform::Output::METAL},
        {"mac", {{"METAL", ""}}, GlslVersion::GLSL_450, Platform::Output::METAL}};
    return PLATFORMS;
}

const Platform& findPlatform(const std::string& name)
{
    return *std::find_if(platforms().begin(), platforms().end(), [&name](const Platform& platform) { return name == platform.name; });
}

void describe(const ParsedProgram& parsed, GlslVersion version, PackagedProgram& program)
{
    const auto isIn = [](const ParsedStage& stage, const Declaration& uniform) {
        return stage.uses(uniform.outputName) && std::any_of(stage.uniforms.begin(), stage.uniforms.end(), [&uniform](const Declaration& other) { return other.name == uniform.name; });
    };
    const auto describeUniform = [&](const Declaration& declaration, uint32_t offset) {
        PackagedUniform uniform;
        uniform.name = declaration.name;
        uniform.vertexName = isIn(parsed.vertex, declaration) ? vertexUniformName(parsed, declaration, version) : "";
        uniform.fragmentName = isIn(parsed.fragment, declaration) ? declaration.outputName : "";
        uniform.type = declaration.type->name;
        uniform.count = std::max(declaration.arraySize, 1u);
        uniform.isArray = declaration.arraySize != 0;
        uniform.offset = offset;
        return uniform;
    };
    program.uniformBytes = parsed.uniformBytes;
    for (const auto& member : parsed.uniforms)
        program.uniforms.push_back(describeUniform(member.declaration, member.offset));
    for (uint32_t slot = 0; slot < parsed.samplers.size(); ++slot)
        program.samplers.push_back(describeUniform(parsed.samplers[slot], slot));
    uint32_t location = 0;
    for (const auto& attribute : parsed.vertex.attributes)
    {
        program.attributes.push_back({attribute.name, attribute.outputName, attribute.type->name, location, parsed.vertex.uses(attribute.outputName)});
        location += attribute.type->columns * std::max(attribute.arraySize, 1u);
    }
}

std::string toBytes(const std::vector<uint32_t>& words)
{
    std::string bytes;
    bytes.reserve(words.size() * 4);
    for (const auto word : words)
        for (int i = 0; i < 4; ++i)
            bytes += static_cast<char>(word >> (8 * i));
    return bytes;
}

/** "#define" lines as the engine puts them in front of a source. */
std::string toText(const Macros& macros)
{
    std::string text;
    for (const auto& [name, value] : macros)
        text += "#define " + name + ' ' + value + '\n';
    return text;
}

/** One file per program. It contains the complete input, so a hit is compared and never a coincidence. */
class Cache
{
public:
    explicit Cache(const fs::path& folder)
    : _folder(folder)
    {
        std::error_code error;
        if (!_folder.empty())
            fs::create_directories(_folder, error);
    }

    bool load(const std::string& input, PackagedProgram& program, std::string& warnings) const
    {
        std::string data, problem;
        Package entry;
        if (_folder.empty() || !readFile(pathOf(input), data) || !deserialize(data, entry, problem) || entry.programs.size() != 2 || entry.platform != input)
            return false;
        warnings = entry.programs[1].name;
        program = std::move(entry.programs[0]);
        return true;
    }

    void save(const std::string& input, const PackagedProgram& program, const std::string& warnings) const
    {
        if (_folder.empty())
            return;
        Package entry;
        entry.platform = input;
        entry.programs.push_back(program);
        entry.programs.emplace_back().name = warnings;
        writeFile(pathOf(input), serialize(entry)); // Without it the next build only takes longer.
    }

private:
    fs::path pathOf(const std::string& input) const
    {
        uint64_t hash = 14695981039346656037ull;
        for (const char c : input)
            hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        char name[32];
        std::snprintf(name, sizeof(name), "%016llx.ccsl", static_cast<unsigned long long>(hash));
        return _folder / name;
    }

    fs::path _folder;
};

std::string inputOf(const Job& job, const std::string& platform, const std::string& vertex, const std::string& fragment)
{
    std::string input = std::string(GENERATOR_VERSION) + '\0' + platform + '\0' + job.name + '\0' + toUtf8(job.vertex.path) + '\0' + toUtf8(job.fragment.path) + '\0';
    for (const auto& [name, value] : job.macros)
        input += name + '=' + value + '\0';
    return input + vertex + '\0' + fragment;
}

std::string packWarnings(const Diagnostics& diagnostics)
{
    std::string text;
    for (const auto& item : diagnostics.list())
        text += item.file + '\n' + std::to_string(item.line) + '\n' + item.text + '\n';
    return text;
}

void unpackWarnings(const std::string& text, Diagnostics& diagnostics)
{
    std::vector<std::string> lines(1);
    for (const char c : text)
    {
        if (c == '\n')
            lines.emplace_back();
        else
            lines.back() += c;
    }
    for (std::size_t i = 0; i + 3 < lines.size() + 1 && i + 2 < lines.size(); i += 3)
        diagnostics.warning(lines[i], std::atoi(lines[i + 1].c_str()), lines[i + 2]);
}

}

const std::vector<std::string>& platformNames()
{
    static const std::vector<std::string> NAMES = [] {
        std::vector<std::string> names;
        for (const auto& platform : platforms())
            names.push_back(platform.name);
        return names;
    }();
    return NAMES;
}

bool buildProgram(const std::string& name, const ShaderSource& vertex, const ShaderSource& fragment, const Macros& macros, const std::string& platformName, PackagedProgram& program, Diagnostics& diagnostics)
{
    const Platform& platform = findPlatform(platformName);
    auto allMacros = platform.macros;
    allMacros.insert(macros.begin(), macros.end());
    const auto parsed = parseProgram(vertex, fragment, allMacros, diagnostics);
    if (diagnostics.hasErrors())
        return false;
    checkBaseLevel(parsed, diagnostics);
    SpirvProgram spirv;
    if (diagnostics.hasErrors() || !compileSpirv(parsed, platform.output == Platform::Output::SPIRV ? platform.version : GlslVersion::GLSL_450, spirv, diagnostics))
        return false;

    program = {};
    program.name = name;
    program.key = makeProgramKey(toText(macros) + vertex.text, toText(macros) + fragment.text);
    describe(parsed, platform.version, program);
    if (platform.output == Platform::Output::SPIRV)
    {
        program.vertex = toBytes(spirv.vertex);
        program.fragment = toBytes(spirv.fragment);
        program.dependsOnFlip = dependsOnFlip(parsed);
        return true;
    }
    if (platform.output == Platform::Output::METAL)
        return translateToMetal(parsed, spirv, program.vertex, program.fragment, diagnostics);
    for (const auto stage : {Stage::VERTEX, Stage::FRAGMENT})
    {
        auto generated = emitGlsl(parsed, stage, platform.version);
        checkGlsl(stage == Stage::VERTEX ? parsed.vertex : parsed.fragment, generated, platform.version, diagnostics);
        (stage == Stage::VERTEX ? program.vertex : program.fragment) = std::move(generated.text);
    }
    return !diagnostics.hasErrors();
}

Package buildPackage(const std::vector<Job>& jobs, const BuildOptions& options, BuildStatistics& statistics, Diagnostics& diagnostics)
{
    struct Result
    {
        PackagedProgram program;
        std::string source; ///< What the key of the program stands for.
        Diagnostics diagnostics;
        bool isBuilt = false, isReused = false;
    };
    const Cache cache(options.cache);
    std::vector<Result> results(jobs.size());
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t i; (i = next++) < jobs.size();)
        {
            const Job& job = jobs[i];
            Result& result = results[i];
            ShaderSource vertex{toUtf8(job.vertex.path), ""}, fragment{toUtf8(job.fragment.path), ""};
            bool isRead = true;
            for (const auto& [path, source] : {std::pair(&job.vertex, &vertex), std::pair(&job.fragment, &fragment)})
            {
                if (readSource(*path, source->text))
                    continue;
                result.diagnostics.error(source->file, 0, "cannot read this file");
                isRead = false;
            }
            if (!isRead)
                continue;
            const auto macros = toText(job.macros);
            result.source = normalizeSource(macros + vertex.text) + '\0' + normalizeSource(macros + fragment.text);
            const auto input = inputOf(job, options.platform, vertex.text, fragment.text);
            std::string warnings;
            if (cache.load(input, result.program, warnings))
            {
                unpackWarnings(warnings, result.diagnostics);
                result.isBuilt = result.isReused = true;
                continue;
            }
            result.isBuilt = buildProgram(job.name, vertex, fragment, job.macros, options.platform, result.program, result.diagnostics);
            if (result.isBuilt)
                cache.save(input, result.program, packWarnings(result.diagnostics));
        }
    };
    std::vector<std::thread> threads;
    const auto count = std::min<std::size_t>(std::max(std::thread::hardware_concurrency(), 1u), jobs.size());
    for (std::size_t i = 1; i < count; ++i)
        threads.emplace_back(work);
    work();
    for (auto& thread : threads)
        thread.join();

    Package package;
    package.platform = options.platform;
    std::map<ProgramKey, std::string> sources;
    for (auto& result : results)
    {
        if (result.isBuilt && sources.emplace(result.program.key, result.source).first->second != result.source)
        {
            // Never seen, but then the game would draw with the wrong shader.
            result.isBuilt = false;
            diagnostics.error(result.program.name, 0, "another program has the same key by accident; change anything in this shader");
        }
        for (const auto& item : result.diagnostics.list())
            diagnostics.add(item);
        ++(!result.isBuilt ? statistics.failed : result.isReused ? statistics.reused : statistics.built);
        if (result.isBuilt)
            package.programs.push_back(std::move(result.program));
    }
    return package;
}

bool writeFile(const fs::path& path, const std::string& data)
{
    std::string old;
    if (readFile(path, old) && old == data)
        return true;
    std::error_code error;
    if (path.has_parent_path())
        fs::create_directories(path.parent_path(), error);
    auto temporary = path;
    temporary += ".tmp" + std::to_string(std::hash<std::thread::id>()(std::this_thread::get_id()));
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!file.flush())
            return false;
    }
    fs::rename(temporary, path, error);
    if (!error)
        return true;
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return false;
}

}
