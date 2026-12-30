// ProsperoTV - Every text the interface shows is whole and in all nine languages. Reads the
// sources: a tr() or locale::count() the tables do not cover fails here, not on a screen.
// Not covered: English that never passes through tr(). Lower layers' errors are shown as they are:
// the portal's and the player's (PlaybackFailure::reason), Xtream's (ModelStatus::verbatim).
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include "tv/i18n_keys.hpp"
#include "tv/status_text.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace fs = std::filesystem;

struct Latin
{
    const char *english;
    std::array<const char *, 6> texts;
};
const Latin latin[] = {
#include "tv/translations.inc"
#include "tv/translations_share.inc"
};
struct Rtl
{
    const char *english;
    std::array<const char *, 2> texts;
};
const Rtl rtl[] = {
#include "tv/translations_rtl.inc"
};
struct Counted
{
    const char *one, *other;
    std::array<const char *, 8> forms;
};
const Counted counted[] = {
#include "tv/translations_plural.inc"
};
constexpr const char *kLanguages[] = {"es", "fr", "de", "it", "pt", "nl", "ar", "he"};

struct Token
{
    enum Kind
    {
        name,
        text, // adjacent literals joined
        number,
        mark,
    } kind;
    std::string value;
    unsigned line;
    bool is(std::string_view punctuation) const
    {
        return kind == mark && value == punctuation;
    }
};
using Tokens = std::vector<Token>;
using Span = std::span<const Token>;

bool word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
bool digit(char c)
{
    return c >= '0' && c <= '9';
}

// What a "\x" of a literal stands for; at is left after it.
char escaped(const std::string &source, std::size_t &at)
{
    const char c = source[at++];
    if (c == 'x')
    {
        unsigned value = 0;
        for (; at < source.size() && std::isxdigit(static_cast<unsigned char>(source[at])); ++at)
            value = value * 16 +
                    static_cast<unsigned>(std::stoi(std::string(1, source[at]), nullptr, 16));
        return static_cast<char>(value);
    }
    if (c >= '0' && c <= '7')
    {
        unsigned value = static_cast<unsigned>(c - '0');
        for (int i = 0; i < 2 && at < source.size() && source[at] >= '0' && source[at] <= '7'; ++i)
            value = value * 8 + static_cast<unsigned>(source[at++] - '0');
        return static_cast<char>(value);
    }
    return c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
}

Tokens tokens_of(const std::string &source)
{
    Tokens tokens;
    unsigned line = 1;
    const auto add = [&](Token::Kind kind, std::string value, unsigned at)
    {
        if (kind == Token::text && !tokens.empty() && tokens.back().kind == Token::text)
            tokens.back().value += value;
        else
            tokens.push_back({kind, std::move(value), at});
    };
    for (std::size_t i = 0; i < source.size();)
    {
        const char c = source[i];
        if (c == '\n')
            ++line;
        if (c == '\n' || c == ' ' || c == '\t' || c == '\r' || c == '\\')
            ++i;
        else if (source.compare(i, 2, "//") == 0)
            i = std::min(source.find('\n', i), source.size());
        else if (source.compare(i, 2, "/*") == 0)
        {
            const auto end = std::min(source.find("*/", i + 2), source.size() - 2) + 2;
            line +=
                static_cast<unsigned>(std::count(source.begin() + static_cast<long>(i),
                                                 source.begin() + static_cast<long>(end), '\n'));
            i = end;
        }
        else if (source.compare(i, 2, "R\"") == 0)
        {
            const auto open = source.find('(', i);
            const auto close = ")" + source.substr(i + 2, open - i - 2) + "\"";
            const auto end = std::min(source.find(close, open), source.size());
            auto value = source.substr(open + 1, end - open - 1);
            const auto lines = std::count(value.begin(), value.end(), '\n');
            add(Token::text, std::move(value), line);
            line += static_cast<unsigned>(lines);
            i = end + close.size();
        }
        else if (c == '"' || c == '\'')
        {
            std::string value;
            for (++i; i < source.size() && source[i] != c;)
                if (source[i] == '\\')
                    value += escaped(source, ++i);
                else
                    value += source[i++];
            ++i;
            add(c == '"' ? Token::text : Token::number, std::move(value), line);
        }
        else if (word(c))
        {
            const auto begin = i;
            while (i < source.size() &&
                   (word(source[i]) || (digit(c) && (source[i] == '.' || source[i] == '\''))))
                ++i;
            const auto value = source.substr(begin, i - begin);
            if (value != "u8" || i >= source.size() || source[i] != '"')
                add(digit(c) ? Token::number : Token::name, value, line);
        }
        else
        {
            const auto two = source.substr(i, 2);
            const bool pair = two == "::" || two == "->" || two == "<<" || two == ">>" ||
                              two == "==" || two == "!=" || two == "<=" || two == ">=" ||
                              two == "&&" || two == "||";
            add(Token::mark, pair ? two : std::string(1, c), line);
            i += pair ? 2 : 1;
        }
    }
    return tokens;
}

