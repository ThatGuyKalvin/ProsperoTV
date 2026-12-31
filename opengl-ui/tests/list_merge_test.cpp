// ProsperoTV - The k-way merge of store pages: order, waiting lanes, seeks and the focus.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "tv/list_merge.hpp"
#include "tv/source_store.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace
{
using namespace ptv;
using store::Key;
using store::Page;
using store::Read;

struct Row
{
    std::string fold, id;
};
using Lanes = std::vector<merge::Lane<Row>>;
using Out = merge::Out<Row>;
using Seen = std::tuple<std::string, std::string, std::size_t>; // fold, id, lane

// One source's list, read as the store reads it: rows after a key, in (fold, id) order.
struct Source
{
    std::vector<Row> rows;
    std::deque<Read> faults; // the next reads' states
    unsigned reads = 0;
    unsigned empty = 0; // the next ok reads that give no rows, and more
    bool cut = false;   // its pages say partial, as a search's that stopped early

    void sort()
    {
        std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b)
                  { return std::tie(a.fold, a.id) < std::tie(b.fold, b.id); });
    }
    Page<Row> read(const Key &after, unsigned limit)
    {
        ++reads;
        Page<Row> page;
        page.next = after;
        page.state = Read::ok;
        if (!faults.empty())
        {
            page.state = faults.front();
            faults.pop_front();
            if (page.state != Read::ok)
                return page;
        }
        page.partial = cut;
        if (empty > 0)
        {
            --empty;
            page.more = true;
            return page;
        }
        auto at =
            std::find_if(rows.begin(), rows.end(), [&](const Row &row)
                         { return std::tie(row.fold, row.id) > std::tie(after.fold, after.id); });
        for (; at != rows.end() && page.rows.size() < limit; ++at)
            page.rows.push_back(*at);
        page.more = at != rows.end();
        if (!page.rows.empty())
            page.next = {page.rows.back().fold, page.rows.back().id};
        return page;
    }
};

Lanes lanes_for(std::size_t count, const merge::Mark &mark = {})
{
    Lanes lanes(count);
    merge::start(std::span(lanes), mark);
    return lanes;
}
std::span<merge::Lane<Row>> all(Lanes &lanes)
{
    return std::span(lanes);
}
void refill(std::vector<Source> &sources, Lanes &lanes, const Out &out, unsigned page)
{
    for (const auto at : out.refill)
        merge::take(lanes[at], sources[at].read(lanes[at].next, page));
}
std::vector<Seen> seen(const Out &out)
{
    std::vector<Seen> rows;
    for (const auto &[lane, row] : out.rows)
        rows.emplace_back(row.fold, row.id, lane);
    return rows;
}
// Pages until the end; `between` runs after each page.
std::vector<Seen> drain(std::vector<Source> &sources, Lanes &lanes, unsigned limit = 4,
                        unsigned page = 3, const std::function<void(const Out &)> &between = {})
{
    std::vector<Seen> rows;
    for (int pages = 0; pages < 100000; ++pages)
    {
        const auto out = merge::next_page(all(lanes), limit);
        for (auto &row : seen(out))
            rows.push_back(std::move(row));
        if (between)
            between(out);
        if (!out.more)
            return rows;
        EXPECT_FALSE(out.rows.empty() && out.refill.empty()) << "stuck";
        refill(sources, lanes, out, page);
    }
    ADD_FAILURE() << "the pages never end";
    return rows;
}
std::vector<Seen> reference(const std::vector<Source> &sources)
{
    std::vector<Seen> rows;
    for (std::size_t lane = 0; lane < sources.size(); ++lane)
        for (const auto &row : sources[lane].rows)
            rows.emplace_back(row.fold, row.id, lane);
    std::sort(rows.begin(), rows.end());
    return rows;
}
bool increasing(const std::vector<Seen> &rows)
{
    return std::adjacent_find(rows.begin(), rows.end(), std::greater_equal<>()) == rows.end();
}
Source source(std::vector<Row> rows)
{
    Source made{std::move(rows), {}, 0, 0, false};
    made.sort();
    return made;
}

TEST(Merge, OrderIsFoldIdLane)
{
    std::vector<Source> sources{source({{"amber", "x"}, {"cedar", "y"}}),
                                source({{"amber", "x"}, {"birch", "z"}}),
                                source({{"amber", "w"}, {"amber", "x"}})};
    auto lanes = lanes_for(3);
    const std::vector<Seen> expected{{"amber", "w", 2}, {"amber", "x", 0}, {"amber", "x", 1},
                                     {"amber", "x", 2}, {"birch", "z", 1}, {"cedar", "y", 0}};
    EXPECT_EQ(drain(sources, lanes, 2, 1), expected);
    EXPECT_EQ(reference(sources), expected);
}

TEST(Merge, NeverEmitsPastAnUnreadLane)
{
    std::vector<Source> sources{
        source({{"a", "1"}, {"b", "1"}, {"c", "1"}, {"d", "1"}, {"e", "1"}}),
        source({{"c", "2"}, {"f", "2"}})};
    auto lanes = lanes_for(2);
    merge::take(lanes[0], sources[0].read({}, 50));
    auto out = merge::next_page(all(lanes), 50);
    EXPECT_TRUE(out.rows.empty()); // lane 1 might start with "a"
    EXPECT_EQ(out.refill, std::vector<std::size_t>{1});
    EXPECT_TRUE(out.more);

    merge::take(lanes[1], sources[1].read({}, 1)); // "c": its next row is after "c"
    out = merge::next_page(all(lanes), 50);
    const std::vector<Seen> first{{"a", "1", 0}, {"b", "1", 0}, {"c", "1", 0}, {"c", "2", 1}};
    EXPECT_EQ(seen(out), first);
    EXPECT_EQ(out.refill, std::vector<std::size_t>{1});

    merge::take(lanes[1], sources[1].read(lanes[1].next, 1));
    out = merge::next_page(all(lanes), 50);
    const std::vector<Seen> rest{{"d", "1", 0}, {"e", "1", 0}, {"f", "2", 1}};
    EXPECT_EQ(seen(out), rest);
    EXPECT_FALSE(out.more);
    EXPECT_TRUE(out.refill.empty());
}

