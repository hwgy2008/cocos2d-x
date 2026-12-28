#pragma once

#include <string>
#include <vector>

namespace ccshader {

/** A message about a place in a shader file. Printed as "file:line: error: text", which editors and CI recognize. */
struct Diagnostic
{
    enum class Severity
    {
        WARNING,
        ERROR_
    };
    Severity severity = Severity::ERROR_;
    std::string file;
    int line = 0; ///< 0 if the message is about the whole file.
    std::string text;

    bool operator==(const Diagnostic&) const = default;
};

class Diagnostics
{
public:
    void error(const std::string& file, int line, std::string text) { add({Diagnostic::Severity::ERROR_, file, line, std::move(text)}); }
    void warning(const std::string& file, int line, std::string text) { add({Diagnostic::Severity::WARNING, file, line, std::move(text)}); }
    bool hasErrors() const { return _errorCount > 0; }
    const std::vector<Diagnostic>& list() const { return _list; }

    void add(Diagnostic diagnostic)
    {
        // Two targets or two variants find the same mistake.
        for (const auto& known : _list)
            if (known == diagnostic)
                return;
        _errorCount += diagnostic.severity == Diagnostic::Severity::ERROR_;
        _list.push_back(std::move(diagnostic));
    }

private:
    std::vector<Diagnostic> _list;
    int _errorCount = 0;
};

}