int nesting(const Token &token)
{
    return token.is("(") || token.is("[") || token.is("{")   ? 1
           : token.is(")") || token.is("]") || token.is("}") ? -1
                                                             : 0;
}
// One past the bracket that closes tokens[open].
std::size_t closed(Span tokens, std::size_t open)
{
    int depth = 0;
    for (std::size_t i = open; i < tokens.size(); ++i)
        if ((depth += nesting(tokens[i])) == 0)
            return i + 1;
    return tokens.size();
}
// The arguments of the call whose "(" is tokens[open].
std::vector<Span> arguments(Span tokens, std::size_t open)
{
    std::vector<Span> found;
    const auto end = closed(tokens, open) - 1;
    int depth = 0;
    std::size_t begin = open + 1;
    for (std::size_t i = begin; i < end; ++i)
    {
        depth += nesting(tokens[i]);
        if (depth == 0 && tokens[i].is(","))
        {
            found.push_back(tokens.subspan(begin, i - begin));
            begin = i + 1;
        }
    }
    found.push_back(tokens.subspan(begin, end - begin));
    return found;
}
bool called(Span tokens, std::size_t i, std::string_view function)
{
    return tokens[i].kind == Token::name && tokens[i].value == function && i + 1 < tokens.size() &&
           tokens[i + 1].is("(");
}
// The keys of an argument that is a literal, or a choice (?:) between literals.
bool literals(Span argument, std::vector<std::string> &keys)
{
    if (argument.size() == 1 && argument[0].kind == Token::text)
    {
        keys.push_back(argument[0].value);
        return true;
    }
    int depth = 0, inner = 0;
    std::size_t question = 0;
    for (std::size_t i = 0; i < argument.size(); ++i)
    {
        depth += nesting(argument[i]);
        if (depth)
            continue;
        if (argument[i].is("?"))
        {
            if (question)
                ++inner;
            else
                question = i;
        }
        else if (question && argument[i].is(":") && inner-- == 0)
            return literals(argument.subspan(question + 1, i - question - 1), keys) &&
                   literals(argument.subspan(i + 1), keys);
    }
    return false;
}
std::string spelled(Span tokens)
{
    std::string text;
    for (const auto &token : tokens)
        text += (text.empty() ? "" : " ") + token.value;
    return text;
}

// A locale::count() or tr_plural() call: not std::count(), x.count() nor a declaration.
bool counts_wording(Span tokens, std::size_t i)
{
    const bool plural = called(tokens, i, "tr_plural");
    if (!plural && !called(tokens, i, "count"))
        return false;
    const auto before = [&](std::size_t back) -> const Token *
    { return i >= back ? &tokens[i - back] : nullptr; };
    if (const auto *mark = before(1); mark && !plural)
    {
        if (mark->is(".") || mark->is("->"))
            return false;
        if (mark->is("::") && !(before(2) && before(2)->value == "locale"))
            return false;
    }
    const auto given = arguments(tokens, i + 1);
    return given.size() >= 3 && !given[0].empty() && given[0][0].value != "const";
}