TEST(Merge, BusyLaneIsSkippedAndRefilled)
{
    std::vector<Source> sources{source({{"a", "1"}, {"b", "1"}, {"d", "1"}, {"e", "1"}}),
                                source({{"a", "2"}, {"c", "2"}, {"f", "2"}})};
    auto lanes = lanes_for(2);
    merge::take(lanes[0], sources[0].read({}, 50));
    merge::take(lanes[1], sources[1].read({}, 1)); // "a"
    sources[1].faults = {Read::busy, Read::busy};
    merge::take(lanes[1], sources[1].read(lanes[1].next, 1));
    EXPECT_EQ(lanes[1].state, Read::busy);

    // Its buffered row goes, then nothing past its `next`; it is named until it reads.
    auto out = merge::next_page(all(lanes), 50);
    const std::vector<Seen> first{{"a", "1", 0}, {"a", "2", 1}};
    EXPECT_EQ(seen(out), first);
    EXPECT_EQ(out.refill, std::vector<std::size_t>{1});
    merge::take(lanes[1], sources[1].read(lanes[1].next, 1));
    out = merge::next_page(all(lanes), 50);
    EXPECT_TRUE(out.rows.empty());
    EXPECT_EQ(out.refill, std::vector<std::size_t>{1});
    EXPECT_EQ(lanes[1].tries, 2u);

    auto rows = first;
    for (auto &row : drain(sources, lanes, 2, 1))
        rows.push_back(std::move(row));
    EXPECT_EQ(rows, reference(sources));
    EXPECT_EQ(lanes[1].tries, 0u);
}

TEST(Merge, AMissingLaneIsNotAnEndedOne)
{
    std::vector<Source> sources{source({{"a", "1"}, {"c", "1"}}), source({{"b", "2"}})};
    auto lanes = lanes_for(2);
    merge::take(lanes[0], sources[0].read({}, 50));
    for (const auto state : {Read::busy, Read::stale, Read::failed, Read::memory, Read::cancelled})
    {
        sources[1].faults = {state};
        merge::take(lanes[1], sources[1].read(lanes[1].next, 50));
        const auto out = merge::next_page(all(lanes), 50);
        EXPECT_TRUE(out.rows.empty()) << static_cast<int>(state);
        EXPECT_TRUE(out.more);
        EXPECT_EQ(out.refill, std::vector<std::size_t>{1});
    }
    // No such list: that lane has no rows, and the rest goes.
    sources[1].faults = {Read::none};
    merge::take(lanes[1], sources[1].read(lanes[1].next, 50));
    const auto out = merge::next_page(all(lanes), 50);
    const std::vector<Seen> rows{{"a", "1", 0}, {"c", "1", 0}};
    EXPECT_EQ(seen(out), rows);
    EXPECT_FALSE(out.more);
}

TEST(Merge, AStaleLaneRecoversWithNoRowLostOrRepeated)
{
    std::vector<Source> sources;
    for (std::size_t lane = 0; lane < 3; ++lane)
    {
        std::vector<Row> rows;
        for (int i = 0; i < 30; ++i)
            rows.push_back({"t" + std::to_string(10 + (i * 7 + static_cast<int>(lane)) % 40),
                            "n" + std::to_string(i)});
        sources.push_back(source(rows));
    }
    const auto expected = reference(sources);
    auto lanes = lanes_for(3);
    int page = 0;
    const auto rows = drain(sources, lanes, 3, 4,
                            [&](const Out &)
                            {
                                if (++page == 4) // stale for three reads, its buffer dropped
                                    sources[1].faults = {Read::stale, Read::stale, Read::stale};
                            });
    EXPECT_TRUE(sources[1].faults.empty());
    EXPECT_EQ(rows, expected);
}

TEST(Merge, AStaleLaneResavedMeanwhileGoesOnFromItsPlace)
{
    std::vector<Source> sources{source({{"b", "1"}, {"d", "1"}, {"f", "1"}, {"h", "1"}}),
                                source({{"a", "2"}, {"c", "2"}, {"e", "2"}, {"g", "2"}})};
    auto lanes = lanes_for(2);
    auto out = merge::next_page(all(lanes), 2);
    refill(sources, lanes, out, 2);
    out = merge::next_page(all(lanes), 2); // a, b; (c, 2) stays buffered
    ASSERT_EQ(out.rows.size(), 2u);
    ASSERT_EQ(lanes[1].buffered.size(), 1u);
    sources[1].faults = {Read::stale};
    merge::take(lanes[1], sources[1].read(lanes[1].next, 2));
    EXPECT_TRUE(lanes[1].buffered.empty());
    EXPECT_EQ(lanes[1].next.fold, "a"); // back to the last row it showed
    // Saved again: a row before the place (not shown now), one after, and one gone.
    sources[1].rows = {{"a", "2"}, {"b", "0"}, {"c", "2"}, {"cc", "2"}, {"g", "2"}};
    sources[1].sort();
    std::vector<Seen> rows = seen(out);
    for (auto &row : drain(sources, lanes, 3, 2))
        rows.push_back(std::move(row));
    const std::vector<Seen> expected{{"a", "2", 1}, {"b", "1", 0}, {"c", "2", 1}, {"cc", "2", 1},
                                     {"d", "1", 0}, {"f", "1", 0}, {"g", "2", 1}, {"h", "1", 0}};
    EXPECT_EQ(rows, expected);
}

