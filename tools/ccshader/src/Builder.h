#pragma once

#include "Discovery.h"
#include "ShaderPackage.h"

namespace ccshader {

/** Change it whenever the generated code changes, so old results and an old ccshader are not used again. */
constexpr const char* GENERATOR_VERSION = "3";

struct BuildOptions
{
    std::string platform; ///< See platformNames().
    std::filesystem::path cache; ///< Empty to build everything again.
};

struct BuildStatistics
{
    int built = 0, reused = 0, failed = 0;
};

const std::vector<std::string>& platformNames();

/** Builds one program. Used by the package and by tests. */
bool buildProgram(const std::string& name, const ShaderSource& vertex, const ShaderSource& fragment, const Macros& macros, const std::string& platform, PackagedProgram& program, Diagnostics& diagnostics);

/** Builds all programs on all cores. The result only depends on the input. */
Package buildPackage(const std::vector<Job>& jobs, const BuildOptions& options, BuildStatistics& statistics, Diagnostics& diagnostics);

/** Writes to another file first, so an interrupted build leaves no damaged one. Keeps the file if nothing changed. */
bool writeFile(const std::filesystem::path& path, const std::string& data);

}
