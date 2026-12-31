// ProsperoTV - Tests of the inline and empty states, the load timer and progress.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/messages.hpp"
#include "tv/model.hpp"
#include "tv/widgets/empty_state.hpp"
#include "tv/widgets/load_timer.hpp"
#include "tv/widgets/progress.hpp"

#include <gtest/gtest.h>

#include <string>

namespace
{
using ptv::InlineState;
using ptv::ListKind;
using ptv::ListState;
using ptv::Messages;
using ptv::MessageState;
using ptv::widgets::EmptyAction;
using ptv::widgets::EmptyKind;
using ptv::widgets::LoadStage;
using ptv::widgets::LoadTimer;
using Show = InlineState::Show;

constexpr std::uint64_t kStart = 50'000;

// A list in place, with nothing narrowing it.
ListState shown(ListKind kind = ListKind::channels)
{
    ListState list;
    list.kind = kind;
    list.source = "Home server";
    list.has_list = true;
    list.items = true;
    return list;
}

InlineState at(const ListState &list, std::uint64_t now_ms)
{
    MessageState state;
    Messages messages(state);
    messages.update({}, now_ms);
    return messages.inline_for(list);
}

} // namespace

// The state table: each of the five, and the two folded into them.
TEST(Empty, TheRightOneOfFive)
{
    struct Row
    {
        const char *name;
        ListState list;
        EmptyKind kind;
        EmptyAction action;
        std::string title;
        std::string hint;
    };
    std::vector<Row> rows;
    auto list = shown();
    list.any_source = false;
    rows.push_back({"no source", list, EmptyKind::no_source, EmptyAction::add_source,
                    "Add a source to start watching", ""});
    list = shown();
    list.all_off = true;
    rows.push_back({"all off", list, EmptyKind::all_off, EmptyAction::go_to_sources,
                    "All your sources are off", ""});
    list = shown(ListKind::movies);
    list.has_list = list.items = false;
    rows.push_back({"no list", list, EmptyKind::no_list, EmptyAction::try_again,
                    "Couldn't get Home server's movies", ""});
    list = shown(ListKind::movies);
    list.items = false;
    list.source_has_none = true;
    rows.push_back(
        {"no films", list, EmptyKind::no_list, EmptyAction::none, "Home server has no movies", ""});
    list = shown();
    list.items = false;
    list.query = "xyz";
    rows.push_back({"no results", list, EmptyKind::no_results, EmptyAction::none,
                    "No results for \xe2\x80\x9cxyz\xe2\x80\x9d", "Check the spelling"});
    list = shown();
    list.items = false;
    list.filtered = true;
    rows.push_back({"filtered", list, EmptyKind::filtered, EmptyAction::clear_filters,
                    "Nothing here with these filters", ""});
    list = shown();
    list.items = false;
    list.favorites = true;
    rows.push_back({"no favorites", list, EmptyKind::filtered, EmptyAction::none,
                    "No favorites yet", "Press Square on a channel to add it"});
    list = shown();
    list.has_list = list.items = false;
    list.cancelled = true;
    rows.push_back({"cancelled", list, EmptyKind::no_list, EmptyAction::try_again,
                    "Not refreshed yet", ""});
    list = shown();
    list.items = false;
    list.watched = true;
    rows.push_back({"nothing watched", list, EmptyKind::filtered, EmptyAction::none,
                    "Nothing watched yet", "Channels you watch show here"});
    list = shown();
    list.items = false;
    list.favorites = list.filtered = true;
    rows.push_back({"favorites filtered", list, EmptyKind::filtered, EmptyAction::clear_filters,
                    "Nothing here with these filters", ""});
    list = shown(ListKind::movies);
    list.items = false; // an empty category, or parental controls: nothing to clear
    rows.push_back(
        {"nothing set", list, EmptyKind::filtered, EmptyAction::none, "Nothing in this list", ""});
    list = shown(ListKind::episodes);
    list.has_list = list.items = false;
    rows.push_back({"no episodes", list, EmptyKind::no_list, EmptyAction::try_again,
                    "Couldn't get the episodes", ""});
    list = shown(ListKind::episodes);
    list.items = false;
    list.source_has_none = true;
    rows.push_back({"none of the episodes", list, EmptyKind::no_list, EmptyAction::none,
                    "This series has no episodes", ""});
    for (const auto &row : rows)
    {
        const auto state = at(row.list, kStart);
        ASSERT_EQ(state.show, Show::empty) << row.name;
        EXPECT_EQ(state.empty.kind, row.kind) << row.name;
        EXPECT_EQ(state.empty.action, row.action) << row.name;
        EXPECT_EQ(state.empty.title, row.title) << row.name;
        EXPECT_EQ(state.empty.hint, row.hint) << row.name;
        EXPECT_EQ(state.empty.button.empty(), row.action == EmptyAction::none) << row.name;
    }
    // A list with something in it is the list.
    EXPECT_EQ(at(shown(), kStart).show, Show::list);
}