TEST(Merge, AFailingLaneIsDroppedOnlyAfterItsTriesAndComesBack)
{
    std::vector<Source> sources{source({{"a", "1"}, {"c", "1"}, {"e", "1"}}),
                                source({{"b", "2"}, {"d", "2"}})};
    const merge::Mark window = merge::seek("", "", 0, 2);
    auto lanes = lanes_for(2, window);
    merge::take(lanes[0], sources[0].read({}, 50));
    sources[1].faults.assign(merge::kMostTries, Read::failed);
    for (unsigned i = 0; i < merge::kMostTries; ++i)
    {
        EXPECT_FALSE(merge::drop_lane(all(lanes), 1));
        merge::take(lanes[1], sources[1].read(lanes[1].next, 50));
        EXPECT_TRUE(merge::next_page(all(lanes), 50).rows.empty());
    }
    ASSERT_TRUE(merge::drop_lane(all(lanes), 1));
    auto out = merge::next_page(all(lanes), 50);
    const std::vector<Seen> alone{{"a", "1", 0}, {"c", "1", 0}, {"e", "1", 0}};
    EXPECT_EQ(seen(out), alone);
    EXPECT_TRUE(out.partial);
    EXPECT_EQ(out.dropped, std::vector<std::size_t>{1});
    EXPECT_TRUE(out.refill.empty());
    EXPECT_TRUE(out.more); // the dropped lane is still to be retried
    // Its rows before the floor are left out: its Mark doesn't read them again.
    EXPECT_EQ(out.mark.after[1].fold, "e");

    merge::take(lanes[1], sources[1].read(lanes[1].next, 50)); // it reads again
    out = merge::next_page(all(lanes), 50);
    EXPECT_TRUE(out.restart);
    EXPECT_TRUE(out.rows.empty());
    EXPECT_TRUE(out.mark.after.empty());
    merge::start(all(lanes), window);
    EXPECT_EQ(drain(sources, lanes), reference(sources));
}

TEST(Merge, KeysetContinuesAcrossAFlip)
{
    std::vector<Source> sources{source({{"b", "1"}, {"d", "1"}, {"f", "1"}, {"h", "1"}}),
                                source({{"a", "2"}, {"e", "2"}, {"i", "2"}})};
    auto lanes = lanes_for(2);
    int page = 0;
    const auto rows =
        drain(sources, lanes, 3, 2,
              [&](const Out &)
              {
                  if (++page != 2)
                      return;
                  // A new generation of lane 0, read on from the same keys.
                  sources[0].rows = {{"a", "0"}, {"b", "1"}, {"g", "1"}, {"h", "1"}, {"j", "1"}};
                  sources[0].sort();
              });
    // Before the place (a, 0) is not shown, and (f, 1) went.
    const std::vector<Seen> expected{{"a", "2", 1}, {"b", "1", 0}, {"d", "1", 0}, {"e", "2", 1},
                                     {"g", "1", 0}, {"h", "1", 0}, {"i", "2", 1}, {"j", "1", 0}};
    EXPECT_EQ(rows, expected);
}

TEST(Merge, ReadsOnFromANextPageMark)
{
    std::vector<Source> sources{source({{"a", "1"}, {"c", "1"}, {"c", "2"}, {"f", "1"}}),
                                source({{"b", "2"}, {"c", "2"}, {"d", "2"}, {"g", "2"}}),
                                source({{"c", "2"}, {"e", "3"}})};
    for (unsigned limit = 1; limit < 8; ++limit)
    {
        auto lanes = lanes_for(3);
        std::vector<Seen> rows;
        merge::Mark mark;
        while (rows.size() < 4)
        {
            const auto out = merge::next_page(all(lanes), limit);
            for (auto &row : seen(out))
                rows.push_back(std::move(row));
            mark = out.mark;
            refill(sources, lanes, out, 2);
        }
        // As the Ring does: fresh lanes from the Mark the last page gave.
        auto again = lanes_for(3, mark);
        for (auto &row : drain(sources, again, limit, 2))
            rows.push_back(std::move(row));
        EXPECT_EQ(rows, reference(sources)) << limit;
    }
}

TEST(Merge, ChangedRestartsTheWindow)
{
    std::vector<Source> sources{source({{"a", "1"}, {"c", "1"}}), source({{"b", "2"}})};
    auto lanes = lanes_for(2);
    merge::take(lanes[0], sources[0].read({}, 50));
    sources[1].faults = {Read::changed};
    merge::take(lanes[1], sources[1].read({}, 50));
    const auto out = merge::next_page(all(lanes), 50);
    EXPECT_TRUE(out.restart);
    EXPECT_TRUE(out.more);
    EXPECT_TRUE(out.rows.empty());
    EXPECT_TRUE(out.mark.after.empty());
    EXPECT_EQ(lanes[1].tries, 0u);
    merge::start(all(lanes), {});
    EXPECT_EQ(drain(sources, lanes), reference(sources));
}

