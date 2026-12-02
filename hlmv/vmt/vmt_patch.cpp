#include "vmt_patch.h"

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "tier1_v2/string_utils.hpp"

namespace
{
using vstd::iequals;

struct Token
{
    enum Kind { Text, Open, Close } kind;
    size_t begin, end; // source span, quotes included
    std::string text;
};

bool IsSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// UTF-8 byte order mark (U+FEFF), skipped like whitespace.
bool IsBom(std::string_view s, size_t i) { return s.substr(i, 3) == "\xEF\xBB\xBF"; }

// KeyValues' tokens: quoted or bare strings, braces; whitespace and // comments separate them.
std::vector<Token> Tokenize(std::string_view s)
{
    std::vector<Token> tokens;
    for (size_t i = 0; i < s.size();)
    {
        const char c = s[i];
        if (IsSpace(c))
            ++i;
        else if (IsBom(s, i))
            i += 3;
        else if (c == '/' && i + 1 < s.size() && s[i + 1] == '/')
            while (i < s.size() && s[i] != '\n')
                ++i;
        else if (c == '{' || c == '}')
        {
            tokens.push_back({c == '{' ? Token::Open : Token::Close, i, i + 1, {}});
            ++i;
        }
        else if (c == '"')
        {
            const auto end = s.find('"', i + 1);
            if (end == std::string_view::npos)
                throw std::runtime_error("unterminated quoted string in VMT");
            tokens.push_back({Token::Text, i, end + 1, std::string(s.substr(i + 1, end - i - 1))});
            i = end + 1;
        }
        else
        {
            size_t end = i;
            while (end < s.size() && !IsSpace(s[end]) && s[end] != '"' && s[end] != '{' && s[end] != '}')
                ++end;
            tokens.push_back({Token::Text, i, end, std::string(s.substr(i, end - i))});
            i = end;
        }
    }
    return tokens;
}

struct Pair
{
    std::string key;
    size_t keyBegin, valueBegin, valueEnd;
};

struct Block
{
    std::string name;
    std::vector<Pair> pairs;
    std::vector<Block> blocks;
    size_t close = 0; // offset of '}'
};

void ParseBlock(const std::vector<Token> &tokens, size_t &i, Block &block)
{
    while (i < tokens.size())
    {
        const auto &name = tokens[i++];
        if (name.kind == Token::Close)
        {
            block.close = name.begin;
            return;
        }
        if (name.kind != Token::Text || i == tokens.size())
            break;
        const auto &next = tokens[i++];
        if (next.kind == Token::Open)
        {
            auto &child = block.blocks.emplace_back();
            child.name = name.text;
            ParseBlock(tokens, i, child);
        }
        else if (next.kind == Token::Text)
            block.pairs.push_back({name.text, name.begin, next.begin, next.end});
        else
            break;
    }
    throw std::runtime_error("unbalanced braces in VMT");
}

Block *Child(Block &block, std::string_view name)
{
    const auto it = std::ranges::find_if(block.blocks, [&](const Block &b) { return iequals(b.name, name); });
    return it == block.blocks.end() ? nullptr : &*it;
}

const Pair *First(const Block *block, std::string_view key)
{
    if (!block)
        return nullptr;
    const auto it = std::ranges::find_if(block->pairs, [&](const Pair &p) { return iequals(p.key, key); });
    return it == block->pairs.end() ? nullptr : &*it;
}

std::string Quote(std::string_view text)
{
    if (text.find_first_of("\"\r\n") != std::string_view::npos)
        throw std::runtime_error("VMT values cannot contain quotes or line breaks: " + std::string(text));
    return '"' + std::string(text) + '"';
}

size_t LineStart(std::string_view s, size_t at) { return at == 0 ? 0 : s.rfind('\n', at - 1) + 1; } // npos + 1 == 0

bool OnlySpace(std::string_view s, size_t begin, size_t end)
{
    for (size_t i = begin; i < end; ++i)
        if (IsBom(s, i))
            i += 2;
        else if (!IsSpace(s[i]))
            return false;
    return true;
}

// Nothing but blanks, or a // comment: what may follow a parameter on a line the edit removes whole.
bool OnlyComment(std::string_view rest)
{
    const auto first = rest.find_first_not_of(" \t\n\v\f\r");
    return first == std::string_view::npos || rest.substr(first, 2) == "//";
}
} // namespace