TEST(LoadTimer, SkeletonThenBarAfterTenSeconds)
{
    EXPECT_EQ(LoadTimer::stage(std::nullopt, kStart), LoadStage::none);
    EXPECT_EQ(LoadTimer::stage(kStart, kStart + 999), LoadStage::none);
    EXPECT_EQ(LoadTimer::stage(kStart, kStart + 1000), LoadStage::waiting);
    EXPECT_EQ(LoadTimer::stage(kStart, kStart + 9999), LoadStage::waiting);
    EXPECT_EQ(LoadTimer::stage(kStart, kStart + 10'000), LoadStage::long_wait);

    auto list = shown(ListKind::series);
    list.has_list = list.items = false;
    list.loading_since = kStart;
    list.downloading = true;
    EXPECT_EQ(at(list, kStart + 500).show, Show::nothing);
    EXPECT_EQ(at(list, kStart + 4000).show, Show::skeleton);
    const auto bar = at(list, kStart + 12'000);
    ASSERT_EQ(bar.show, Show::progress);
    EXPECT_EQ(bar.progress.label, "Getting series");
    EXPECT_EQ(bar.progress.cancel, "Cancel");
    EXPECT_FALSE(bar.progress.fraction); // no size known: no time left, an endless bar
    EXPECT_TRUE(bar.progress.detail.empty());
    list.so_far = 12'000;
    EXPECT_EQ(at(list, kStart + 12'000).progress.detail, "12,000 so far");
    // Every language words the bar, its count and Cancel.
    for (unsigned language = 2; language <= 9; ++language)
    {
        ptv::set_interface_language(language);
        const auto worded = at(list, kStart + 12'000).progress;
        EXPECT_NE(worded.label, "Getting series") << language;
        EXPECT_NE(worded.cancel, "Cancel") << language;
        EXPECT_EQ(worded.detail.find("so far"), std::string::npos) << language;
    }
    ptv::set_interface_language(1);
    // A saved list being read has nothing to cancel.
    list.downloading = false;
    EXPECT_TRUE(at(list, kStart + 12'000).progress.cancel.empty());
    list.kind = ListKind::episodes;
    EXPECT_EQ(at(list, kStart + 12'000).progress.label, "Getting episodes");
}

TEST(LoadTimer, NeverEmptyWhileLoading)
{
    // A search, a filter, Favorites or a source with nothing: none is said while the list comes.
    for (int variant = 0; variant < 5; ++variant)
    {
        auto list = shown(ListKind::movies);
        list.items = false;
        list.has_list = variant != 0;
        list.query = variant == 1 ? "xyz" : "";
        list.filtered = variant == 2;
        list.favorites = variant == 3;
        list.source_has_none = variant == 4;
        list.loading_since = kStart;
        for (std::uint64_t ms : {0u, 999u, 1000u, 9000u, 10'000u, 600'000u})
            EXPECT_NE(at(list, kStart + ms).show, Show::empty) << variant << " at " << ms;
        // Saved content shows, whatever is on its way.
        list.items = true;
        EXPECT_EQ(at(list, kStart + 20'000).show, Show::list) << variant;
    }
    // No source and every source off say so at once: there is nothing to wait for.
    auto list = shown();
    list.items = false;
    list.loading_since = kStart;
    list.any_source = false;
    EXPECT_EQ(at(list, kStart + 2000).empty.kind, EmptyKind::no_source);
}

TEST(Progress, NeverGoesBackwards)
{
    ptv::widgets::ProgressHold hold;
    EXPECT_EQ(hold.take(kStart, std::uint64_t{4000}), 4000u);
    // The job's own count starts again for its save: the shown count stays.
    EXPECT_EQ(hold.take(kStart, std::uint64_t{100}), 4000u);
    EXPECT_EQ(hold.take(kStart, std::uint64_t{5000}), 5000u);
    EXPECT_FLOAT_EQ(hold.take(kStart, 0.6f), 0.6f);
    EXPECT_FLOAT_EQ(hold.take(kStart, 0.2f), 0.6f);
    EXPECT_FLOAT_EQ(hold.take(kStart, 2.0f), 1.0f);
    // The next job is a new bar.
    EXPECT_EQ(hold.take(kStart + 1, std::uint64_t{10}), 10u);
    EXPECT_FLOAT_EQ(hold.take(kStart + 1, 0.1f), 0.1f);
}

TEST(Partial, NamesTheSourceAndWhatIsMissing)
{
    EXPECT_EQ(Messages::partial(ListKind::movies, "Home server").text, "Home server's movies aren't in yet");
    EXPECT_EQ(Messages::partial(ListKind::series, "Home server").text, "Home server's series aren't in yet");
    EXPECT_EQ(Messages::partial(ListKind::channels, "Home server").text,
              "Home server's channels aren't in yet");
    EXPECT_FALSE(Messages::partial(ListKind::movies, "Home server").problem);
}