TEST(Merge, CancelledIsNotATry)
{
    std::vector<Source> sources{source({{"a", "1"}})};
    auto lanes = lanes_for(1);
    sources[0].faults = {Read::failed, Read::cancelled, Read::cancelled, Read::busy};
    for (int i = 0; i < 4; ++i)
        merge::take(lanes[0], sources[0].read({}, 50));
    EXPECT_EQ(lanes[0].tries, 2u);
    EXPECT_EQ(merge::next_page(all(lanes), 50).refill, std::vector<std::size_t>{0});
}

TEST(Merge, ASearchPageLeftShortOrWithoutAListMakesThePagePartial)
{
    auto lanes = lanes_for(2);
    Page<Row> cut;
    cut.state = Read::ok;
    cut.rows = {{"a", "1"}};
    cut.next = {"b", ""}; // it looked as far as "b"
    cut.more = cut.partial = true;
    merge::take(lanes[0], std::move(cut));
    Page<Row> other;
    other.state = Read::ok;
    other.rows = {{"c", "2"}};
    other.stale = store::mask(store::Kind::series);
    merge::take(lanes[1], std::move(other));
    auto out = merge::next_page(all(lanes), 50);
    EXPECT_TRUE(out.partial);
    EXPECT_EQ(seen(out), std::vector<Seen>({{"a", "1", 0}}));

    Page<Row> rest;
    rest.state = Read::ok;
    rest.next = {"z", ""};
    merge::take(lanes[0], std::move(rest));
    out = merge::next_page(all(lanes), 50);
    EXPECT_TRUE(out.partial); // lane 1's page still left a list out
    Page<Row> whole;
    whole.state = Read::ok;
    merge::take(lanes[1], std::move(whole));
    out = merge::next_page(all(lanes), 50);
    EXPECT_FALSE(out.partial);
}

TEST(Merge, FocusFoundAgainById)
{
    std::vector<Source> sources{source({{"apple", "a1"}, {"maple", "m1"}, {"zebra", "z1"}}),
                                source({{"lark", "l7"}, {"moss", "8"}, {"yew", "y9"}})};
    const auto window = merge::seek("l", "", 0, 2);
    auto lanes = lanes_for(2, window);
    auto out = merge::next_page(all(lanes), 50);
    refill(sources, lanes, out, 50);
    out = merge::next_page(all(lanes), 50);
    ASSERT_EQ(merge::find_again(out, 1, "8", "moss"), std::optional<std::size_t>(2));

    // Renamed by the provider: found by its id, at its new place.
    sources[1].rows = {{"lark", "l7"}, {"nettle", "8"}, {"yew", "y9"}};
    merge::start(all(lanes), window);
    out = merge::next_page(all(lanes), 50);
    refill(sources, lanes, out, 50);
    out = merge::next_page(all(lanes), 50);
    const auto at = merge::find_again(out, 1, "8", "moss");
    ASSERT_TRUE(at);
    EXPECT_EQ(out.rows[*at].second.fold, "nettle");
    EXPECT_EQ(out.rows[*at].first, 1u);
    // The same id in another lane is another row.
    EXPECT_EQ(merge::find_again(out, 0, "m1", "maple"), std::optional<std::size_t>(1));
    EXPECT_EQ(merge::find_again(out, 1, "m1", "maple"), std::optional<std::size_t>(2));
}

TEST(Merge, FocusGoneMovesToNext)
{
    std::vector<Source> sources{source({{"fern", "f1"}, {"reed", "r1"}}), // (moss, m1) went
                                source({{"moss", "m2"}, {"pine", "p2"}})};
    auto lanes = lanes_for(2);
    auto out = merge::next_page(all(lanes), 50);
    refill(sources, lanes, out, 50);
    out = merge::next_page(all(lanes), 50);
    auto at = merge::find_again(out, 0, "m1", "moss"); // the next row: (moss, m2, 1)
    ASSERT_TRUE(at);
    EXPECT_EQ(seen(out)[*at], Seen("moss", "m2", 1));
    at = merge::find_again(out, 1, "m3", "moss"); // after (moss, m3, 1): (pine, p2, 1)
    ASSERT_TRUE(at);
    EXPECT_EQ(seen(out)[*at], Seen("pine", "p2", 1));
    EXPECT_FALSE(merge::find_again(out, 0, "z9", "zz")); // nothing after it on this page
}

TEST(Merge, SeekStartsAtThePlace)
{
    std::vector<Source> sources{source({{"m", "1"}, {"m", "3"}, {"n", "1"}}),
                                source({{"l", "1"}, {"m", "2"}, {"m", "3"}, {"o", "1"}})};
    auto lanes = lanes_for(2, merge::seek("m", "3", 1, 2));
    const std::vector<Seen> expected{{"m", "3", 1}, {"n", "1", 0}, {"o", "1", 1}};
    EXPECT_EQ(drain(sources, lanes, 1, 1), expected);
}

TEST(Merge, RingKeepsTheLastEight)
{
    merge::Ring ring;
    for (int i = 0; i < 11; ++i)
        ring.keep(merge::seek("f" + std::to_string(i), "", 0, 1));
    EXPECT_EQ(ring.size(), merge::Ring::kMost);
    for (int i = 10; i >= 3; --i)
    {
        const auto mark = ring.back();
        ASSERT_TRUE(mark);
        EXPECT_EQ(mark->from.fold, "f" + std::to_string(i));
    }
    EXPECT_FALSE(ring.back());
}