std::string PatchVmtText(std::string_view text, const MaterialEdits &edits)
{
    const auto tokens = Tokenize(text);
    if (tokens.size() < 2 || tokens[0].kind != Token::Text || tokens[1].kind != Token::Open)
        throw std::runtime_error("VMT does not start with a shader block");
    Block root;
    root.name = tokens[0].text;
    size_t next = 2;
    ParseBlock(tokens, next, root);

    for (const auto &[key, value] : edits)
        if (key.empty() || std::ranges::any_of(key, [](char c) { return IsSpace(c) || c == '"' || c == '{' || c == '}'; }))
            throw std::runtime_error("invalid VMT parameter name: " + key);

    const bool patch = iequals(root.name, "patch");
    Block *fallback = nullptr, *insert = nullptr, *replace = nullptr;
    if (patch)
    {
        insert = Child(root, "insert");
        replace = Child(root, "replace");
    }
    else
        for (const std::string_view condition : kVmtFallbackConditions)
            if ((fallback = Child(root, condition)) || (fallback = Child(root, root.name + '_' + std::string(condition))))
                break;
    // Where each parameter lives, in the order the material system reads them (later wins).
    const std::vector<Block *> sources = patch ? std::vector<Block *>{insert, replace} : std::vector<Block *>{&root, fallback};

    struct Change
    {
        size_t begin, end;
        std::string text;
    };
    std::vector<Change> changes;
    std::vector<std::string> added;
    for (const auto &[key, value] : edits)
    {
        if (!value)
        {
            for (Block *block : sources)
                if (block)
                    for (const auto &pair : block->pairs)
                        if (iequals(pair.key, key))
                        {
                            // Whole line when the pair has it to itself (a trailing comment goes too).
                            const auto start = LineStart(text, pair.keyBegin);
                            auto end = text.find('\n', pair.valueEnd);
                            end = end == std::string_view::npos ? text.size() : end + 1;
                            if (OnlySpace(text, start, pair.keyBegin) && OnlyComment(text.substr(pair.valueEnd, end - pair.valueEnd)))
                                changes.push_back({start, end, {}});
                            else
                                changes.push_back({pair.keyBegin, pair.valueEnd, {}});
                        }
            continue;
        }
        const Pair *pair = nullptr;
        for (auto it = sources.rbegin(); it != sources.rend() && !pair; ++it)
            pair = First(*it, key);
        if (pair)
            changes.push_back({pair->valueBegin, pair->valueEnd, Quote(*value)});
        else
            added.push_back(Quote(key) + ' ' + Quote(*value));
    }

    if (!added.empty())
    {
        const std::string eol = text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
        Block &target = patch && insert ? *insert : root;
        const auto closeLine = LineStart(text, target.close);
        const bool braceAlone = OnlySpace(text, closeLine, target.close);
        std::string indent = (braceAlone ? std::string(text.substr(closeLine, target.close - closeLine)) : std::string()) + '\t';
        if (!target.pairs.empty())
            if (const auto line = LineStart(text, target.pairs.front().keyBegin); OnlySpace(text, line, target.pairs.front().keyBegin))
                indent = text.substr(line, target.pairs.front().keyBegin - line);
        std::string lines;
        if (patch && !insert) // a new "insert" block inside the patch's root
        {
            lines = indent + "\"insert\"" + eol + indent + '{' + eol;
            for (const auto &entry : added)
                lines += indent + '\t' + entry + eol;
            lines += indent + '}' + eol;
        }
        else
            for (const auto &entry : added)
                lines += indent + entry + eol;
        if (braceAlone)
            changes.push_back({closeLine, closeLine, lines});
        else // the brace shares its line with other tokens: insert before it, on new lines
            changes.push_back({target.close, target.close, eol + lines});
    }

    std::ranges::sort(changes, [](const Change &a, const Change &b) { return a.begin > b.begin; });
    std::string out(text);
    for (const auto &change : changes)
        out.replace(change.begin, change.end - change.begin, change.text);
    return out;
}
