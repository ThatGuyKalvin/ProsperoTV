// ProsperoTV - Numbers, plurals, dates and durations in every interface language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/locale_format.hpp"
#include "tv/i18n.hpp"
#include "tv/status_text.hpp"
#include "tv/search_sheet.hpp"
#include "tv/draw.hpp"
#include "gfx/font.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>
#include <string_view>

namespace
{
namespace locale = ptv::locale;
using ptv::Plural;

// 1..9: en es fr de it pt nl ar he.
enum Language : unsigned
{
    en = 1,
    es,
    fr,
    de,
    it,
    pt,
    nl,
    ar,
    he,
};
struct Speaking
{
    explicit Speaking(Language language)
    {
        ptv::set_interface_language(language);
    }
    ~Speaking()
    {
        ptv::set_interface_language(en);
    }
};

constexpr const char *kNarrow = "\xe2\x80\xaf";
constexpr const char *kFsi = "\xe2\x81\xa8", *kPdi = "\xe2\x81\xa9";

TEST(Locale, DigitsAreGroupedPerLanguage)
{
    const struct
    {
        Language language;
        const char *four, *five, *seven;
    } cases[] = {
        {en, "5,214", "55,214", "1,234,567"}, {es, "5214", "55.214", "1.234.567"},
        {de, "5.214", "55.214", "1.234.567"}, {it, "5.214", "55.214", "1.234.567"},
        {pt, "5.214", "55.214", "1.234.567"}, {nl, "5.214", "55.214", "1.234.567"},
        {ar, "5,214", "55,214", "1,234,567"}, {he, "5,214", "55,214", "1,234,567"},
    };
    for (const auto &c : cases)
    {
        const Speaking speaking(c.language);
        EXPECT_EQ(locale::number(0), "0") << c.language;
        EXPECT_EQ(locale::number(999), "999") << c.language;
        EXPECT_EQ(locale::number(5214), c.four) << c.language;
        EXPECT_EQ(locale::number(55214), c.five) << c.language;
        EXPECT_EQ(locale::number(1234567), c.seven) << c.language;
    }
    const Speaking speaking(es);
    EXPECT_EQ(locale::number(10000), "10.000");
    EXPECT_EQ(locale::number(1000), "1000");
}

TEST(Locale, FrenchUsesANarrowNoBreakSpace)
{
    const Speaking speaking(fr);
    EXPECT_EQ(locale::number(5214), std::string("5") + kNarrow + "214");
    EXPECT_EQ(locale::number(1234567), std::string("1") + kNarrow + "234" + kNarrow + "567");
    EXPECT_EQ(locale::count("%s channel", "%s channels", 55214),
              std::string("55") + kNarrow + "214 chaînes");
}

std::string read(const std::filesystem::path &path)
{
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}
constexpr const char *kMenuFaces[] = {"inter-regular", "inter-semibold", "montserrat-medium",
                                      "dejavu-sans-mono"};

// number() uses U+202F; were a face without it, it would have to fall back to U+00A0.
TEST(Locale, TheGroupSeparatorIsInTheMenuFont)
{
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    {
        const Speaking speaking(fr);
        ASSERT_EQ(locale::number(1000), std::string("1") + kNarrow + "000");
    }
    for (const char *name : kMenuFaces)
    {
        hui::gfx::Font font;
        ASSERT_TRUE(
            font.load(read(std::string(std::getenv("KIT_FONTS")) + "/" + name + ".huifont")))
            << name;
        EXPECT_TRUE(font.has_glyph(0x202f)) << name;
        // As wide as a digit or narrower, and drawn as nothing.
        std::vector<hui::gfx::GlyphQuad> with, without;
        font.layout(std::string("1") + kNarrow + "000", 0, 60, 48, hui::gfx::Align::left, with);
        font.layout("1000", 0, 60, 48, hui::gfx::Align::left, without);
        EXPECT_EQ(with.size(), without.size()) << name;
        // Narrow in every face, the monospaced one too: "12 913" must read as one number.
        const float gap =
            font.measure(std::string("1") + kNarrow + "000", 48) - font.measure("1000", 48);
        EXPECT_GT(gap, 0.0f) << name;
        EXPECT_LE(gap, font.measure("0", 48) * 0.5f) << name;
    }
}

TEST(Locale, IsolatesDrawNoGlyph)
{
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    const std::string plain = "\xd9\x82\xd9\x86\xd8\xa7\xd8\xa9 55,214";
    const std::string isolated =
        "\xd9\x82\xd9\x86\xd8\xa7\xd8\xa9 " + std::string(kFsi) + "55,214" + kPdi;
    for (const char *name : kMenuFaces)
    {
        hui::gfx::Font font;
        ASSERT_TRUE(
            font.load(read(std::string(std::getenv("KIT_FONTS")) + "/" + name + ".huifont")))
            << name;
        std::vector<hui::gfx::GlyphQuad> with, without;
        font.layout(isolated, 0, 60, 48, hui::gfx::Align::left, with);
        font.layout(plain, 0, 60, 48, hui::gfx::Align::left, without);
        EXPECT_EQ(with.size(), without.size()) << name;
        EXPECT_NEAR(font.measure(isolated, 48), font.measure(plain, 48), 0.01) << name;
    }
}

namespace
{
std::size_t occurrences(const std::string &text, const char *mark)
{
    std::size_t n = 0;
    for (auto at = text.find(mark); at != std::string::npos; at = text.find(mark, at + 1))
        ++n;
    return n;
}
} // namespace

TEST(Locale, ACutValueClosesItsIsolate)
{
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    hui::gfx::Font font;
    ASSERT_TRUE(font.load(read(std::string(std::getenv("KIT_FONTS")) + "/inter-regular.huifont")));
    std::string value;
    for (int n = 1; n <= 12; ++n)
        value += "Demo Channel " + std::to_string(n) + " ";
    const std::string text = std::string("\xd9\x82\xd9\x86\xd8\xa7\xd8\xa9 ") + kFsi + value + kPdi;

    const std::string fitted = font.fit(text, 24, font.measure(text, 24) / 3);
    ASSERT_LT(fitted.size(), text.size());
    EXPECT_EQ(occurrences(fitted, kFsi), 1u);
    EXPECT_EQ(occurrences(fitted, kPdi), 1u);
    EXPECT_TRUE(fitted.ends_with(std::string(kPdi) + "\xe2\x80\xa6")) << fitted;

    const auto lines = font.wrap(text, 24, font.measure(text, 24) / 3);
    ASSERT_GE(lines.size(), 3u);
    for (std::size_t n = 0; n < lines.size(); ++n)
    {
        EXPECT_EQ(occurrences(lines[n], kFsi), 1u) << n;
        EXPECT_EQ(occurrences(lines[n], kPdi), 1u) << n;
        EXPECT_TRUE(lines[n].ends_with(kPdi)) << n;
        if (n > 0)
            EXPECT_EQ(lines[n].find(kFsi), std::string("\xe2\x80\x8f").size()) << n;
    }
}

TEST(Locale, FillPutsValuesInOrderOrByPosition)
{
    ptv::set_console_language(1);
    EXPECT_EQ(locale::fill("%s of %s", {"3", "8"}), "3 of 8");
    EXPECT_EQ(locale::fill("Checking %d of %u", {"3", "8"}), "Checking 3 of 8");
    EXPECT_EQ(locale::fill("%2$s: %1$s", {"3", "All"}), "All: 3");
    EXPECT_EQ(locale::fill("%s at 100%%", {"5%s"}), "5%s at 100%"); // a value is not a wording
    EXPECT_EQ(locale::fill("Zoom 125%", {"x"}), "Zoom 125%");
    // A wording that asks for more than it is given shows less, and reads nothing else.
    EXPECT_EQ(locale::fill("%s, %s, %9$s%n", {"a"}), "a, , %n");
    EXPECT_EQ(locale::fill("%s", {}), "%s");
    EXPECT_EQ(locale::count("%1$s channel from %2$s.", "%1$s channels from %2$s.", 1200, {"A"}),
              "1,200 channels from A.");
    ptv::set_interface_language(9);
    EXPECT_EQ(locale::fill("%s", {"A"}), "\xE2\x81\xA8"
                                         "A"
                                         "\xE2\x81\xA9");
    ptv::set_interface_language(0);
}

TEST(Locale, ArabicKeepsWesternDigits)
{
    {
        const Speaking speaking(ar);
        const auto text = locale::count("%s channel", "%s channels", 55214);
        EXPECT_EQ(text, std::string(kFsi) + "55,214" + kPdi + " قناة");
        for (const char *digit : {"٠", "١", "٢", "٥", "۵"})
            EXPECT_EQ(text.find(digit), std::string::npos) << digit;
        EXPECT_EQ(locale::time_of_day(0).find("٠"), std::string::npos);
        EXPECT_EQ(locale::duration(85),
                  std::string(kFsi) + "1" + kPdi + " س " + kFsi + "25" + kPdi + " د");
    }
    const Speaking speaking(he);
    EXPECT_EQ(locale::count("%s channel", "%s channels", 1000),
              std::string(kFsi) + "1,000" + kPdi + " ערוצים");
}

TEST(Plural, ArabicHasSixForms)
{
    EXPECT_EQ(ptv::plural_of("ar", 0), Plural::zero);
    EXPECT_EQ(ptv::plural_of("ar", 1), Plural::one);
    EXPECT_EQ(ptv::plural_of("ar", 2), Plural::two);
    EXPECT_EQ(ptv::plural_of("ar", 3), Plural::few);
    EXPECT_EQ(ptv::plural_of("ar", 10), Plural::few);
    EXPECT_EQ(ptv::plural_of("ar", 11), Plural::many);
    EXPECT_EQ(ptv::plural_of("ar", 99), Plural::many);
    EXPECT_EQ(ptv::plural_of("ar", 100), Plural::other);
    EXPECT_EQ(ptv::plural_of("ar", 102), Plural::other);
    EXPECT_EQ(ptv::plural_of("ar", 103), Plural::few);
    EXPECT_EQ(ptv::plural_of("ar", 111), Plural::many);
    const Speaking speaking(ar);
    const auto n = [](unsigned value) { return std::string(kFsi) + locale::number(value) + kPdi; };
    EXPECT_EQ(locale::count("%s channel", "%s channels", 0), n(0) + " قناة");
    EXPECT_EQ(locale::count("%s channel", "%s channels", 1), "قناة واحدة");
    EXPECT_EQ(locale::count("%s channel", "%s channels", 2), "قناتان");
    EXPECT_EQ(locale::count("%s channel", "%s channels", 3), n(3) + " قنوات");
    EXPECT_EQ(locale::count("%s channel", "%s channels", 11), n(11) + " قناة");
    EXPECT_EQ(locale::count("%s channel", "%s channels", 100), n(100) + " قناة");
}

TEST(Plural, HebrewTwoIsItsOwnForm)
{
    EXPECT_EQ(ptv::plural_of("he", 1), Plural::one);
    EXPECT_EQ(ptv::plural_of("he", 2), Plural::two);
    EXPECT_EQ(ptv::plural_of("he", 0), Plural::other);
    EXPECT_EQ(ptv::plural_of("he", 3), Plural::other);
    EXPECT_EQ(ptv::plural_of("he", 20), Plural::other);
    const Speaking speaking(he);
    EXPECT_EQ(locale::count("%s movie", "%s movies", 1), "סרט אחד");
    EXPECT_EQ(locale::count("%s movie", "%s movies", 2), "שני סרטים");
    EXPECT_EQ(locale::count("%s movie", "%s movies", 3), std::string(kFsi) + "3" + kPdi + " סרטים");
}

TEST(Plural, FrenchAndBrazilianZeroIsSingular)
{
    for (const char *code : {"fr", "pt"})
    {
        EXPECT_EQ(ptv::plural_of(code, 0), Plural::one) << code;
        EXPECT_EQ(ptv::plural_of(code, 1), Plural::one) << code;
        EXPECT_EQ(ptv::plural_of(code, 2), Plural::other) << code;
    }
    for (const char *code : {"en", "es", "de", "it", "nl", "xx"})
    {
        EXPECT_EQ(ptv::plural_of(code, 0), Plural::other) << code;
        EXPECT_EQ(ptv::plural_of(code, 1), Plural::one) << code;
        EXPECT_EQ(ptv::plural_of(code, 2), Plural::other) << code;
    }
    {
        const Speaking speaking(fr);
        EXPECT_EQ(locale::count("%s result", "%s results", 0), "0 résultat");
        EXPECT_EQ(locale::count("%s result", "%s results", 2), "2 résultats");
    }
    {
        const Speaking speaking(pt);
        EXPECT_EQ(locale::count("%s result", "%s results", 0), "0 resultado");
    }
    const Speaking speaking(es);
    EXPECT_EQ(locale::count("%s result", "%s results", 0), "0 resultados");
    EXPECT_EQ(locale::count("%s result", "%s results", 1), "1 resultado");
}

// Every counted phrase has the forms its language needs, and keeps its number.
TEST(Plural, EveryEntryHasEveryForm)
{
    struct Entry
    {
        const char *one, *other;
        std::array<const char *, 8> forms;
    };
    const Entry entries[] = {
#include "tv/translations_plural.inc"
    };
    const std::size_t sizes[] = {2, 2, 2, 2, 2, 2, 6, 3};
    std::set<std::string_view> others;
    for (const auto &entry : entries)
    {
        others.emplace(entry.other);
        const std::string_view other(entry.other);
        const auto number = other.find("%1$s") != other.npos ? "%1$s" : "%s";
        const bool numbered = other.find(number) != other.npos;
        for (std::size_t language = 0; language < 8; ++language)
        {
            std::vector<std::string_view> forms;
            for (std::string_view rest = entry.forms[language];;)
            {
                const auto bar = rest.find('|');
                forms.push_back(rest.substr(0, bar));
                if (bar == rest.npos)
                    break;
                rest.remove_prefix(bar + 1);
            }
            ASSERT_EQ(forms.size(), sizes[language]) << entry.other << " " << language;
            for (const auto form : forms)
            {
                EXPECT_FALSE(form.empty()) << entry.other;
                // Only the number, or it and more values by position.
                const auto first = form.find('%');
                EXPECT_TRUE(first == form.npos || form.find('$') != form.npos ||
                            (first == form.rfind('%') && form.substr(first, 2) == "%s"))
                    << form;
            }
            // The other form always shows the number when English does.
            EXPECT_EQ(forms.back().find(number) != forms.back().npos, numbered) << forms.back();
        }
    }
    // Wordings the status codes count.
    for (const auto &[one, other] : ptv::status_plurals())
        EXPECT_TRUE(others.contains(other)) << other << " / " << one;
}

// tr_plural finds an entry by its English other form.
TEST(Plural, EveryEnglishOtherIsUnique)
{
    struct Entry
    {
        const char *one, *other;
        std::array<const char *, 8> forms;
    };
    const Entry entries[] = {
#include "tv/translations_plural.inc"
    };
    std::set<std::string_view> others;
    for (const auto &entry : entries)
        EXPECT_TRUE(others.emplace(entry.other).second) << entry.other;
    EXPECT_EQ(others.size(), std::size(entries));
}

// Local noon, `days` days from 2026-12-27.
std::int64_t noon(int days, int hour = 12, int minute = 0)
{
    std::tm parts{};
    parts.tm_year = 126;
    parts.tm_mon = 11;
    parts.tm_mday = 27 + days;
    parts.tm_hour = hour;
    parts.tm_min = minute;
    parts.tm_isdst = -1;
    return static_cast<std::int64_t>(std::mktime(&parts));
}

TEST(Dates, UpdatedSaysTimeTodayYesterdayThenDate)
{
    const auto now = noon(0, 18);
    EXPECT_EQ(locale::time_of_day(noon(0, 10, 42)), "10:42");
    EXPECT_EQ(locale::time_of_day(noon(0, 9, 5)), "09:05");
    EXPECT_EQ(locale::time_of_day(noon(0, 23, 59)), "23:59");
    EXPECT_EQ(locale::updated(noon(0, 10, 42), now), "Updated 10:42");
    EXPECT_EQ(locale::updated(noon(-1, 23, 59), now), "Updated yesterday");
    EXPECT_EQ(locale::updated(noon(-2), now), "Updated 25 Dec");
    EXPECT_EQ(locale::updated(noon(-400), now), "Updated 22 Nov 2025");
    EXPECT_EQ(locale::list_from(noon(0, 10, 42), now), "List from 10:42");
    EXPECT_EQ(locale::list_from(noon(-1), now), "List from 26 Dec");
    EXPECT_EQ(locale::when(noon(0, 7), now), "07:00");
    EXPECT_EQ(locale::when(noon(-1), now), "Yesterday");
    EXPECT_EQ(locale::when(noon(5), now), "1 Jan 2027");
    EXPECT_EQ(locale::day_month(noon(0)), "27 Dec");
    EXPECT_EQ(locale::day_month(noon(-148)), "1 Aug");
    EXPECT_EQ(locale::date_time(noon(0, 10, 42)), "27 Dec  10:42");
    EXPECT_EQ(locale::updated(-1, now), "");
    {
        const Speaking speaking(de);
        EXPECT_EQ(locale::day_month(noon(0)), "27. Dez.");
        EXPECT_EQ(locale::day_month(noon(5), now), "1. Jan. 2027");
        EXPECT_EQ(locale::updated(noon(0, 10, 42), now), "Aktualisiert: 10:42");
        EXPECT_EQ(locale::updated(noon(-1), now), "Gestern aktualisiert");
        EXPECT_EQ(locale::list_from(noon(-3), now), "Stand: 24. Dez.");
    }
    {
        const Speaking speaking(fr);
        EXPECT_EQ(locale::day_month(noon(0)), "27 déc.");
    }
    {
        const Speaking speaking(es);
        EXPECT_EQ(locale::day_month(noon(0)), "27 dic");
        EXPECT_EQ(locale::time_of_day(noon(0, 22, 15)), "22:15");
    }
    {
        const Speaking speaking(pt);
        EXPECT_EQ(locale::day_month(noon(0)), "27 de dez.");
    }
    {
        const Speaking speaking(ar);
        EXPECT_EQ(locale::day_month(noon(0)), "27 ديسمبر");
        EXPECT_EQ(locale::updated(noon(-2), now),
                  std::string("آخر تحديث: ") + kFsi + "25 ديسمبر" + kPdi);
    }
    const Speaking speaking(he);
    EXPECT_EQ(locale::day_month(noon(0)), "27 בדצמ׳");
}

std::filesystem::path interface_sources()
{
    std::error_code error;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", error);
    // opengl-ui/build/tests/tv_tests
    for (const auto &candidate : {exe.parent_path().parent_path().parent_path() / "src/tv",
                                  std::filesystem::path("opengl-ui/src/tv")})
        if (std::filesystem::is_directory(candidate, error))
            return candidate;
    return {};
}

TEST(Dates, NoIsoAndNoUtcAnywhere)
{
    const auto sources = interface_sources();
    ASSERT_FALSE(sources.empty());
    // A shown date as ISO, or a "UTC" label; the catch-up URL's "%Y-%m-%d:%H-%M" is the
    // provider's and the XMLTV zone parse compares "UTC" as a value.
    const std::regex shown(R"(%Y-%m-%d[" ]|[ (]UTC[")])");
    unsigned scanned = 0;
    for (const auto &file : std::filesystem::directory_iterator(sources))
    {
        const auto extension = file.path().extension();
        if (extension != ".cpp" && extension != ".hpp" && extension != ".inc")
            continue;
        ++scanned;
        const auto text = read(file.path());
        std::smatch match;
        EXPECT_FALSE(std::regex_search(text, match, shown))
            << file.path().filename() << ": " << match.str();
    }
    EXPECT_GT(scanned, 100u);
}

// A date joined into a line that starts with Latin text keeps its own order in RTL.
TEST(Locale, ASearchResultsDateIsIsolated)
{
    ptv::Model::SearchResult result;
    result.kind = ptv::Model::SearchResult::Kind::programme;
    result.detail = "Channel 01";
    result.source_name = "Demo playlist";
    result.programme_start = noon(2, 5);
    EXPECT_EQ(ptv::search_result_line(result), "Demo playlist · Channel 01 · 29 Dec  05:00");
    {
        const Speaking speaking(ar);
        EXPECT_EQ(ptv::search_result_line(result),
                  std::string("Demo playlist · Channel 01 · ") + kFsi + "29 ديسمبر  05:00" + kPdi);
    }
    {
        const Speaking speaking(he);
        EXPECT_EQ(ptv::search_result_line(result),
                  std::string("Demo playlist · Channel 01 · ") + kFsi + "29 בדצמ׳  05:00" + kPdi);
    }
    // The drawn text keeps the isolates though the face has no glyph for them.
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    hui::gfx::Font font;
    ASSERT_TRUE(font.load(read(std::string(std::getenv("KIT_FONTS")) + "/inter-regular.huifont")));
    {
        const Speaking speaking(ar);
        const auto line = ptv::search_result_line(result);
        EXPECT_EQ(ptv::readable(hui::ui::FontRef{&font, 0}, line),
                  std::string("Demo playlist · Channel 01 · ") + kFsi + "29 ديسمبر 05:00" + kPdi);
    }
    result.kind = ptv::Model::SearchResult::Kind::channel;
    EXPECT_EQ(ptv::search_result_line(result), "Demo playlist · Channel 01");
    EXPECT_EQ(locale::isolate("10:42"), "10:42");
}

TEST(Duration, IsOneWholePhrase)
{
    EXPECT_EQ(locale::duration(0), "0 min");
    EXPECT_EQ(locale::duration(25), "25 min");
    EXPECT_EQ(locale::duration(60), "1 h");
    EXPECT_EQ(locale::duration(85), "1 h 25 min");
    EXPECT_EQ(locale::duration(180), "3 h");
    {
        const Speaking speaking(de);
        EXPECT_EQ(locale::duration(85), "1 Std. 25 Min.");
        EXPECT_EQ(locale::duration(45), "45 Min.");
    }
    const Speaking speaking(nl);
    EXPECT_EQ(locale::duration(120), "2 u");
}

TEST(Status, ModelCountsAreFormattedByThePresenter)
{
    using ptv::ModelStatus;
    using ptv::say;
    using ptv::VodStatus;
    EXPECT_EQ(ptv::status_text(say(ModelStatus::channel_count, {"55214"})), "55,214 channels");
    EXPECT_EQ(ptv::status_text(say(ModelStatus::channel_count, {"1"})), "1 channel");
    EXPECT_EQ(ptv::status_text(say(ModelStatus::showing_first, {"200000"})),
              "Showing the first 200,000 channels.");
    EXPECT_EQ(ptv::status_text(
                  say(ModelStatus::detail_saved, {"12886"}, {say(ModelStatus::source_playlist)})),
              "12,886 channels from your playlist.");
    EXPECT_EQ(ptv::status_text(say(ModelStatus::update_failed_detail, {"12886"},
                                   {say(ModelStatus::problem_timeout)})),
              "The server took too long to answer. Showing the 12,886 channels saved on this "
              "console.");
    EXPECT_EQ(ptv::status_text(VodStatus::saving_films, {"203000"}), "Saving 203,000 films…");
    EXPECT_EQ(ptv::status_text(VodStatus::saving_shows, {"1"}), "Saving 1 TV show…");
    EXPECT_EQ(ptv::status_text(VodStatus::downloading_films_count, {"12000"}),
              "Downloading films: 12,000 so far");
    EXPECT_EQ(ptv::status_text(VodStatus::first_titles, {"50000"}),
              "The first 50,000 titles of a longer list");
    {
        const Speaking speaking(de);
        EXPECT_EQ(ptv::status_text(say(ModelStatus::channel_count, {"55214"})), "55.214 Sender");
        EXPECT_EQ(ptv::status_text(VodStatus::saving_films, {"203000"}),
                  "203.000 Filme werden gespeichert…");
    }
    {
        const Speaking speaking(es);
        EXPECT_EQ(ptv::status_text(VodStatus::saving_films, {"203000"}),
                  "Guardando 203.000 películas…");
        EXPECT_EQ(ptv::status_text(VodStatus::saving_films, {"2030"}), "Guardando 2030 películas…");
    }
    // Not digits: as it is, never as a wrong number.
    EXPECT_EQ(ptv::status_text(say(ModelStatus::channel_count, {"12,886"})), "12,886 channels");
    EXPECT_EQ(ptv::status_text(VodStatus::first_titles, {"many"}),
              "The first many titles of a longer list");
    const Speaking speaking(ar);
    EXPECT_EQ(ptv::status_text(VodStatus::saving_films, {"203000"}),
              std::string("جارٍ حفظ ") + kFsi + "203,000" + kPdi + " فيلم…");
}
} // namespace
