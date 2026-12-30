#pragma once

#include "Diagnostics.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace ccshader {

using Macros = std::map<std::string, std::string>;

struct Token
{
    enum class Kind
    {
        IDENTIFIER,
        NUMBER,
        SYMBOL,
        DIRECTIVE ///< A whole line that is passed on, for example a macro with parameters.
    };
    Kind kind = Kind::SYMBOL;
    std::string text;
    std::string space; ///< White space between this token and the one before it on the same line.
    int line = 0;

    bool is(const char* other) const { return text == other; }
};
using Tokens = std::vector<Token>;

struct PreprocessedSource
{
    Tokens tokens;
    std::vector<std::string> extensions; ///< "#extension" lines, only meaningful for OpenGL ES 2.0.
    std::set<std::string> conditionNames; ///< Every name in a condition that was evaluated, whether it is defined or not.
};

/** Resolves conditions and macros without parameters. Tokens keep their line, so later messages point to the file. */
PreprocessedSource preprocess(const std::string& file, const std::string& source, const Macros& macros, Diagnostics& diagnostics);

/** Value of a constant integer expression. Names are looked up in `constants`. Returns false if it is not constant. */
bool evaluateConstant(const Tokens& tokens, const Macros& constants, long long& value);

}
