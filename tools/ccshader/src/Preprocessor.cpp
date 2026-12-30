#include "Preprocessor.h"

#include <cctype>
#include <cstdlib>

namespace ccshader {

namespace {

bool isNameStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool isNamePart(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

/** Splits into lines, joins those that end with a backslash and removes comments. */
std::vector<std::pair<int, std::string>> cleanLines(const std::string& source)
{
    std::vector<std::pair<int, std::string>> lines(1, {1, ""});
    int line = 1;
    bool inBlock = false, inLine = false;
    for (std::size_t i = 0; i < source.size(); ++i)
    {
        const char c = source[i];
        const char next = i + 1 < source.size() ? source[i + 1] : '\0';
        if (c == '\r')
            continue;
        if (c == '\\' && (next == '\n' || (next == '\r' && i + 2 < source.size() && source[i + 2] == '\n')))
        {
            i += next == '\n' ? 1 : 2;
            ++line;
            continue;
        }
        if (c == '\n')
        {
            ++line;
            inLine = false;
            lines.push_back({line, ""});
            continue;
        }
        if (inBlock)
        {
            if (c == '*' && next == '/')
            {
                inBlock = false;
                ++i;
                lines.back().second += ' ';
            }
            continue;
        }
        if (inLine)
            continue;
        if (c == '/' && next == '/')
            inLine = true;
        else if (c == '/' && next == '*')
        {
            inBlock = true;
            ++i;
        }
        else
            lines.back().second += c;
    }
    return lines;
}

Tokens tokenize(const std::string& text, int line)
{
    static const char* const LONG_SYMBOLS[] = {"<<=", ">>=", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "^^", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^="};
    Tokens tokens;
    std::string space;
    for (std::size_t i = 0; i < text.size();)
    {
        if (std::isspace(static_cast<unsigned char>(text[i])))
        {
            space += text[i++];
            continue;
        }
        Token token;
        token.line = line;
        token.space.swap(space);
        std::size_t end = i + 1;
        if (isNameStart(text[i]))
        {
            token.kind = Token::Kind::IDENTIFIER;
            while (end < text.size() && isNamePart(text[end]))
                ++end;
        }
        else if (std::isdigit(static_cast<unsigned char>(text[i])) || (text[i] == '.' && end < text.size() && std::isdigit(static_cast<unsigned char>(text[end]))))
        {
            token.kind = Token::Kind::NUMBER;
            while (end < text.size() && (isNamePart(text[end]) || text[end] == '.' || ((text[end] == '+' || text[end] == '-') && (text[end - 1] == 'e' || text[end - 1] == 'E'))))
                ++end;
        }
        else
        {
            for (const char* symbol : LONG_SYMBOLS)
            {
                const std::string candidate = symbol;
                if (text.compare(i, candidate.size(), candidate) == 0)
                {
                    end = i + candidate.size();
                    break;
                }
            }
        }
        token.text = text.substr(i, end - i);
        tokens.push_back(std::move(token));
        i = end;
    }
    return tokens;
}

/** C operator precedence, integers only. */
class ExpressionParser
{
public:
    ExpressionParser(const Tokens& tokens, const Macros& constants, std::vector<std::string>* unknown)
    : _tokens(tokens)
    , _constants(constants)
    , _unknown(unknown)
    {
    }

    bool parse(long long& value)
    {
        value = binary(0);
        return _ok && _next == _tokens.size() && !_tokens.empty();
    }

private:
    static int precedence(const std::string& symbol)
    {
        static const std::map<std::string, int> LEVELS = {{"||", 1}, {"&&", 2}, {"==", 3}, {"!=", 3}, {"<", 4}, {">", 4}, {"<=", 4}, {">=", 4}, {"+", 5}, {"-", 5}, {"*", 6}, {"/", 6}, {"%", 6}};
        const auto level = LEVELS.find(symbol);
        return level == LEVELS.end() ? 0 : level->second;
    }

    long long binary(int minimum)
    {
        long long left = unary();
        while (_ok && _next < _tokens.size())
        {
            const std::string symbol = _tokens[_next].text;
            const int level = precedence(symbol);
            if (!level || level <= minimum)
                break;
            ++_next;
            const long long right = binary(level);
            if ((symbol == "/" || symbol == "%") && right == 0)
                return fail();
            left = symbol == "||" ? (left || right) : symbol == "&&" ? (left && right) : symbol == "==" ? left == right : symbol == "!=" ? left != right
                : symbol == "<" ? left < right : symbol == ">" ? left > right : symbol == "<=" ? left <= right : symbol == ">=" ? left >= right
                : symbol == "+" ? left + right : symbol == "-" ? left - right : symbol == "*" ? left * right : symbol == "/" ? left / right : left % right;
        }
        return left;
    }

    long long unary()
    {
        if (_next >= _tokens.size())
            return fail();
        const Token token = _tokens[_next++];
        if (token.is("!"))
            return !unary();
        if (token.is("-"))
            return -unary();
        if (token.is("+"))
            return unary();
        if (token.is("("))
        {
            const long long value = binary(0);
            if (_next >= _tokens.size() || !_tokens[_next++].is(")"))
                return fail();
            return value;
        }
        if (token.kind == Token::Kind::NUMBER)
        {
            char* end = nullptr;
            const long long value = std::strtoll(token.text.c_str(), &end, 0);
            return *end ? fail() : value;
        }
        if (token.kind == Token::Kind::IDENTIFIER)
        {
            const auto constant = _constants.find(token.text);
            if (constant != _constants.end())
            {
                char* end = nullptr;
                const long long value = std::strtoll(constant->second.c_str(), &end, 0);
                return *end || constant->second.empty() ? fail() : value;
            }
            if (!_unknown)
                return fail();
            _unknown->push_back(token.text);
            return 0;
        }
        return fail();
    }

    long long fail()
    {
        _ok = false;
        return 0;
    }

    const Tokens& _tokens;
    const Macros& _constants;
    std::vector<std::string>* _unknown;
    std::size_t _next = 0;
    bool _ok = true;
};

class Preprocessor
{
public:
    Preprocessor(const std::string& file, const Macros& macros, Diagnostics& diagnostics)
    : _file(file)
    , _macros(macros)
    , _diagnostics(diagnostics)
    {
    }

    PreprocessedSource run(const std::string& source)
    {
        for (const auto& [line, text] : cleanLines(source))
        {
            auto tokens = tokenize(text, line);
            if (tokens.empty())
                continue;
            if (tokens[0].is("#"))
                directive(tokens, text);
            else if (isLive())
                expand(tokens, _result.tokens, {});
        }
        if (!_conditions.empty())
            _diagnostics.error(_file, _conditions.back().line, "this condition has no #endif");
        return std::move(_result);
    }

private:
    struct Condition
    {
        bool live, taken, parentLive, hasElse;
        int line;
    };

    bool isLive() const { return _conditions.empty() || _conditions.back().live; }

    void expand(const Tokens& tokens, Tokens& out, std::set<std::string> active)
    {
        for (const auto& token : tokens)
        {
            const auto macro = token.kind == Token::Kind::IDENTIFIER && !active.count(token.text) ? _macros.find(token.text) : _macros.end();
            if (macro == _macros.end())
            {
                out.push_back(token);
                continue;
            }
            auto replacement = tokenize(macro->second, token.line);
            if (!replacement.empty())
                replacement[0].space = token.space;
            auto inner = active;
            inner.insert(token.text);
            expand(replacement, out, inner);
        }
    }

    void rememberNames(const Tokens& condition)
    {
        for (const auto& token : condition)
            if (token.kind == Token::Kind::IDENTIFIER && !token.is("defined"))
                _result.conditionNames.insert(token.text);
    }

    bool evaluate(const Tokens& tokens, int line)
    {
        rememberNames(tokens);
        // "defined" is resolved before macros are replaced.
        Tokens resolved;
        for (std::size_t i = 0; i < tokens.size(); ++i)
        {
            if (!tokens[i].is("defined"))
            {
                resolved.push_back(tokens[i]);
                continue;
            }
            const bool bracket = i + 1 < tokens.size() && tokens[i + 1].is("(");
            const std::size_t name = i + (bracket ? 2 : 1);
            if (name >= tokens.size() || (bracket && (name + 1 >= tokens.size() || !tokens[name + 1].is(")"))))
            {
                _diagnostics.error(_file, line, "cannot read this condition");
                return false;
            }
            Token value;
            value.kind = Token::Kind::NUMBER;
            value.text = _macros.count(tokens[name].text) ? "1" : "0";
            resolved.push_back(value);
            i = name + (bracket ? 1 : 0);
        }
        Tokens expanded;
        expand(resolved, expanded, {});
        std::vector<std::string> unknown;
        long long value = 0;
        if (!ExpressionParser(expanded, {}, &unknown).parse(value))
            _diagnostics.error(_file, line, "cannot read this condition");
        for (const auto& name : unknown)
            _diagnostics.warning(_file, line, "'" + name + "' is not defined and counts as 0");
        return value != 0;
    }

    void directive(const Tokens& tokens, const std::string& text)
    {
        const int line = tokens[0].line;
        if (tokens.size() == 1)
            return;
        const std::string name = tokens[1].text;
        const Tokens rest(tokens.begin() + 2, tokens.end());

        if (name == "if" || name == "ifdef" || name == "ifndef")
        {
            const bool parent = isLive();
            bool value = false;
            if (rest.empty())
                _diagnostics.error(_file, line, "#" + name + " needs a condition");
            else if (parent && name == "if")
                value = evaluate(rest, line);
            else if (parent)
            {
                rememberNames(rest);
                value = (_macros.count(rest[0].text) != 0) == (name == "ifdef");
            }
            _conditions.push_back({parent && value, value, parent, false, line});
        }
        else if (name == "elif" || name == "else" || name == "endif")
        {
            if (_conditions.empty())
            {
                _diagnostics.error(_file, line, "#" + name + " without #if");
                return;
            }
            auto& condition = _conditions.back();
            if (name == "endif")
            {
                _conditions.pop_back();
                return;
            }
            if (condition.hasElse)
                _diagnostics.error(_file, line, "#" + name + " after #else");
            condition.live = condition.parentLive && !condition.taken && (name == "else" || evaluate(rest, line));
            condition.taken = condition.taken || condition.live;
            condition.hasElse = name == "else";
        }
        else if (!isLive())
        {
            return;
        }
        else if (name == "define")
        {
            if (rest.empty() || rest[0].kind != Token::Kind::IDENTIFIER)
            {
                _diagnostics.error(_file, line, "#define needs a name");
                return;
            }
            if (rest.size() > 1 && rest[1].is("(") && rest[1].space.empty())
            {
                // The driver replaces it. Everything else in the line is ready for that.
                Tokens expanded;
                expand(Tokens(rest.begin() + 1, rest.end()), expanded, {});
                Token whole;
                whole.kind = Token::Kind::DIRECTIVE;
                whole.line = line;
                whole.text = "#define " + rest[0].text;
                for (const auto& token : expanded)
                    whole.text += token.space + token.text;
                _result.tokens.push_back(std::move(whole));
                return;
            }
            std::string value;
            for (std::size_t i = 1; i < rest.size(); ++i)
                value += (i > 1 ? rest[i].space : "") + rest[i].text;
            _macros[rest[0].text] = value;
        }
        else if (name == "undef")
        {
            if (!rest.empty())
                _macros.erase(rest[0].text);
        }
        else if (name == "extension")
        {
            _result.extensions.push_back(text);
        }
        else if (name == "error")
        {
            _diagnostics.error(_file, line, text);
        }
        else if (name == "include")
        {
            _diagnostics.error(_file, line, "#include is not supported");
        }
        else if (name != "version" && name != "pragma" && name != "line")
        {
            _diagnostics.error(_file, line, "unknown directive #" + name);
        }
    }

    const std::string& _file;
    Macros _macros;
    Diagnostics& _diagnostics;
    PreprocessedSource _result;
    std::vector<Condition> _conditions;
};

}

PreprocessedSource preprocess(const std::string& file, const std::string& source, const Macros& macros, Diagnostics& diagnostics)
{
    return Preprocessor(file, macros, diagnostics).run(source);
}

bool evaluateConstant(const Tokens& tokens, const Macros& constants, long long& value)
{
    return ExpressionParser(tokens, constants, nullptr).parse(value);
}

}
