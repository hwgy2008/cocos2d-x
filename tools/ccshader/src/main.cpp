#include "Builder.h"

#include <algorithm>
#include <cstdio>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace fs = std::filesystem;
using namespace ccshader;

namespace {

const char* const USAGE =
    "ccshader turns the shaders of a game into one file per platform. The build of the game runs it.\n"
    "\n"
    "  ccshader build --platform <name> --engine <programs.txt> --out <file> [--precision <name>] [--cache <folder>] [<resource folder>...]\n"
    "                                  without a resource folder it builds the programs of the engine\n"
    "                                  a file named .inl becomes bytes for a C++ array\n"
    "                                  the precision is what the engine is built with, see cocos/renderer/ccShaders.h\n"
    "  ccshader list <file>            what a package contains\n"
    "  ccshader show <file> <program>  the generated text of a program\n"
    "\n"
    "  ccshader --version              changes whenever the result can change\n"
    "\n"
    "platforms: windows windows-vulkan linux android android-vulkan ios mac\n"
    "precisions: highp mediump; highp if there is none\n"
    "result: 0 done, 1 a shader is wrong, 2 the command is wrong\n";

fs::path toPath(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

int fail(const std::string& text)
{
    std::fprintf(stderr, "ccshader: error: %s\n", text.c_str());
    return 2;
}

/** Bytes as C++ source, to be included between the braces of an array. */
std::string toCode(const std::string& data)
{
    std::string code;
    code.reserve(data.size() * 4);
    for (std::size_t i = 0; i < data.size(); ++i)
        code += std::to_string(static_cast<unsigned char>(data[i])) + (i % 32 == 31 ? ",\n" : ",");
    return code + "\n";
}

/** Builds the programs below resource folders, or those of the engine if there are no folders. */
int build(const std::vector<std::string>& arguments)
{
    BuildOptions options;
    std::string precision = precisionNames().front();
    fs::path list, output;
    std::vector<fs::path> folders;
    for (std::size_t i = 0; i < arguments.size(); ++i)
    {
        const auto& argument = arguments[i];
        if (argument.compare(0, 2, "--") != 0)
        {
            folders.push_back(fs::absolute(toPath(argument)).lexically_normal());
            continue;
        }
        if (++i == arguments.size())
            return fail(argument + " needs a value");
        if (argument == "--platform")
            options.platform = arguments[i];
        else if (argument == "--engine")
            list = fs::absolute(toPath(arguments[i])).lexically_normal();
        else if (argument == "--out")
            output = toPath(arguments[i]);
        else if (argument == "--precision")
            precision = arguments[i];
        else if (argument == "--cache")
            options.cache = toPath(arguments[i]);
        else
            return fail("unknown option " + argument);
    }
    if (std::find(platformNames().begin(), platformNames().end(), options.platform) == platformNames().end())
        return fail("unknown platform '" + options.platform + "'");
    if (std::find(precisionNames().begin(), precisionNames().end(), precision) == precisionNames().end())
        return fail("unknown precision '" + precision + "'");
    if (output.empty() || list.empty())
        return fail("--out and --engine are needed");

    Diagnostics diagnostics;
    BuildStatistics statistics;
    EngineShaders engine;
    std::vector<Job> jobs;
    if (engine.load(list, precision, diagnostics))
    {
        jobs = folders.empty() ? engine.jobs({}, false) : findJobs(folders, engine, diagnostics);
        // The engine contains its programs for the usual number of lights only.
        const auto lights = findLightLimits(folders, diagnostics);
        if (!(lights == LightLimits()))
            for (auto& job : engine.jobs(lights, true))
                jobs.push_back(std::move(job));
        std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.name < b.name; });
    }
    const auto package = buildPackage(jobs, options, statistics, diagnostics);
    for (const auto& item : diagnostics.list())
    {
        const auto place = item.line ? item.file + ':' + std::to_string(item.line) : item.file;
        std::fprintf(stderr, "%s: %s: %s\n", place.c_str(), item.severity == Diagnostic::Severity::ERROR_ ? "error" : "warning", item.text.c_str());
    }
    std::printf("ccshader: %s: %d built, %d unchanged, %d failed\n", options.platform.c_str(), statistics.built, statistics.reused, statistics.failed);
    if (diagnostics.hasErrors())
        return 1; // The old package stays, but the build stops.
    const auto data = serialize(package);
    return writeFile(output, output.extension() == ".inl" ? toCode(data) : data) ? 0 : fail("cannot write " + toUtf8(output));
}

int inspect(const std::vector<std::string>& arguments, bool showText)
{
    if (arguments.size() != (showText ? 2u : 1u))
        return fail("wrong number of arguments");
    std::string data, problem;
    Package package;
    if (!readFile(toPath(arguments[0]), data))
        return fail("cannot read " + arguments[0]);
    if (!deserialize(data, package, problem))
        return fail(arguments[0] + ": " + problem);
    for (const auto& program : package.programs)
    {
        if (!showText)
            std::printf("%s\n", program.name.c_str());
        else if (program.name == arguments[1])
        {
            std::printf("---- vertex\n%s---- fragment\n%s", program.vertex.c_str(), program.fragment.c_str());
            return 0;
        }
    }
    return showText ? fail("no program '" + arguments[1] + "'") : 0;
}

int run(const std::vector<std::string>& arguments)
{
    if (arguments.empty() || arguments[0] == "--help")
    {
        std::printf("%s", USAGE);
        return arguments.empty() ? 2 : 0;
    }
    if (arguments[0] == "--version")
    {
        std::printf("%s.%u\n", GENERATOR_VERSION, PACKAGE_VERSION);
        return 0;
    }
    const std::vector<std::string> rest(arguments.begin() + 1, arguments.end());
    if (arguments[0] == "build")
        return build(rest);
    if (arguments[0] == "list" || arguments[0] == "show")
        return inspect(rest, arguments[0] == "show");
    return fail("unknown command '" + arguments[0] + "', see ccshader --help");
}

}

#ifdef _WIN32
int wmain(int count, wchar_t** values)
{
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> arguments;
    for (int i = 1; i < count; ++i)
        arguments.push_back(toUtf8(fs::path(values[i])));
    for (auto& argument : arguments)
        std::replace(argument.begin(), argument.end(), '\\', '/');
    return run(arguments);
}
#else
int main(int count, char** values)
{
    return run(std::vector<std::string>(values + 1, values + count));
}
#endif