TEST(Merge, ShorterDropsWholeCharacters)
{
    EXPECT_EQ(merge::shorter("ab\xc3\xa9", 1), "ab");
    EXPECT_EQ(merge::shorter("ab\xc3\xa9", 2), "a");
    EXPECT_EQ(merge::shorter("a\xe2\x82\xac", 1), "a");
    EXPECT_EQ(merge::shorter("ab", 5), "");
    EXPECT_EQ(merge::shorter("", 1), "");
}

// Up to `limit` rows from where the lanes stand, and the Mark after them.
std::pair<std::vector<Seen>, merge::Mark> fill(std::vector<Source> &sources, Lanes &lanes,
                                               unsigned limit)
{
    std::vector<Seen> rows;
    merge::Mark mark;
    for (int reads = 0; reads < 10000; ++reads)
    {
        const auto out = merge::next_page(all(lanes), limit - static_cast<unsigned>(rows.size()));
        for (auto &row : seen(out))
            rows.push_back(std::move(row));
        mark = out.mark;
        if (!out.more || rows.size() == limit)
            break;
        refill(sources, lanes, out, 5);
    }
    return {rows, mark};
}
// ScrollUp's rows just before `first`, and how many seeks it took.
std::pair<std::vector<Seen>, merge::Mark> above(std::vector<Source> &sources, const Seen &first,
                                                unsigned limit, unsigned *seeks,
                                                bool *partial = nullptr, unsigned page = 5)
{
    const auto &[fold, id, lane] = first;
    merge::ScrollUp<Row> up({fold, id}, lane, sources.size(), limit);
    auto lanes = lanes_for(sources.size(), up.mark());
    for (int reads = 0; reads < 100000; ++reads)
    {
        auto out = merge::next_page(all(lanes), 50);
        const auto refills = out;
        const auto step = up.add(std::move(out));
        if (step == merge::ScrollUp<Row>::Step::done)
        {
            Out shown;
            shown.rows = up.rows;
            if (partial)
                *partial = up.partial;
            return {seen(shown), up.start};
        }
        if (step == merge::ScrollUp<Row>::Step::again)
        {
            ++*seeks;
            merge::start(all(lanes), up.mark());
        }
        else
            refill(sources, lanes, refills, page);
    }
    ADD_FAILURE() << "it never ends";
    return {};
}

TEST(Merge, ScrollUpPastTheRingReachesTheTopWithUniqueFolds)
{
    std::mt19937 random(7);
    const char *words[] = {"harbor", "amber", "quiet", "\303\251clair", "fen", "road", "lantern"};
    std::vector<Source> sources(3);
    for (int i = 0; i < 150; ++i)
    {
        const auto word = [&] { return std::string(words[random() % 7]); };
        sources[random() % 3].rows.push_back(
            {word() + " " + word() + " " + std::to_string(i), "t" + std::to_string(i)});
    }
    for (auto &one : sources)
        one.sort();
    const auto expected = reference(sources);
    constexpr unsigned kLimit = 7;

    // Down to the end, keeping each page's start.
    merge::Ring ring;
    std::vector<std::vector<Seen>> pages;
    auto lanes = lanes_for(3);
    merge::Mark start;
    for (;;)
    {
        auto [rows, mark] = fill(sources, lanes, kLimit);
        if (rows.empty())
            break;
        ring.keep(start);
        pages.push_back(std::move(rows));
        start = std::move(mark);
    }
    ASSERT_GT(pages.size(), merge::Ring::kMost + 2);

    // Up again: the ring's pages read as they were, then ScrollUp's, to the top with no gaps.
    std::vector<Seen> up = pages.back();
    ring.back(); // the last page's own start
    for (std::size_t at = pages.size() - 1; auto mark = ring.back();)
    {
        auto again = lanes_for(3, *mark);
        auto rows = fill(sources, again, kLimit).first;
        ASSERT_EQ(rows, pages[--at]);
        up.insert(up.begin(), rows.begin(), rows.end());
    }
    unsigned seeks = 0, scrolls = 0;
    for (;; ++scrolls)
    {
        auto [rows, mark] = above(sources, up.front(), kLimit, &seeks);
        if (rows.empty())
            break;
        ASSERT_LE(rows.size(), kLimit);
        // Its Mark reads the same page again.
        auto again = lanes_for(3, mark);
        ASSERT_EQ(fill(sources, again, static_cast<unsigned>(rows.size())).first, rows);
        up.insert(up.begin(), rows.begin(), rows.end());
        ASSERT_LT(scrolls, 1000u);
    }
    EXPECT_EQ(up, expected);
    EXPECT_GT(scrolls, 5u);
    EXPECT_GT(seeks, 0u);
}

TEST(Merge, ScrollUpFromALetterReadsAboutTheLetterBefore)
{
    // 24 letters of 300 rows each over two lanes, all folds unique.
    std::vector<Source> sources(2);
    for (char letter = 'a'; letter <= 'x'; ++letter)
        for (int i = 0; i < 300; ++i)
            sources[static_cast<std::size_t>(i % 2)].rows.push_back(
                {std::string(1, letter) + "ane harbor " + std::to_string(1000 + i),
                 "t" + std::to_string(i)});
    for (auto &one : sources)
        one.sort();
    const auto expected = reference(sources);
    const auto first = std::find_if(expected.begin(), expected.end(),
                                    [](const Seen &row) { return std::get<0>(row)[0] == 'w'; });
    ASSERT_NE(first, expected.end());
    unsigned seeks = 0;
    const auto rows = above(sources, *first, 7, &seeks, nullptr, 50).first;
    EXPECT_EQ(rows, std::vector<Seen>(first - 7, first));
    // All above it is 6,600 rows: 132 reads of 50. The letter before is 300 rows: 6, and a read
    // a lane for each seek.
    EXPECT_LE(sources[0].reads + sources[1].reads, 6 + 2 * (seeks + 1));
    EXPECT_LE(seeks, 6u);

    // Fewer than `limit` in the letter before: earlier still, to fill the page.
    std::vector<Source> sparse{
        source(
            {{"apple 1", "1"}, {"apple 2", "2"}, {"apple 3", "3"}, {"birch", "4"}, {"cedar", "5"}}),
        source({{"apple 4", "6"}, {"birch 2", "7"}})};
    const std::vector<Seen> before{{"apple 2", "2", 0},
                                   {"apple 3", "3", 0},
                                   {"apple 4", "6", 1},
                                   {"birch", "4", 0},
                                   {"birch 2", "7", 1}};
    EXPECT_EQ(above(sparse, {"cedar", "5", 0}, 5, &seeks).first, before);
}