struct Source
{
    std::string name; // from opengl-ui/
    Tokens tokens;
};
// The strings of a registry table: see RegisteredKeys::table.
std::vector<std::string> table_texts(Span tokens, std::string_view table)
{
    std::vector<std::string> found;
    const auto take = [&](std::size_t begin, std::size_t end)
    {
        for (std::size_t i = begin; i < end; ++i)
            if (tokens[i].kind == Token::text && !tokens[i].value.empty())
                found.push_back(tokens[i].value);
    };
    const bool assigned = table.ends_with(" =");
    if (assigned)
        table.remove_suffix(2);
    for (std::size_t i = 0; i + 2 < tokens.size(); ++i)
    {
        if (tokens[i].kind != Token::name || tokens[i].value != table)
            continue;
        auto at = i + 1;
        if (!assigned && tokens[at].is("("))
        {
            auto end = closed(tokens, at);
            take(at, end);
            if (end < tokens.size() && tokens[end].value == "const")
                ++end;
            if (end < tokens.size() && tokens[end].is("{"))
                take(end, closed(tokens, end));
        }
        else if (assigned)
        {
            if (tokens[at].is("["))
                at = closed(tokens, at);
            if (at >= tokens.size() || !tokens[at].is("="))
                continue;
            auto end = at;
            for (int depth = 0; end < tokens.size() && (depth || !tokens[end].is(";")); ++end)
                depth += nesting(tokens[end]);
            take(at, end);
        }
    }
    return found;
}

fs::path project()
{
    std::error_code error;
    const auto exe = fs::read_symlink("/proc/self/exe", error);
    // opengl-ui/build/tests/tv_tests
    for (const auto &candidate :
         {exe.parent_path().parent_path().parent_path(), fs::path("opengl-ui")})
        if (fs::is_directory(candidate / "src/tv", error))
            return candidate;
    return {};
}

