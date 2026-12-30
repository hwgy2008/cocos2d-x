#pragma once

#include "Shader.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace ccshader {

/** A shader: a whole file, or one that the engine keeps as a string in a C++ file. */
struct SourceFile
{
    std::filesystem::path path;
    std::string symbol; ///< The name of the string, empty for a whole file.
    std::string head;   ///< What CC_FRAGMENT_PRECISION puts in front of the string.

    bool operator==(const SourceFile&) const = default;
    bool operator<(const SourceFile& other) const { return path != other.path ? path < other.path : symbol < other.symbol; }
};

/** One program to build. */
struct Job
{
    std::string name; ///< "Shaders/tint.frag+USE_TINT", see programName().
    SourceFile vertex, fragment;
    Macros macros;
    std::string origin;     ///< The file that asks for this program, for messages.
    int originLine = 0;
    std::string fragmentName; ///< Path below the resource folder.
};

/**
 * How the game asks for a program: the fragment shader, "@" and the vertex shader if it is not the usual one,
 * then the macros in alphabetical order, each with "+" and "=value" unless the value is 1.
 */
std::string programName(const std::string& fragment, const std::string& vertex, const Macros& macros);

/** How many lights the 3D shaders of the engine support. The game chooses it in its configuration file. */
struct LightLimits
{
    int directional = 1, point = 1, spot = 1;
    bool operator==(const LightLimits&) const = default;
};

/** What CC_SHADER_PRECISION can be, see cocos/renderer/ccShaders.h. The first one is the default. */
const std::vector<std::string>& precisionNames();

/** The shaders of the engine, which are strings in C++ files. */
class EngineShaders
{
public:
    /**
     * Reads a list of programs, see cocos/renderer/shaders/programs.txt, and the files next to it.
     * @param precision What the engine is built with, one of precisionNames().
     */
    bool load(const std::filesystem::path& list, const std::string& precision, Diagnostics& diagnostics);
    /** nullptr if there is none with this name. */
    const SourceFile* find(const std::string& symbol) const;
    const SourceFile& spriteVertex() const { return *find("positionTextureColor_vert"); }
    /** All programs of the engine, or only those that depend on the number of lights. */
    std::vector<Job> jobs(const LightLimits& lights, bool onlyLit) const;

private:
    struct Program
    {
        std::string vertex, fragment;
        Macros macros;
        bool isLit = false;
        int line = 0;
    };
    std::filesystem::path _list;
    std::map<std::string, SourceFile> _shaders;
    std::vector<Program> _programs;
};

/** What the .plist files below the folders set. The numbers of the engine if there are none. */
LightLimits findLightLimits(const std::vector<std::filesystem::path>& folders, Diagnostics& diagnostics);

/**
 * Finds all programs below the resource folders. The usual vertex shader of a.frag is a.vert, or the one of sprites.
 *
 *   // @vertex b.vert | c.vert       other vertex shaders; the first becomes the usual one. The name of a string of the
 *                                    engine works too, for example position_vert
 *   // @variants A | B=2 | A, B=2    also build these combinations of macros
 *
 * Files that end with .material are read as well, so what they use needs no comment.
 */
std::vector<Job> findJobs(const std::vector<std::filesystem::path>& folders, const EngineShaders& engine, Diagnostics& diagnostics);

/** Returns false if the file cannot be read. */
bool readFile(const std::filesystem::path& path, std::string& text);
/** Lines keep their number, also for a string in a C++ file. */
bool readSource(const SourceFile& source, std::string& text);
std::string toUtf8(const std::filesystem::path& path);

}