TEST(Merge, ScrollUpSaysWhenRowsMayBeMissing)
{
    std::vector<Source> sources{source({{"a", "1"}, {"b", "1"}}), source({{"a", "2"}})};
    unsigned seeks = 0;
    bool partial = true;
    EXPECT_EQ(above(sources, {"b", "1", 0}, 5, &seeks, &partial).first.size(), 2u);
    EXPECT_FALSE(partial);
    sources[1].cut = true;
    EXPECT_EQ(above(sources, {"b", "1", 0}, 5, &seeks, &partial).first.size(), 2u);
    EXPECT_TRUE(partial);
}

TEST(Merge, ScrollUpEndsWhenOnlyADroppedLaneIsLeft)
{
    // `first` is lane 1's, and lane 1 fails until it is dropped, in every seek.
    std::vector<Source> sources{source({{"a", "1"}, {"a", "2"}}), source({{"b", "1"}})};
    merge::ScrollUp<Row> up({"b", "1"}, 1, 2, 5);
    auto lanes = lanes_for(2, up.mark());
    auto step = merge::ScrollUp<Row>::Step::more;
    for (int pages = 0; pages < 10000 && step != merge::ScrollUp<Row>::Step::done; ++pages)
    {
        auto out = merge::next_page(all(lanes), 50);
        const auto refills = out.refill;
        step = up.add(std::move(out));
        if (step == merge::ScrollUp<Row>::Step::again)
        {
            merge::start(all(lanes), up.mark());
            continue;
        }
        for (const auto at : refills)
        {
            if (at == 1)
                sources[1].faults.push_back(Read::failed);
            merge::take(lanes[at], sources[at].read(lanes[at].next, 50));
            merge::drop_lane(all(lanes), 1);
        }
    }
    ASSERT_EQ(step, merge::ScrollUp<Row>::Step::done);
    Out shown;
    shown.rows = up.rows;
    EXPECT_EQ(seen(shown), std::vector<Seen>({{"a", "1", 0}, {"a", "2", 0}}));
    EXPECT_TRUE(up.partial);
}

std::vector<std::string> aims(std::string_view fold)
{
    std::vector<std::string> prefixes;
    merge::Aim aim(fold);
    for (int i = 0; i < 1000 && !aim.top(); ++i, aim.earlier())
        prefixes.push_back(aim.prefix());
    EXPECT_TRUE(aim.top()) << fold;
    return prefixes;
}

TEST(Merge, AimGoesEarlierOverAnyBytes)
{
    // An é fold: its prefixes, 8 code points back, then past 'z' and the letters one at a time.
    const auto e = aims("\303\251clair");
    const auto past_z = std::find(e.begin(), e.end(), "{");
    ASSERT_NE(past_z, e.end());
    EXPECT_EQ(past_z - e.begin(), 3 + 8);
    EXPECT_EQ(*(past_z + 1), "z");
    EXPECT_EQ(*(past_z + 26), "a");
    EXPECT_EQ(e.front(), "\303\251clai");
    EXPECT_EQ(*(past_z - 1), "\303\241"); // á
    // A letter's first row: the letters before it one at a time.
    const auto m = aims("mango");
    EXPECT_EQ(std::vector<std::string>(m.begin() + 3, m.begin() + 6),
              std::vector<std::string>({"l", "k", "j"}));
    // Valid ones go strictly down, each before the fold.
    for (const auto *fold : {"\303\251clair", "mango", "a", "\360\237\230\200 smile",
                             "\344\270\255", "\355\237\277x", "\356\200\200"})
    {
        const auto prefixes = aims(fold);
        for (std::size_t i = 0; i < prefixes.size(); ++i)
        {
            EXPECT_LT(prefixes[i], std::string(fold)) << fold;
            if (i > 0)
                EXPECT_LT(prefixes[i], prefixes[i - 1]) << fold;
        }
    }
    // A surrogate, bytes that are no UTF-8, and nothing: they end too.
    for (const auto *fold : {"\355\240\200", "\377\376", "\200", "\300", "\340", "\177", ""})
        aims(fold);
    EXPECT_TRUE(aims("").empty());
}