class Translations : public testing::Test
{
  protected:
    static void SetUpTestSuite()
    {
        const auto root = project();
        std::error_code error;
        for (const char *folder : {"src/tv", "ps5/src"})
            for (fs::recursive_directory_iterator file(root / folder, error), end; file != end;
                 file.increment(error))
            {
                const auto extension = file->path().extension();
                const auto stem = file->path().stem();
                // Not the definition of tr(), nor the registry's own examples.
                if ((extension != ".cpp" && extension != ".hpp") || stem == "i18n" ||
                    stem == "i18n_keys")
                    continue;
                std::ifstream stream(file->path(), std::ios::binary);
                const std::string text{std::istreambuf_iterator<char>(stream), {}};
                sources.push_back(
                    {file->path().lexically_relative(root).generic_string(), tokens_of(text)});
            }
        for (const auto &source : sources)
            scan(source);
    }
    static void TearDownTestSuite()
    {
        sources.clear();
        literal.clear();
        dynamic.clear();
        requests.clear();
        plural.clear();
    }
    // A scan that finds little has not looked: 133 files, 600 keys and 23 counts at the time.
    void SetUp() override
    {
        ASSERT_GT(sources.size(), 110u) << "sources not found";
        ASSERT_GT(literal.size(), 500u);
        ASSERT_GT(plural.size(), 15u);
        ASSERT_GT(dynamic.size(), 10u);
    }
    static void scan(const Source &source)
    {
        const Span tokens(source.tokens);
        for (std::size_t i = 0; i < tokens.size(); ++i)
        {
            if (called(tokens, i, "text_request"))
            {
                scan_request(source, i);
                continue;
            }
            const bool counts = counts_wording(tokens, i);
            if (!counts && !called(tokens, i, "tr"))
                continue;
            const auto given = arguments(tokens, i + 1);
            const auto where = source.name + ":" + std::to_string(tokens[i].line);
            std::vector<std::string> keys;
            if (counts)
            {
                if (literals(given[0], keys) && literals(given[1], keys) && keys.size() == 2)
                    plural.emplace(std::pair(keys[0], keys[1]), where);
                else
                    ++dynamic[{source.name, tokens[i].value + " ( " + spelled(given[0]) + " , " +
                                                spelled(given[1])}];
            }
            else if (literals(given[0], keys))
            {
                for (const auto &key : keys)
                    literal.emplace(key, where);
            }
            else
                ++dynamic[{source.name, spelled(given[0])}];
        }
    }
    // A keyboard request's title and placeholder are keys, worded where the keyboard opens
    // (text_input.cpp); a placeholder flagged kLiteralPlaceholder is an example, shown as it is.
    static void scan_request(const Source &source, std::size_t i)
    {
        const Span tokens(source.tokens);
        const auto given = arguments(tokens, i + 1);
        if (given.size() < 3 || given[0].size() != 3 || !given[0][1].is("::"))
            return; // the declaration: its first argument is no TextField:: value
        const auto where = source.name + ":" + std::to_string(tokens[i].line);
        const bool example = std::ranges::any_of(
            given, [](Span argument)
            { return argument.size() == 1 && argument[0].value == "kLiteralPlaceholder"; });
        for (std::size_t at = 1; at <= 2; ++at)
        {
            std::vector<std::string> keys;
            if (!literals(given[at], keys))
            {
                ++dynamic[{source.name, "text_request " + spelled(given[at])}];
                continue;
            }
            requests.push_back({at == 1 ? 47u : 95u, keys});
            if (at == 2 && example)
                continue;
            for (const auto &key : keys)
                literal.emplace(key, where);
        }
    }
    static const Source *source(std::string_view name)
    {
        const auto found = std::ranges::find(sources, name, &Source::name);
        return found == sources.end() ? nullptr : &*found;
    }
    static std::vector<std::string> texts(const char *file, const char *table)
    {
        const auto *from = source(file);
        return from ? table_texts(from->tokens, table) : std::vector<std::string>{};
    }
    // Every key tr() can be given, and where from.
    static std::map<std::string, std::string> keys()
    {
        std::map<std::string, std::string> all(literal.begin(), literal.end());
        std::set<std::string> forms;
        for (const auto &[one, other] : ptv::status_plurals())
            forms.insert({one, other});
        for (const auto &row : ptv::kRegisteredKeys)
            for (const auto &key : texts(row.source, row.table))
                if (!forms.contains(key))
                    all.emplace(key, std::string(row.source) + " " + row.table);
        for (const char *key : ptv::status_keys())
            all.emplace(key, "status_text");
        return all;
    }

    static inline std::vector<Source> sources;
    static inline std::multimap<std::string, std::string> literal; // key, place
    static inline std::map<std::pair<std::string, std::string>, unsigned> dynamic;
    struct Request
    {
        unsigned limit; // the console's keyboard: 47 for a title, 95 for a placeholder
        std::vector<std::string> keys;
    };
    static inline std::vector<Request> requests;
    static inline std::map<std::pair<std::string, std::string>, std::string> plural;
};

// Every key and translation, and the counted ones' forms, with a name for the failure.
template <class Visit> void each_text(const Visit &visit)
{
    const auto entry = [&](const auto &row, std::size_t first)
    {
        visit(std::string_view(row.english), std::string("en"));
        for (std::size_t i = 0; i < row.texts.size(); ++i)
            visit(std::string_view(row.texts[i]),
                  kLanguages[first + i] + (": " + std::string(row.english)));
    };
    for (const auto &row : latin)
        entry(row, 0);
    for (const auto &row : rtl)
        entry(row, 6);
    for (const auto &row : counted)
    {
        visit(std::string_view(row.one), std::string("en"));
        visit(std::string_view(row.other), std::string("en"));
        for (std::size_t i = 0; i < row.forms.size(); ++i)
            for (std::string_view rest = row.forms[i];;)
            {
                const auto bar = rest.find('|');
                visit(rest.substr(0, bar), kLanguages[i] + (": " + std::string(row.other)));
                if (bar == rest.npos)
                    break;
                rest.remove_prefix(bar + 1);
            }
    }
}

