#include "Discovery.h"
#include "ShaderPrecision.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace ccshader {

namespace {

/** What follows the name of a shader in the C++ files of the engine. */
const std::string OPENING = " = R\"(", OPENING_WITH_PRECISION = " = CC_FRAGMENT_PRECISION R\"(";

std::string trim(const std::string& text)
{
    const auto begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

/** Without empty parts. */
std::vector<std::string> split(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    std::istringstream stream(text);
    for (std::string part; std::getline(stream, part, separator);)
        if (!trim(part).empty())
            parts.push_back(trim(part));
    return parts;
}

struct Annotation
{
    std::string value;
    int line = 0;
};

/** The rest of a "// @name" comment. */
std::vector<Annotation> findAnnotations(const std::string& source, const std::string& name)
{
    std::vector<Annotation> found;
    std::istringstream stream(source);
    int number = 0;
    for (std::string line; std::getline(stream, line);)
    {
        ++number;
        const auto text = trim(line);
        if (text.compare(0, 2, "//") != 0)
            continue;
        const auto comment = trim(text.substr(2));
        if (comment.compare(0, name.size() + 1, "@" + name) == 0 && (comment.size() == name.size() + 1 || comment[name.size() + 1] == ' ' || comment[name.size() + 1] == '\t'))
            found.push_back({trim(comment.substr(name.size() + 1)), number});
    }
    return found;
}

class Finder
{
public:
    Finder(const std::vector<fs::path>& folders, const EngineShaders& engine, Diagnostics& diagnostics)
    : _folders(folders)
    , _engine(engine)
    , _diagnostics(diagnostics)
    {
    }

    std::vector<Job> run()
    {
        std::vector<fs::path> fragments, materials;
        for (const auto& folder : _folders)
        {
            std::error_code error;
            for (fs::recursive_directory_iterator file(folder, error), end; !error && file != end; file.increment(error))
            {
                const auto extension = file->path().extension();
                if (extension == ".frag" || extension == ".fsh")
                    fragments.push_back(file->path());
                else if (extension == ".material")
                    materials.push_back(file->path());
            }
            if (error)
                _diagnostics.error(toUtf8(folder), 0, "cannot read this folder: " + error.message());
        }
        for (const auto& fragment : fragments)
            addFragment(fragment);
        for (const auto& material : materials)
            addMaterial(material);

        std::vector<Job> jobs;
        for (auto& [name, job] : _jobs)
            jobs.push_back(std::move(job));
        return jobs;
    }

private:
    std::string nameOf(const SourceFile& source) const
    {
        if (!source.symbol.empty())
            return source.symbol;
        const auto& path = source.path;
        for (const auto& folder : _folders)
        {
            const auto relative = path.lexically_relative(folder);
            if (!relative.empty() && *relative.begin() != "..")
                return toUtf8(relative);
        }
        return toUtf8(path.filename());
    }

    void add(const SourceFile& vertex, const fs::path& fragment, const Macros& macros, const std::string& origin, int line)
    {
        const bool isUsual = vertex == usualVertex(fragment);
        Job job;
        job.fragment = {fragment, ""};
        job.fragmentName = nameOf(job.fragment);
        job.name = programName(job.fragmentName, isUsual ? "" : nameOf(vertex), macros);
        job.vertex = vertex;
        job.macros = macros;
        job.origin = origin;
        job.originLine = line;
        _jobs.emplace(job.name, job);
    }

    SourceFile usualVertex(const fs::path& fragment)
    {
        const auto known = _usualVertices.find(fragment);
        return known == _usualVertices.end() ? SourceFile() : known->second;
    }

    bool parseMacros(const std::string& text, const std::string& file, int line, Macros& macros)
    {
        for (const auto& item : split(text, ','))
        {
            const auto equal = item.find('=');
            const auto name = trim(item.substr(0, equal));
            if (name.empty() || name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789") != std::string::npos)
            {
                _diagnostics.error(file, line, "'" + item + "' is not a macro; separate macros with ',' and variants with '|'");
                return false;
            }
            macros[name] = equal == std::string::npos ? "1" : trim(item.substr(equal + 1));
        }
        return true;
    }

    void addFragment(const fs::path& fragment)
    {
        const auto file = toUtf8(fragment);
        std::string source;
        if (!readFile(fragment, source))
            return _diagnostics.error(file, 0, "cannot read this file");

        std::vector<std::pair<SourceFile, int>> vertices;
        for (const auto& annotation : findAnnotations(source, "vertex"))
        {
            for (const auto& name : split(annotation.value, '|'))
            {
                const auto path = resolve(name, fragment);
                if (!path.empty())
                    vertices.push_back({SourceFile{path, ""}, annotation.line});
                else if (const auto known = _engine.find(name))
                    vertices.push_back({*known, annotation.line});
                else
                    _diagnostics.error(file, annotation.line, "the vertex shader '" + name + "' does not exist");
            }
        }
        if (vertices.empty())
        {
            SourceFile vertex = _engine.spriteVertex();
            for (const char* extension : {".vert", ".vsh"})
            {
                auto path = fragment;
                path.replace_extension(extension);
                if (fs::exists(path))
                    vertex = {path, ""};
            }
            vertices.push_back({vertex, 0});
        }
        _usualVertices[fragment] = vertices[0].first;

        std::vector<std::pair<Macros, int>> variants(1);
        for (const auto& annotation : findAnnotations(source, "variants"))
        {
            for (const auto& variant : split(annotation.value, '|'))
            {
                Macros macros;
                if (parseMacros(variant, file, annotation.line, macros))
                    variants.push_back({macros, annotation.line});
            }
        }
        for (const auto& [vertex, line] : vertices)
            for (const auto& [macros, variantLine] : variants)
                add(vertex, fragment, macros, file, variantLine ? variantLine : line);
    }

    /** A path next to the file that names it, or below one of the resource folders. */
    fs::path resolve(const std::string& name, const fs::path& from) const
    {
        const fs::path relative(std::u8string(name.begin(), name.end()));
        auto candidates = std::vector<fs::path>(1, from.parent_path() / relative);
        for (const auto& folder : _folders)
            candidates.push_back(folder / relative);
        for (const auto& candidate : candidates)
            if (fs::is_regular_file(candidate))
                return candidate.lexically_normal();
        return {};
    }

    /** Only "shader" blocks matter: vertexShader, fragmentShader and "defines = A 1;B 2". */
    void addMaterial(const fs::path& material)
    {
        const auto file = toUtf8(material);
        std::string source;
        if (!readFile(material, source))
            return _diagnostics.error(file, 0, "cannot read this file");

        struct Block
        {
            std::map<std::string, std::string> values;
            int line = 0;
        };
        std::vector<Block> blocks(1);
        std::istringstream stream(source);
        int number = 0;
        for (std::string line; std::getline(stream, line);)
        {
            ++number;
            const auto text = trim(line.substr(0, line.find("//")));
            const auto equal = text.find('=');
            if (equal != std::string::npos)
                blocks.back().values[trim(text.substr(0, equal))] = trim(text.substr(equal + 1));
            for (const char c : text)
            {
                if (c == '{')
                {
                    blocks.push_back({{}, number});
                }
                else if (c == '}' && blocks.size() > 1)
                {
                    addMaterialBlock(blocks.back().values, material, file, blocks.back().line);
                    blocks.pop_back();
                }
            }
        }
    }

    void addMaterialBlock(const std::map<std::string, std::string>& values, const fs::path& material, const std::string& file, int line)
    {
        const auto vertex = values.find("vertexShader"), fragment = values.find("fragmentShader"), defines = values.find("defines");
        if (vertex == values.end() || fragment == values.end())
            return;
        const auto vertexPath = resolve(vertex->second, material), fragmentPath = resolve(fragment->second, material);
        for (const auto& [name, path] : {std::pair(vertex->second, vertexPath), std::pair(fragment->second, fragmentPath)})
            if (path.empty())
                _diagnostics.error(file, line, "the shader '" + name + "' does not exist");
        if (vertexPath.empty() || fragmentPath.empty())
            return;
        Macros macros;
        if (defines != values.end())
        {
            for (const auto& define : split(defines->second, ';'))
            {
                const auto space = define.find_first_of(" \t");
                macros[define.substr(0, space)] = space == std::string::npos ? "" : trim(define.substr(space));
            }
        }
        add({vertexPath, ""}, fragmentPath, macros, file, line);
    }

    const std::vector<fs::path>& _folders;
    const EngineShaders& _engine;
    Diagnostics& _diagnostics;
    std::map<fs::path, SourceFile> _usualVertices;
    std::map<std::string, Job> _jobs; ///< By name, so the result does not depend on the order of files.
};

}

std::string programName(const std::string& fragment, const std::string& vertex, const Macros& macros)
{
    std::string name = fragment;
    if (!vertex.empty())
        name += '@' + vertex;
    for (const auto& [macro, value] : macros)
        name += '+' + macro + (value == "1" ? "" : '=' + value);
    return name;
}

std::vector<Job> findJobs(const std::vector<fs::path>& folders, const EngineShaders& engine, Diagnostics& diagnostics)
{
    return Finder(folders, engine, diagnostics).run();
}

const std::vector<std::string>& precisionNames()
{
    static const std::vector<std::string> NAMES = {"highp", "mediump"};
    return NAMES;
}

bool EngineShaders::load(const fs::path& list, const std::string& precision, Diagnostics& diagnostics)
{
    _list = list;
    const auto file = toUtf8(list);
    std::string text;
    if (!readFile(list, text))
    {
        diagnostics.error(file, 0, "cannot read this file");
        return false;
    }

    // "const char* name = R"(" anywhere in the files next to the list, or the same with CC_FRAGMENT_PRECISION in front of the text.
    const std::pair<std::string, std::string> OPENINGS[] = {{OPENING, ""},
        {OPENING_WITH_PRECISION, precision == "mediump" ? CC_PRECISION_STATEMENT("mediump") : CC_PRECISION_STATEMENT("highp")}};
    std::error_code error;
    for (fs::directory_iterator entry(list.parent_path(), error), end; !error && entry != end; entry.increment(error))
    {
        std::string code;
        if (!entry->is_regular_file() || entry->path() == list || !readFile(entry->path(), code))
            continue;
        for (const auto& [opening, head] : OPENINGS)
            for (auto at = code.find(opening); at != std::string::npos; at = code.find(opening, at + 1))
            {
                const auto begin = code.find_last_of(" *", at - 1) + 1;
                _shaders[code.substr(begin, at - begin)] = {entry->path(), code.substr(begin, at - begin), head};
            }
    }

    std::istringstream stream(text);
    int number = 0;
    for (std::string line; std::getline(stream, line);)
    {
        ++number;
        const auto words = split(line.substr(0, line.find('#')), ' ');
        if (words.empty())
            continue;
        Program program;
        program.line = number;
        for (std::size_t i = 0; i < words.size(); ++i)
        {
            if (i < 2)
            {
                (i == 0 ? program.vertex : program.fragment) = words[i];
                if (!find(words[i]))
                    diagnostics.error(file, number, "no file next to this one contains the shader '" + words[i] + "'");
            }
            else if (words[i] == "LIGHTS")
            {
                program.isLit = true;
            }
            else
            {
                const auto equal = words[i].find('=');
                program.macros[words[i].substr(0, equal)] = equal == std::string::npos ? "1" : words[i].substr(equal + 1);
            }
        }
        if (words.size() < 2)
            diagnostics.error(file, number, "a program needs a vertex and a fragment shader");
        _programs.push_back(program);
    }
    if (!find("positionTextureColor_vert"))
        diagnostics.error(file, 0, "the vertex shader of sprites is missing");
    return !diagnostics.hasErrors();
}

const SourceFile* EngineShaders::find(const std::string& symbol) const
{
    const auto found = _shaders.find(symbol);
    return found == _shaders.end() ? nullptr : &found->second;
}

std::vector<Job> EngineShaders::jobs(const LightLimits& lights, bool onlyLit) const
{
    std::vector<Job> jobs;
    for (const auto& program : _programs)
    {
        if (onlyLit && !program.isLit)
            continue;
        Job job;
        job.macros = program.macros;
        if (program.isLit)
        {
            job.macros["MAX_DIRECTIONAL_LIGHT_NUM"] = std::to_string(lights.directional);
            job.macros["MAX_POINT_LIGHT_NUM"] = std::to_string(lights.point);
            job.macros["MAX_SPOT_LIGHT_NUM"] = std::to_string(lights.spot);
        }
        job.vertex = *find(program.vertex);
        job.fragment = *find(program.fragment);
        job.fragmentName = program.fragment;
        job.name = programName(program.fragment, program.vertex, job.macros);
        job.origin = toUtf8(_list);
        job.originLine = program.line;
        jobs.push_back(std::move(job));
    }
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.name < b.name; });
    return jobs;
}