// Folds of any bytes, as up2: ScrollUp gives the rows just before any row.
TEST(Merge, RandomScrollUpsOverAnyBytesMatchTheReference)
{
    std::mt19937 random(5);
    const auto pick = [&](int low, int high)
    { return std::uniform_int_distribution<int>(low, high)(random); };
    const char *pieces[] = {"a",
                            "m",
                            "z",
                            "\303\251",
                            "\303\250",
                            "\355\237\277",
                            "\355\240\200",
                            "\356\200\200",
                            "\360\237\230\200",
                            "\200",
                            "\277",
                            "\377",
                            "\300\200",
                            "\340",
                            "\177",
                            ""};
    for (int round = 0; round < 3000; ++round)
    {
        std::vector<Source> sources(static_cast<std::size_t>(pick(1, 3)));
        for (auto &one : sources)
        {
            const int count = pick(0, 30);
            for (int i = 0; i < count; ++i)
            {
                std::string fold;
                for (int j = pick(0, 3); j > 0; --j)
                    fold += pieces[pick(0, 15)];
                one.rows.push_back({fold, std::to_string(pick(0, 4))});
            }
            one.sort();
            one.rows.erase(std::unique(one.rows.begin(), one.rows.end(),
                                       [](const Row &a, const Row &b)
                                       { return a.fold == b.fold && a.id == b.id; }),
                           one.rows.end());
        }
        const auto all_rows = reference(sources);
        if (all_rows.empty())
            continue;
        const auto at = static_cast<std::size_t>(pick(0, static_cast<int>(all_rows.size()) - 1));
        const auto limit = static_cast<unsigned>(pick(1, 6));
        const std::vector<Seen> expected(all_rows.begin() +
                                             static_cast<long>(at > limit ? at - limit : 0),
                                         all_rows.begin() + static_cast<long>(at));
        unsigned seeks = 0;
        ASSERT_EQ(above(sources, all_rows[at], limit, &seeks, nullptr, 3).first, expected)
            << "round " << round;
        ASSERT_LT(seeks, 100u);
    }
}

TEST(Merge, ScrollUpFromTheFirstRowIsTheTop)
{
    std::vector<Source> sources{source({{"k", "1"}, {"m", "1"}}), source({{"m", "2"}})};
    unsigned seeks = 0;
    EXPECT_TRUE(above(sources, {"k", "1", 0}, 5, &seeks).first.empty());
    const std::vector<Seen> before{{"k", "1", 0}, {"m", "1", 0}};
    EXPECT_EQ(above(sources, {"m", "2", 1}, 5, &seeks).first, before);
    EXPECT_EQ(above(sources, {"m", "2", 1}, 1, &seeks).first, std::vector<Seen>({before[1]}));
}

std::vector<Row> random_rows(const std::function<int(int, int)> &pick)
{
    std::vector<Row> rows;
    const int count = pick(0, 40);
    for (int i = 0; i < count; ++i)
        rows.push_back(
            {std::string(1, static_cast<char>('a' + pick(0, 6))) + (pick(0, 3) ? "" : "\xc3\xa9"),
             std::to_string(pick(0, 15))});
    auto made = source(std::move(rows));
    made.rows.erase(std::unique(made.rows.begin(), made.rows.end(), [](const Row &a, const Row &b)
                                { return a.fold == b.fold && a.id == b.id; }),
                    made.rows.end());
    return made.rows;
}

// Busy, stale, cancelled and empty pages, busy lanes with rows buffered, reads on from a page's
// Mark, and lanes dropped and back: the same rows as the sorted lists.
TEST(Merge, RandomListsMatchASortedReference)
{
    std::mt19937 random(20261231);
    const std::function<int(int, int)> pick = [&](int low, int high)
    { return std::uniform_int_distribution<int>(low, high)(random); };
    for (int round = 0; round < 400; ++round)
    {
        std::vector<Source> sources(static_cast<std::size_t>(pick(1, 5)));
        for (auto &one : sources)
            one.rows = random_rows(pick);
        auto expected = reference(sources);
        merge::Mark window;
        if (pick(0, 2) == 0 && !expected.empty())
        {
            const auto &[fold, id, lane] =
                expected[static_cast<std::size_t>(pick(0, static_cast<int>(expected.size()) - 1))];
            window = merge::seek(fold, id, lane, sources.size());
            expected.erase(expected.begin(),
                           std::find(expected.begin(), expected.end(), Seen(fold, id, lane)));
        }
        auto lanes = lanes_for(sources.size(), window);
        const auto limit = static_cast<unsigned>(pick(1, 9));
        const auto page = static_cast<unsigned>(pick(1, 7));
        std::vector<Seen> rows;
        std::size_t shown = 0; // rows before the window
        bool ended = false;
        for (int pages = 0; pages < 20000 && !ended; ++pages)
        {
            const auto out = merge::next_page(all(lanes), limit);
            if (out.restart)
            {
                rows.resize(shown);
                merge::start(all(lanes), window);
                continue;
            }
            for (auto &row : seen(out))
                rows.push_back(std::move(row));
            ended = !out.more;
            if (out.dropped.empty() && pick(0, 9) == 0) // a new window from this page's Mark
            {
                window = out.mark;
                shown = rows.size();
                lanes = lanes_for(sources.size(), window);
                continue;
            }
            for (const auto at : out.refill)
            {
                if (const int what = pick(0, 11); what == 0)
                    sources[at].faults.push_back(Read::busy);
                else if (what == 1)
                    sources[at].faults.push_back(Read::stale);
                else if (what == 2)
                    sources[at].faults.push_back(Read::cancelled);
                else if (what == 3)
                    ++sources[at].empty;
                merge::take(lanes[at], sources[at].read(lanes[at].next, page));
            }
            for (const auto at : out.dropped)
                if (pick(0, 2) == 0)
                    merge::take(lanes[at], sources[at].read(lanes[at].next, page));
            const auto at = static_cast<std::size_t>(pick(0, static_cast<int>(lanes.size()) - 1));
            if (!lanes[at].buffered.empty() && !lanes[at].dropped && pick(0, 3) == 0)
            {
                sources[at].faults.push_back(Read::busy); // busy with rows still buffered
                merge::take(lanes[at], sources[at].read(lanes[at].next, page));
            }
            if (!out.refill.empty() && pick(0, 40) == 0)
            {
                const auto failing = out.refill.front();
                for (unsigned i = 0; i < merge::kMostTries; ++i)
                {
                    sources[failing].faults.push_back(Read::failed);
                    merge::take(lanes[failing], sources[failing].read(lanes[failing].next, page));
                }
                EXPECT_TRUE(merge::drop_lane(all(lanes), failing));
            }
        }
        ASSERT_TRUE(ended) << "round " << round;
        ASSERT_EQ(rows, expected) << "round " << round;
    }
}