TEST_F(Translations, EveryKeyIsInAllNineLanguages)
{
    std::map<std::string_view, bool> in_latin, in_rtl;
    const auto complete = [](const auto &texts)
    { return std::ranges::none_of(texts, [](const char *text) { return !text || !*text; }); };
    for (const auto &row : latin)
        EXPECT_TRUE(in_latin.emplace(row.english, complete(row.texts)).second) << row.english;
    for (const auto &row : rtl)
        EXPECT_TRUE(in_rtl.emplace(row.english, complete(row.texts)).second) << row.english;
    const std::set<std::string_view> same(std::begin(ptv::kSameInEveryLanguage),
                                          std::end(ptv::kSameInEveryLanguage));
    for (const auto &[key, where] : keys())
    {
        if (same.contains(key))
            continue;
        const auto one = in_latin.find(key), two = in_rtl.find(key);
        EXPECT_TRUE(one != in_latin.end() && one->second) << where << ": es-nl: " << key;
        EXPECT_TRUE(two != in_rtl.end() && two->second) << where << ": ar, he: " << key;
    }
    std::set<std::pair<std::string, std::string>> forms;
    for (const auto &row : counted)
        EXPECT_TRUE(forms.emplace(row.one, row.other).second) << row.other;
    for (const auto &[key, where] : plural)
        EXPECT_TRUE(forms.contains(key)) << where << ": " << key.second;
    for (const auto &[one, other] : ptv::status_plurals())
        EXPECT_TRUE(forms.contains({one, other})) << other;
}

TEST_F(Translations, NoEntryIsUnused)
{
    const auto used = keys();
    for (const auto &row : latin)
        EXPECT_TRUE(used.contains(row.english)) << row.english;
    std::set<std::string> forms;
    for (const auto &[key, where] : plural)
        forms.insert(key.second);
    for (const auto &[one, other] : ptv::status_plurals())
        forms.insert(other);
    for (const auto &row : counted)
        EXPECT_TRUE(forms.contains(row.other)) << row.other;
}

TEST_F(Translations, NoKeyIsAFragment)
{
    // A space or colon at an end means the code joins something on: "Name: %s" says it whole.
    const auto whole = [](std::string_view text, const std::string &where)
    {
        ASSERT_FALSE(text.empty()) << where;
        EXPECT_NE(text.front(), ' ') << where << ": \"" << text << '"';
        EXPECT_NE(text.back(), ' ') << where << ": \"" << text << '"';
        EXPECT_NE(text.back(), ':') << where << ": \"" << text << '"';
    };
    each_text(whole);
    for (const auto &[key, where] : literal)
        whole(key, where);
}

TEST_F(Translations, DynamicKeysAreRegistered)
{
    std::map<std::pair<std::string, std::string>, unsigned> registered;
    for (const auto &row : ptv::kRegisteredKeys)
    {
        registered[{row.file, row.argument}] = row.calls;
        EXPECT_FALSE(texts(row.source, row.table).empty())
            << row.source << " has no texts in " << row.table;
    }
    for (const auto &row : ptv::kRegisteredCounts)
        registered[{row.file, row.call}] = row.calls;
    ASSERT_FALSE(requests.empty()) << "no text_request() found";
    for (const auto &row : ptv::kRequestKeys)
        registered[{row.file, row.argument}] = row.calls;
    for (const auto &[call, times] : dynamic)
    {
        const auto row = registered.find(call);
        EXPECT_EQ(row == registered.end() ? 0u : row->second, times)
            << call.first << ": (" << call.second
            << "): add its texts to i18n_keys.hpp, or show it as it is";
    }
    for (const auto &[call, times] : registered)
        EXPECT_TRUE(dynamic.contains(call)) << call.first << ": no (" << call.second << ")";
}