LightLimits findLightLimits(const std::vector<fs::path>& folders, Diagnostics& diagnostics)
{
    LightLimits result;
    const std::pair<const char*, int LightLimits::*> KEYS[] = {
        {"cocos2d.x.3d.max_dir_light_in_shader", &LightLimits::directional},
        {"cocos2d.x.3d.max_point_light_in_shader", &LightLimits::point},
        {"cocos2d.x.3d.max_spot_light_in_shader", &LightLimits::spot}};
    std::string origin;
    for (const auto& folder : folders)
    {
        std::error_code error;
        for (fs::recursive_directory_iterator file(folder, error), end; !error && file != end; file.increment(error))
        {
            std::string text;
            if (file->path().extension() != ".plist" || !readFile(file->path(), text) || text.find("cocos2d.x.3d.max_") == std::string::npos)
                continue;
            LightLimits limits;
            for (const auto& [key, member] : KEYS)
            {
                const auto at = text.find(key);
                const auto value = at == std::string::npos ? at : text.find("<integer>", at);
                if (value != std::string::npos)
                    limits.*member = std::atoi(text.c_str() + value + 9);
            }
            if (!origin.empty() && !(limits == result))
                diagnostics.warning(toUtf8(file->path()), 0, "sets other numbers of lights than " + origin + ", which are ignored");
            if (!origin.empty())
                continue;
            origin = toUtf8(file->path());
            result = limits;
        }
    }
    return result;
}

bool readFile(const fs::path& path, std::string& text)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    text.assign(std::istreambuf_iterator<char>(file), {});
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
        text.erase(0, 3);
    return !file.bad();
}

bool readSource(const SourceFile& source, std::string& text)
{
    if (!readFile(source.path, text))
        return false;
    if (source.symbol.empty())
        return true;
    const auto opening = source.symbol + (source.head.empty() ? OPENING : OPENING_WITH_PRECISION);
    const auto begin = text.find(opening);
    const auto end = begin == std::string::npos ? begin : text.find(")\"", begin);
    if (end == std::string::npos)
        return false;
    // The head takes the place of lines above the string. These files start with a license, so there are enough of them.
    const auto lines = std::count(text.begin(), text.begin() + begin, '\n'), headLines = std::count(source.head.begin(), source.head.end(), '\n');
    text = std::string(std::max<std::ptrdiff_t>(lines - headLines, 0), '\n') + source.head + text.substr(begin + opening.size(), end - begin - opening.size());
    return true;
}

std::string toUtf8(const fs::path& path)
{
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

}