// Lanes saved again as they are read: always in order, and a lane never saved again is whole.
TEST(Merge, RandomFlipsStayInOrder)
{
    std::mt19937 random(11);
    const std::function<int(int, int)> pick = [&](int low, int high)
    { return std::uniform_int_distribution<int>(low, high)(random); };
    for (int round = 0; round < 400; ++round)
    {
        std::vector<Source> sources(static_cast<std::size_t>(pick(1, 4)));
        for (auto &one : sources)
            one.rows = random_rows(pick);
        std::vector<bool> flipped(sources.size());
        auto lanes = lanes_for(sources.size());
        const auto limit = static_cast<unsigned>(pick(1, 6));
        const auto page = static_cast<unsigned>(pick(1, 5));
        const auto rows =
            drain(sources, lanes, limit, page,
                  [&](const Out &out)
                  {
                      for (const auto at : out.refill)
                          if (pick(0, 6) == 0)
                          {
                              sources[at].rows = random_rows(pick);
                              sources[at].faults.push_back(pick(0, 1) ? Read::stale : Read::ok);
                              flipped[at] = true;
                          }
                  });
        ASSERT_TRUE(increasing(rows)) << "round " << round;
        for (std::size_t lane = 0; lane < sources.size(); ++lane)
            if (!flipped[lane])
                for (const auto &row : sources[lane].rows)
                    ASSERT_NE(std::find(rows.begin(), rows.end(), Seen(row.fold, row.id, lane)),
                              rows.end())
                        << "round " << round;
    }
}

// ---- against a real store ----
struct Job : jobs::Job
{
    Job() : jobs::Job(jobs::JobClass::flush)
    {
    }
    void run() override
    {
    }
};
void work(const std::function<void(Job &)> &body)
{
    std::thread(
        [&]
        {
            Job job;
            body(job);
        })
        .join();
}

TEST(Merge, OneLaneEqualsTheStoresOwnOrder)
{
    host::reset();
    char pattern[] = "/tmp/prosperotv-list-merge-XXXXXX";
    const std::string dir = mkdtemp(pattern);
    const auto path = dir + "/list.sqlite3.lists.sqlite3";
    work(
        [&](Job &job)
        {
            const auto writer = SourceStore::open(path, 0x5eedf00dull, store::Role::writer, job);
            ASSERT_TRUE(writer);
            const char *names[] = {"Harbor Lights", "Amber Hollow",         "the Quiet Fen",
                                   "Ember Road",    "\303\211clair Summer", "harbor lights"};
            std::vector<std::string> ids, titles;
            for (int i = 0; i < 260; ++i)
            {
                ids.push_back("f" + std::to_string(i * 37 % 1000));
                titles.push_back(std::string(names[i % 6]) +
                                 (i % 4 ? "" : " " + std::to_string(i % 9)));
            }
            std::vector<store::TitleIn> in(ids.size());
            for (std::size_t i = 0; i < ids.size(); ++i)
            {
                in[i].id = ids[i];
                in[i].name = titles[i];
            }
            const auto save = writer->write(store::Kind::movies, 1000, job);
            ASSERT_TRUE(save);
            ASSERT_TRUE(save->stage(std::span<const store::TitleIn>(in)));
            auto step = SourceStore::Writer::Step::more;
            while (step == SourceStore::Writer::Step::more)
                step = save->order_chunk();
            ASSERT_EQ(step, SourceStore::Writer::Step::done);
            ASSERT_TRUE(save->flip());
        });
    work(
        [&](Job &job)
        {
            const auto reader = SourceStore::open(path, 0x5eedf00dull, store::Role::reader, job);
            ASSERT_TRUE(reader);
            const store::TitleQuery query{};
            std::vector<std::string> own;
            for (Key after;;)
            {
                auto page = reader->titles(job, query, after, 50);
                ASSERT_EQ(page.state, Read::ok);
                for (const auto &row : page.rows)
                    own.push_back(row.id);
                if (!page.more)
                    break;
                after = page.next;
            }
            ASSERT_EQ(own.size(), 260u);

            std::vector<merge::Lane<store::TitleRow>> lanes(1);
            merge::start(std::span(lanes), {});
            std::vector<std::string> merged;
            for (int pages = 0; pages < 1000; ++pages)
            {
                const auto out = merge::next_page(std::span(lanes), 17);
                for (const auto &[lane, row] : out.rows)
                    merged.push_back(row.id);
                if (!out.more)
                    break;
                for (const auto at : out.refill)
                    merge::take(lanes[at], reader->titles(job, query, lanes[at].next, 23));
            }
            EXPECT_EQ(merged, own);
        });
    host::reset();
    std::filesystem::remove_all(dir);
}
} // namespace