// The scan itself, on calls no source has.
TEST_F(Translations, CountsWithoutLiteralWordingsAreDynamic)
{
    const auto was_dynamic = dynamic;
    const auto was_plural = plural;
    dynamic.clear();
    plural.clear();
    scan({"sample.cpp", tokens_of(R"(
        locale::count(left, right, n); ptv::locale::count(few ? "a" : "b", "c", n);
        return count(words, words, n); tr_plural(one, "many", n);
        locale::count("%s thing", "%s things", n);
        std::count(a, b, c); std::ranges::count(a, b, c); list.count(a, b, c); list->count(a, b, c);
        std::string count(const char *one, const char *other, unsigned n); unsigned count() const;
    )")});
    const auto found = std::exchange(dynamic, was_dynamic);
    const auto literal_pairs = std::exchange(plural, was_plural);
    std::vector<std::string> calls;
    for (const auto &[call, times] : found)
        calls.push_back(call.second);
    EXPECT_EQ(calls, (std::vector<std::string>{"count ( few ? a : b , c", "count ( left , right",
                                               "count ( words , words", "tr_plural ( one , many"}));
    EXPECT_EQ(literal_pairs.size(), 1u);
}

// A text written in place would be saved with no code to word it by.
TEST_F(Translations, SavedEnglishComesFromItsConstants)
{
    for (const auto &from : ptv::kSavedTexts)
    {
        const auto *writer = source(from.source);
        ASSERT_TRUE(writer) << from.source;
        std::string_view name = from.table;
        if (name.ends_with(" ="))
            name.remove_suffix(2);
        EXPECT_TRUE(std::any_of(writer->tokens.begin(), writer->tokens.end(),
                                [&](const Token &token)
                                { return token.kind == Token::name && token.value == name; }))
            << from.source << " has no " << name;
        for (const auto &text : texts(from.source, from.table))
            ADD_FAILURE() << from.source << " saves \"" << text << "\" in " << from.table;
    }
}

// The console's recorder is not compiled here: which reason it saves where, read from its source.
TEST_F(Translations, TheConsolesRecorderSavesEachReasonInItsPlace)
{
    const auto *recorder = source("ps5/src/tv_recording.cpp");
    ASSERT_TRUE(recorder);
    const auto &tokens = recorder->tokens;
    const std::pair<const char *, const char *> reasons[] = {
        {"NetworkInit", "kNetworkFailed"}, {"open", "kStreamNotOpened"},
        {"prefix_size", "kStreamEmpty"},   {"write", "kStreamWriteFailed"},
        {"else", "kFormatUnsupported"},    {"cancelled", "kStreamEnded"},
    };
    std::vector<std::string> saved;
    std::vector<std::size_t> places;
    for (std::size_t i = 0; i + 4 < tokens.size(); ++i)
        if (tokens[i].value == "error" && tokens[i + 1].is("=") && tokens[i + 2].value == "saved")
        {
            saved.push_back(tokens[i + 4].value);
            places.push_back(i);
        }
    ASSERT_EQ(saved.size(), std::size(reasons));
    for (std::size_t i = 0; i < saved.size(); ++i)
    {
        EXPECT_EQ(saved[i], reasons[i].second);
        // What it follows is still the check it stands for.
        const auto from = tokens.begin() + static_cast<long>(i ? places[i - 1] : 0);
        EXPECT_TRUE(std::any_of(from, tokens.begin() + static_cast<long>(places[i]),
                                [&](const Token &token)
                                { return token.value == reasons[i].first; }))
            << saved[i];
    }
}

// "%s %d" in order, or "%1$s" by position; empty when a "%" stands for nothing fill() knows.
bool placeholders(std::string_view text, std::multiset<std::string> &found)
{
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '%')
            continue;
        const auto rest = text.substr(i + 1);
        if (rest.starts_with("%"))
            ++i;
        else if (rest.size() >= 3 && digit(rest[0]) && rest[1] == '$' && rest[2] == 's')
            found.emplace(rest.substr(0, 3));
        else if (rest.starts_with("s") || rest.starts_with("d") || rest.starts_with("u"))
            found.emplace(rest.substr(0, 1));
        else if (!rest.empty() && (word(rest[0]) || rest[0] == '$'))
            return false;
    }
    return true;
}

