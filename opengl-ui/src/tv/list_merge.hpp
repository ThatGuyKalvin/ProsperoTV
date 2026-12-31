// ProsperoTV - Merges sorted store pages from several sources into one list, by name.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/source_store.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ptv
{
// Pure: no I/O. The caller reads the lanes named in `refill` and hands each page to take().
// Rows go in (fold, id, lane) order. By name only: provider positions don't compare across sources.
namespace merge
{
inline constexpr unsigned kMostTries = 20; // failed reads in a row before drop_lane() may drop it

struct Name
{
    std::string_view fold, id;
};
struct ByName
{
    template <class Row> Name operator()(const Row &row) const
    {
        return {row.fold, row.id};
    }
};

// Rows at or after (fold, id, lane); after it when `past`.
struct Floor
{
    std::string fold, id;
    std::size_t lane = 0;
    bool past = false;
    bool keeps(Name key, std::size_t at) const;
};
// Where a window starts: per lane the key to read after, and the floor below which rows go.
struct Mark
{
    std::vector<store::Key> after;
    Floor from;
};

template <class Row> struct Lane // one source, in source order
{
    std::int64_t row = 0; // the source's row
    std::deque<Row> buffered;
    store::Key next;  // as the last page gave it: unread rows are all after it
    bool more = true; // false: no rows after `next`
    store::Read state = store::Read::ok;
    // Kept by the merge.
    store::Key through; // the last row emitted, or where it started: a stale lane reads on from it
    Floor from;
    unsigned tries = 0; // failed reads in a row; cancelled ones don't count
    bool dropped = false;
    bool restart = false; // Read::changed, or a dropped lane read again
    bool partial = false; // its last page: search left a list out (stale) or stopped early
};

template <class Row> struct Out
{
    std::vector<std::pair<std::size_t, Row>> rows; // (lane, row), merged order
    std::vector<std::size_t> refill;               // lanes to read before going on
    // Lanes left out of the window. `more` stays true while there are any: retry them, or stop.
    std::vector<std::size_t> dropped;
    // Where the next page starts; empty with `restart`. A Mark of a page with dropped lanes
    // goes on without their rows before it: restart from one kept before the drop.
    Mark mark;
    bool more = false;
    // Rows may be missing: a lane was dropped, or (search, for 4h to word) a list was left out
    // as stale or a page stopped after its candidates.
    bool partial = false;
    // Re-read the window from its start Mark, which the caller keeps; then find_again().
    bool restart = false;
};

inline bool key_less(std::string_view fold, std::string_view id, Name key)
{
    return fold < key.fold || (fold == key.fold && id < key.id);
}

// Resets every lane to read from `mark`.
template <class Row> void start(std::span<Lane<Row>> lanes, const Mark &mark)
{
    for (std::size_t i = 0; i < lanes.size(); ++i)
    {
        auto &lane = lanes[i];
        lane.buffered.clear();
        lane.next = lane.through = i < mark.after.size() ? mark.after[i] : store::Key{};
        lane.more = true;
        lane.state = store::Read::ok;
        lane.from = mark.from;
        lane.tries = 0;
        lane.dropped = lane.restart = lane.partial = false;
    }
}

// One read of the lane, from its `next`. Missing (busy, stale, failed...) is not the end: the lane
// keeps its place and holds the merge there. Stale reads on from `through`: keys are
// generation-free, and the floor drops what was shown already. So rows the new list put between
// `through` and the floor are not shown until a restart.
template <class Row> void take(Lane<Row> &lane, store::Page<Row> &&page)
{
    using store::Read;
    lane.state = page.state;
    if (page.state == Read::changed)
    {
        lane.restart = true;
        return;
    }
    if (page.state != Read::ok && page.state != Read::none)
    {
        if (page.state != Read::cancelled)
            ++lane.tries;
        if (page.state == Read::stale)
        {
            lane.buffered.clear();
            lane.next = lane.through;
            lane.more = true;
        }
        return;
    }
    lane.tries = 0;
    if (lane.dropped)
    {
        lane.restart = true;
        return;
    }
    if (page.state == Read::none) // no such list: nothing to wait for
    {
        lane.buffered.clear();
        lane.more = false;
        lane.partial = false;
        return;
    }
    lane.partial = page.partial || page.stale != 0;
    for (auto &row : page.rows)
        lane.buffered.push_back(std::move(row));
    lane.next = std::move(page.next);
    lane.more = page.more;
}

// Leaves a lane that kept failing out of the window. False before kMostTries.
template <class Row> bool drop_lane(std::span<Lane<Row>> lanes, std::size_t at)
{
    if (at >= lanes.size() || lanes[at].tries < kMostTries)
        return false;
    lanes[at].dropped = true;
    lanes[at].buffered.clear();
    return true;
}

// Emits up to `limit` rows in (fold, id, lane) order. A row goes only if every other lane is done,
// or has a buffered row after it, or (empty buffer) has `next` at or after its key: a lane's unread
// rows are all after `next`. A busy or stale lane's buffered rows still go, but nothing past its
// `next`: the rest waits, and it is named in `refill` until a read of it is ok.
template <class Row, class KeyOf = ByName>
Out<Row> next_page(std::span<Lane<Row>> lanes, unsigned limit, KeyOf key_of = {})
{
    Out<Row> out;
    for (const auto &lane : lanes)
        out.restart = out.restart || lane.restart;
    if (out.restart)
    {
        out.more = true;
        return out;
    }
    std::optional<std::size_t> pick;
    const auto choose = [&]
    {
        pick.reset();
        for (std::size_t i = 0; i < lanes.size(); ++i)
        {
            auto &lane = lanes[i];
            if (lane.dropped)
                continue;
            while (!lane.buffered.empty() && !lane.from.keeps(key_of(lane.buffered.front()), i))
            {
                const auto key = key_of(lane.buffered.front());
                lane.through = {std::string(key.fold), std::string(key.id)};
                lane.buffered.pop_front();
            }
            if (lane.buffered.empty())
                continue;
            if (!pick)
            {
                pick = i;
                continue;
            }
            const auto key = key_of(lane.buffered.front());
            if (key_less(key.fold, key.id, key_of(lanes[*pick].buffered.front())))
                pick = i; // ties keep the lower lane
        }
    };
    // A lane holds `key` back when it may still have rows before it.
    const auto holds = [&](const Lane<Row> &lane, Name key)
    {
        return !lane.dropped && lane.buffered.empty() && lane.more &&
               key_less(lane.next.fold, lane.next.id, key);
    };
    std::optional<Floor> last;
    for (choose(); pick && out.rows.size() < limit; choose())
    {
        const auto key = key_of(lanes[*pick].buffered.front());
        bool held = false;
        for (std::size_t i = 0; i < lanes.size() && !held; ++i)
            held = i != *pick && holds(lanes[i], key);
        if (held)
            break;
        auto &lane = lanes[*pick];
        lane.through = {std::string(key.fold), std::string(key.id)};
        last = Floor{lane.through.fold, lane.through.id, *pick, true};
        out.rows.emplace_back(*pick, std::move(lane.buffered.front()));
        lane.buffered.pop_front();
    }
    if (last)
        for (auto &lane : lanes)
            lane.from = *last;
    const auto next =
        pick ? std::optional<Name>(key_of(lanes[*pick].buffered.front())) : std::nullopt;
    for (std::size_t i = 0; i < lanes.size(); ++i)
    {
        const auto &lane = lanes[i];
        out.partial = out.partial || lane.partial;
        if (lane.dropped)
        {
            out.dropped.push_back(i);
            out.more = out.partial = true;
            continue;
        }
        const bool missing = lane.state != store::Read::ok && lane.state != store::Read::none;
        const bool done = lane.buffered.empty() && !lane.more;
        out.more = out.more || !done;
        if (missing && !done)
            out.refill.push_back(i);
        else if (!done && lane.buffered.empty() && (!next || holds(lane, *next)))
            out.refill.push_back(i);
    }
    for (const auto &lane : lanes)
    {
        auto after = lane.through;
        // A dropped lane's rows before the floor are left out anyway: don't read them again.
        if (lane.dropped && key_less(after.fold, after.id, {lane.from.fold, {}}))
            after = store::Key::at_letter(lane.from.fold);
        out.mark.after.push_back(std::move(after));
    }
    if (!lanes.empty())
        out.mark.from = lanes.front().from;
    return out;
}

// A window's start Mark from a place in the list: per lane Key{fold, {}}, rows before
// (fold, id, lane) dropped by next_page().
Mark seek(std::string_view fold, std::string_view id, std::size_t lane, std::size_t lanes);
// `fold` without its last `chars` UTF-8 characters; empty when it has no more.
std::string_view shorter(std::string_view fold, std::size_t chars);

// After Read::changed or a flip the window re-reads from its start Mark, then finds the focus:
// the same (lane, id), else the first row after its (fold, id, lane). None on this page: page on.
template <class Row, class KeyOf = ByName>
std::optional<std::size_t> find_again(const Out<Row> &out, std::size_t lane, std::string_view id,
                                      std::string_view fold, KeyOf key_of = {})
{
    for (std::size_t i = 0; i < out.rows.size(); ++i)
        if (out.rows[i].first == lane && key_of(out.rows[i].second).id == id)
            return i;
    const Floor after{std::string(fold), std::string(id), lane, true};
    for (std::size_t i = 0; i < out.rows.size(); ++i)
        if (after.keeps(key_of(out.rows[i].second), out.rows[i].first))
            return i;
    return std::nullopt;
}

// Where ScrollUp reads from, earlier each time: the fold without its last 1, 2, 4... characters,
// then from the code points before its first: 1 to 8 back, then from a non-ASCII one straight to
// past 'z', the ASCII letters one at a time, then 2, 4, 8... further back; then the list's start.
// So a scroll up from a letter's first row reads about the rows of the letter before it, not all
// of the list above. Any bytes do: rows from any place before `first` up to it are the ones
// just before it, so a poor aim costs reads, never rows.
class Aim
{
  public:
    explicit Aim(std::string_view fold);
    const std::string &prefix() const
    {
        return prefix_;
    }
    bool top() const // from the list's start: nothing earlier
    {
        return top_;
    }
    void earlier();

  private:
    std::string fold_, prefix_;
    std::size_t cut_ = 1;
    std::uint32_t first_ = 0, code_ = 0, stride_ = 1; // code_: where it reads from; 0: cutting
    unsigned steps_ = 0;
    bool top_ = false;
};

// Scrolling up past the kept Marks: finds the page that ends just before `first`, seeking ever
// earlier (Aim) and paging forward to `first` until `limit` rows are found or it reads from the
// list's start.
//   ScrollUp up(...); start(lanes, up.mark());
//   for each next_page(): more: refill and page on; again: start(lanes, up.mark()); done: stop.
template <class Row, class KeyOf = ByName> class ScrollUp
{
  public:
    enum class Step : std::uint8_t
    {
        more,
        again,
        done,
    };
    ScrollUp(Name first, std::size_t lane, std::size_t lanes, unsigned limit, KeyOf key_of = {})
        : fold_(first.fold), id_(first.id), lane_(lane), lanes_(lanes), limit_(limit),
          key_of_(key_of), aim_(first.fold)
    {
        aim();
    }
    const Mark &mark() const
    {
        return mark_;
    }
    Step add(Out<Row> &&out)
    {
        if (out.restart)
        {
            aim();
            return Step::again;
        }
        partial_ = partial_ || out.partial;
        const Floor first{fold_, id_, lane_, false};
        bool reached = !out.more;
        for (auto &row : out.rows)
        {
            if (first.keeps(key_of_(row.second), row.first))
            {
                reached = true;
                break;
            }
            kept_.push_back(std::move(row));
            if (kept_.size() > limit_)
                kept_.pop_front();
        }
        if (!reached && out.rows.empty() && out.refill.empty())
        {
            // Only dropped lanes are left, `first`'s own perhaps: nothing more comes.
            reached = partial_ = true;
        }
        if (!reached)
            return Step::more;
        if (kept_.size() < limit_ && !aim_.top())
        {
            aim_.earlier();
            aim();
            return Step::again;
        }
        rows.assign(std::make_move_iterator(kept_.begin()), std::make_move_iterator(kept_.end()));
        kept_.clear();
        partial = partial_;
        if (!rows.empty())
        {
            const auto key = key_of_(rows.front().second);
            start = seek(key.fold, key.id, rows.front().first, lanes_);
        }
        return Step::done;
    }
    // At done: up to `limit` rows just before `first`, in order (none: it is the top), the Mark
    // of the first of them, and whether rows may be missing (Out::partial).
    std::vector<std::pair<std::size_t, Row>> rows;
    Mark start;
    bool partial = false;

  private:
    void aim()
    {
        mark_ = seek(aim_.prefix(), {}, 0, lanes_);
        kept_.clear();
        partial_ = false;
    }
    std::string fold_, id_;
    std::size_t lane_, lanes_;
    unsigned limit_;
    KeyOf key_of_;
    Aim aim_;
    Mark mark_;
    std::deque<std::pair<std::size_t, Row>> kept_;
    bool partial_ = false;
};

// The last 8 page starts of a window, for scrolling back up; past them, ScrollUp.
class Ring
{
  public:
    static constexpr std::size_t kMost = 8;
    void keep(Mark mark);
    // The one kept last, taken out; none when empty. Kept as each page is shown, the first comes
    // out as the shown page's own start: so the first step up takes two calls, each after it one.
    std::optional<Mark> back();
    std::size_t size() const
    {
        return count_;
    }

  private:
    std::array<Mark, kMost> marks_;
    std::size_t first_ = 0, count_ = 0;
};
} // namespace merge
} // namespace ptv