TEST_F(Translations, PlaceholdersMatchAcrossLanguages)
{
    using Set = std::multiset<std::string>;
    const auto same = [](const char *english, const auto &texts, std::size_t first)
    {
        Set expected;
        EXPECT_TRUE(placeholders(english, expected)) << english;
        for (std::size_t i = 0; i < texts.size(); ++i)
        {
            Set found;
            EXPECT_TRUE(placeholders(texts[i], found)) << texts[i];
            EXPECT_EQ(found, expected) << kLanguages[first + i] << ": " << english;
        }
    };
    for (const auto &row : latin)
        same(row.english, row.texts, 0);
    for (const auto &row : rtl)
        same(row.english, row.texts, 6);
    for (const auto &row : counted)
    {
        Set one, other;
        EXPECT_TRUE(placeholders(row.one, one)) << row.one;
        EXPECT_TRUE(placeholders(row.other, other)) << row.other;
        // With more values than the number, the forms name them by position.
        EXPECT_TRUE(other.size() < 2 || other.contains("1$s")) << row.other;
        for (std::size_t i = 0; i < row.forms.size(); ++i)
        {
            const std::string_view text(row.forms[i]);
            const auto forms = std::count(text.begin(), text.end(), '|') + 1;
            std::string_view rest(text);
            for (long form = 0; form < forms; ++form)
            {
                const auto bar = rest.find('|');
                Set found;
                EXPECT_TRUE(placeholders(rest.substr(0, bar), found)) << rest;
                // Only the number may be left out: by Arabic zero, one and two, by Hebrew one
                // and two, and by a one form where English says it in words.
                const bool may =
                    (i == 6 && form < 3) || (i == 7 && form < 2) || (form == 0 && one != other);
                auto shorter = other;
                shorter.erase("s");
                shorter.erase("1$s");
                EXPECT_TRUE(found == other || (may && found == shorter))
                    << kLanguages[i] << ": " << rest.substr(0, bar);
                if (bar != rest.npos)
                    rest.remove_prefix(bar + 1);
            }
        }
    }
}

// A translated wording must never be a printf format: locale::fill() takes only strings.
TEST_F(Translations, PrintfFormatsAreLiterals)
{
    const std::pair<const char *, std::size_t> printers[] = {
        {"printf", 0}, {"fprintf", 1}, {"sprintf", 1}, {"snprintf", 2}, {"sqlite3_mprintf", 0}};
    // The dates' own table.
    const std::set<std::string> known{
        "src/tv/locale_format.cpp: kDayMonth [ at ] [ year ? 1 : 0 ]"};
    unsigned checked = 0;
    for (const auto &source : sources)
        for (std::size_t i = 0; i < source.tokens.size(); ++i)
            for (const auto &[function, format] : printers)
            {
                if (!called(source.tokens, i, function))
                    continue;
                const auto given = arguments(source.tokens, i + 1);
                ASSERT_GT(given.size(), format);
                ++checked;
                std::vector<std::string> formats;
                EXPECT_TRUE(literals(given[format], formats) ||
                            known.contains(source.name + ": " + spelled(given[format])))
                    << source.name << ":" << source.tokens[i].line << ": "
                    << spelled(given[format]);
            }
    EXPECT_GT(checked, 30u);
}

TEST_F(Translations, NoEllipsisAsThreeDots)
{
    const auto check = [](std::string_view text, const std::string &where)
    { EXPECT_EQ(text.find("..."), text.npos) << where << ": " << text; };
    each_text(check);
    for (const auto &[key, where] : literal)
        check(key, where);
}

// A letter lost to the wrong encoding: "subt?tulos". One at a word's end looks like a question.
TEST_F(Translations, NoLetterIsDamaged)
{
    const auto letter = [](char c) { return word(c) || (c & 0x80); };
    const auto check = [&](std::string_view text, const std::string &where)
    {
        for (std::size_t i = 1; i + 1 < text.size(); ++i)
            EXPECT_FALSE(text[i] == '?' &&
                         (text[i + 1] == '?' || (letter(text[i - 1]) && letter(text[i + 1]))))
                << where << ": " << text;
    };
    each_text(check);
}

TEST_F(Translations, NoSlashInLabels)
{
    // Addresses and paths keep theirs.
    const std::regex address(R"(https?://|/mnt/usb[0-9])");
    const auto check = [&](std::string_view text, const std::string &where)
    {
        const auto rest = std::regex_replace(std::string(text), address, "");
        EXPECT_EQ(rest.find('/'), rest.npos) << where << ": " << text;
    };
    each_text(check);
    for (const auto &[key, where] : literal)
        check(key, where);
}

TEST_F(Translations, KeysAreInAmericanEnglish)
{
    const std::regex british("programme|cancell|colour|favourite|centre|catalogue|dialogue|"
                             "licence|normalis|organis|recognis|synchronis|optimis",
                             std::regex::icase);
    for (const auto &[key, where] : keys())
        EXPECT_FALSE(std::regex_search(key, british)) << where << ": " << key;
    for (const auto &[key, where] : plural)
        EXPECT_FALSE(std::regex_search(key.second, british)) << where << ": " << key.second;
}

TEST_F(Translations, GermanHasOneWordForChannel)
{
    const std::regex other("kan(a|\xC3\xA4)l", std::regex::icase);
    for (const auto &row : latin)
        EXPECT_FALSE(std::regex_search(row.texts[2], other)) << row.texts[2];
    for (const auto &row : counted)
        EXPECT_FALSE(std::regex_search(row.forms[2], other)) << row.forms[2];
}

// The console's keyboard cuts a title after 47 characters and a placeholder after 95.
TEST_F(Translations, KeyboardTextsFit)
{
    const auto length = [](std::string_view text)
    { return std::ranges::count_if(text, [](char c) { return (c & 0xC0) != 0x80; }); };
    unsigned checked = 0;
    const auto fits = [&](Span argument, long limit)
    {
        for (std::size_t i = 0; i < argument.size(); ++i)
        {
            std::vector<std::string> given;
            if (!called(argument, i, "tr") || !literals(arguments(argument, i + 1)[0], given))
                continue;
            for (const auto &key : given)
            {
                ++checked;
                EXPECT_LE(length(key), limit) << key;
                for (const auto &row : latin)
                    for (std::size_t at = 0; key == row.english && at < row.texts.size(); ++at)
                        EXPECT_LE(length(row.texts[at]), limit) << row.texts[at];
                for (const auto &row : rtl)
                    for (std::size_t at = 0; key == row.english && at < row.texts.size(); ++at)
                        EXPECT_LE(length(row.texts[at]), limit) << row.texts[at];
            }
        }
    };
    for (const auto &source : sources)
        for (std::size_t i = 0; i < source.tokens.size(); ++i)
        {
            const bool prompt = called(source.tokens, i, "iptv_ime_request_prompt");
            if (!prompt && !called(source.tokens, i, "iptv_ime_request_password"))
                continue;
            const auto given = arguments(source.tokens, i + 1);
            const std::size_t title = prompt ? 1 : 0;
            if (given.size() < title + 2)
                continue;
            fits(given[title], 47);
            fits(given[title + 1], 95);
        }
    // Those the keyboard service opens, translated there.
    for (const auto &request : requests)
        for (const auto &key : request.keys)
        {
            ++checked;
            EXPECT_LE(length(key), request.limit) << key;
            for (const auto &row : latin)
                for (std::size_t at = 0; key == row.english && at < row.texts.size(); ++at)
                    EXPECT_LE(length(row.texts[at]), request.limit) << row.texts[at];
            for (const auto &row : rtl)
                for (std::size_t at = 0; key == row.english && at < row.texts.size(); ++at)
                    EXPECT_LE(length(row.texts[at]), request.limit) << row.texts[at];
        }
    EXPECT_GT(checked, 25u);
}

TEST_F(Translations, Ps5SourcesAreScanned)
{
    for (const char *name : {"ps5/src/main.cpp", "ps5/src/tv_recording.cpp", "src/tv/app.cpp",
                             "src/tv/status_text.cpp"})
        EXPECT_TRUE(source(name)) << name;
    EXPECT_TRUE(std::ranges::any_of(literal, [](const auto &entry)
                                    { return entry.second.starts_with("ps5/src/main.cpp"); }));
}
} // namespace
