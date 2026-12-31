// ProsperoTV - The group job: finds the versions of each film and series across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/group_job.hpp"

#include "tv/platform.hpp"
#include "tv/version_groups.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

namespace ptv
{
namespace
{
using store::Kind;
using store::Read;
using Item = SourceStore::Cursor::Item;

// The store's norm index is in this order (source_store.cpp, hash_of): by_norm comes so.
std::int64_t norm_hash(std::string_view text)
{
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (const char c : text)
        hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return static_cast<std::int64_t>(hash);
}

enum class Step : std::uint8_t
{
    ok,
    changed, // a list was saved again: start over
    stop,    // the report says why
};

struct Entry
{
    std::size_t source = 0;
    Item item;
};
using Cluster = std::vector<Entry>;

struct Stream
{
    std::size_t source;
    SourceStore::Cursor cursor;
    std::vector<Item> items;
    std::size_t at = 0;
    std::int64_t key = 0;
    bool end = false;
};

class Builder
{
  public:
    Builder(jobs::Job &job, GroupStore::Build &build, std::span<const SourceStore *const> sources,
            GroupReport &report)
        : job_(job), build_(build), sources_(sources), report_(report)
    {
    }
    Step run(Kind kind)
    {
        kind_ = kind;
        for (const bool by_norm : {false, true})
            if (const Step step = pass(by_norm); step != Step::ok)
                return step;
        return Step::ok;
    }

  private:
    bool stopped() const
    {
        return job_.cancelled() || job_.interrupted();
    }
    Step stop(GroupOutcome outcome, std::size_t source)
    {
        report_.outcome = stopped() ? GroupOutcome::interrupted : outcome;
        report_.source = source;
        return Step::stop;
    }
    Step settle(Read read, std::size_t source)
    {
        switch (read)
        {
        case Read::ok:
        case Read::none:
            return Step::ok;
        case Read::changed:
            return Step::changed;
        case Read::cancelled:
            return stop(GroupOutcome::interrupted, source);
        case Read::busy:
            return stop(GroupOutcome::busy, source);
        case Read::stale:
            return stop(GroupOutcome::stale, source);
        case Read::memory:
        case Read::failed:
            break;
        }
        return stop(GroupOutcome::failed, source);
    }
    Step write_failed()
    {
        return stop(GroupOutcome::failed, sources_.size());
    }
    // Busy is asked again at once: a writer waits up to 150 ms between its transactions for a
    // reader it refused, so the next try comes well within that. No sleep.
    template <class Ask> Read retry(Ask ask)
    {
        if (!job_.checkpoint(jobs::point::batch) || job_.interrupted())
            return Read::cancelled;
        const auto until = platform::monotonic_us() + std::uint64_t{group_job::kBusyMs} * 1000u;
        for (;;)
        {
            const Read read = ask();
            if (read != Read::busy || platform::monotonic_us() >= until)
                return read;
            if (stopped())
                return Read::cancelled;
        }
    }
    std::int64_t key_of(const Item &item) const
    {
        return by_norm_ ? norm_hash(item.norm) : item.tmdb;
    }
    Step fetch(Stream &stream)
    {
        stream.items.clear();
        stream.at = 0;
        const Read read =
            retry([&] { return stream.cursor.next(job_, &stream.items, group_job::kBatch); });
        if (read == Read::none || (read == Read::ok && stream.items.empty()))
        {
            stream.items.clear();
            stream.end = true;
            return Step::ok;
        }
        if (read != Read::ok)
            return settle(read, stream.source);
        stream.key = key_of(stream.items.front());
        return Step::ok;
    }
    Step advance(Stream &stream)
    {
        if (++stream.at < stream.items.size())
        {
            stream.key = key_of(stream.items[stream.at]);
            return Step::ok;
        }
        return fetch(stream);
    }
    void note_held()
    {
        std::size_t held = pending_ids_;
        for (const auto &stream : streams_)
            held += stream.items.size();
        report_.held_most = std::max(report_.held_most, held);
    }

    Step pass(bool by_norm)
    {
        by_norm_ = by_norm;
        streams_.clear();
        streams_.reserve(sources_.size());
        for (std::size_t at = 0; at < sources_.size(); ++at)
            if (const auto *source = sources_[at])
                streams_.push_back(
                    {at, by_norm ? source->by_norm(kind_) : source->by_tmdb(kind_), {}});
        for (auto &stream : streams_)
            if (const Step step = fetch(stream); step != Step::ok)
                return step;
        for (;;)
        {
            std::optional<std::int64_t> key;
            for (const auto &stream : streams_)
                if (!stream.end && (!key || stream.key < *key))
                    key = stream.key;
            if (!key)
                break;
            Cluster cluster;
            for (auto &stream : streams_)
            {
                while (!stream.end && stream.key == *key)
                {
                    cluster.push_back({stream.source, std::move(stream.items[stream.at])});
                    if (const Step step = advance(stream); step != Step::ok)
                        return step;
                }
                if (!stream.end && stream.key < *key) // not in the order the merge needs
                    return stop(GroupOutcome::failed, stream.source);
            }
            if (cluster.size() < 2)
                continue;
            report_.clusters++;
            report_.largest = std::max(report_.largest, cluster.size());
            pending_ids_ += cluster.size();
            pending_.push_back(std::move(cluster));
            note_held();
            if (pending_ids_ >= group_job::kBatch)
                if (const Step step = flush(); step != Step::ok)
                    return step;
        }
        streams_.clear();
        return flush();
    }

    // What each pending title is, a lookup a source, then each cluster in turn.
    Step flush()
    {
        if (pending_.empty())
            return Step::ok;
        std::vector<store::TitleRow> rows;
        std::vector<std::string_view> ids;
        for (std::size_t source = 0; source < sources_.size(); ++source)
        {
            ids.clear();
            for (const auto &cluster : pending_)
                for (const auto &entry : cluster)
                    if (entry.source == source)
                        ids.push_back(entry.item.id);
            if (ids.empty())
                continue;
            store::Rows<store::TitleRow> found;
            const Read read = retry(
                [&]
                {
                    found = sources_[source]->by_ids(job_, ids);
                    return found.state;
                });
            if (read == Read::ok && (found.stale & store::mask(kind_)) != 0)
                return stop(GroupOutcome::stale, source);
            if (const Step step = settle(read, source); step != Step::ok)
                return step;
            for (auto &row : found.rows)
                rows.push_back(std::move(row));
        }
        std::sort(rows.begin(), rows.end(),
                  [](const store::TitleRow &a, const store::TitleRow &b) { return a.id < b.id; });
        for (auto &cluster : pending_)
        {
            std::vector<TitleFacts> facts;
            facts.reserve(cluster.size());
            for (const auto &entry : cluster)
            {
                const auto row = std::lower_bound(
                    rows.begin(), rows.end(), entry.item.id,
                    [](const store::TitleRow &a, const std::string &id) { return a.id < id; });
                if (row != rows.end() && row->id == entry.item.id && row->kind == kind_)
                    facts.push_back(title_facts(row->id, row->name, row->tmdb, row->year));
            }
            cluster = {};
            if (const Step step = by_norm_ ? by_title(facts) : by_tmdb(facts); step != Step::ok)
                return step;
        }
        pending_.clear();
        pending_ids_ = 0;
        return Step::ok;
    }

    Step put(std::string_view skey, std::string_view grp, std::string_view head)
    {
        groups::Member member{std::string(skey), static_cast<int>(kind_), std::string(grp),
                              std::string(head)};
        return build_.put(member) ? Step::ok : write_failed();
    }

    // Pass 1: one TMDB id.
    Step by_tmdb(std::vector<TitleFacts> &facts)
    {
        if (facts.size() < 2)
            return Step::ok;
        GroupInput in{std::move(facts)};
        for (const auto &out : assign_groups(in))
            if (out.size >= 2)
                if (const Step step = put(out.skey, out.grp, out.head); step != Step::ok)
                    return step;
        return Step::ok;
    }

    // Pass 2: titles of one hash, each norm in turn.
    Step by_title(std::vector<TitleFacts> &facts)
    {
        std::sort(facts.begin(), facts.end(), [](const TitleFacts &a, const TitleFacts &b)
                  { return std::tie(a.norm, a.skey) < std::tie(b.norm, b.skey); });
        for (auto start = facts.begin(); start != facts.end();)
        {
            const auto end = std::find_if(start, facts.end(), [&](const TitleFacts &f)
                                          { return f.norm != start->norm; });
            const bool untitled =
                std::any_of(start, end, [](const TitleFacts &f) { return f.tmdb <= 0; });
            if (!start->norm.empty() && end - start >= 2 && untitled)
            {
                std::vector<TitleFacts> bucket(std::make_move_iterator(start),
                                               std::make_move_iterator(end));
                if (const Step step = norm_bucket(bucket); step != Step::ok)
                    return step;
            }
            start = end;
        }
        return Step::ok;
    }

    // The fold of a member outside the bucket.
    std::optional<std::string> fold_of(const std::string &skey)
    {
        const std::string_view id = skey;
        for (std::size_t source = 0; source < sources_.size(); ++source)
        {
            if (sources_[source] == nullptr)
                continue;
            store::Rows<store::TitleRow> found;
            const Read read = retry(
                [&]
                {
                    found = sources_[source]->by_ids(job_, {&id, 1});
                    return found.state;
                });
            if (read != Read::ok)
                return std::nullopt;
            if (!found.rows.empty())
                return std::move(found.rows.front().fold);
        }
        return std::string(); // gone: any head is better
    }

    Step norm_bucket(std::vector<TitleFacts> &bucket)
    {
        // Titled members keep the group pass 1 gave them; one alone is its own.
        std::vector<std::string> stored;            // skeys with a row, sorted
        std::map<std::string, std::string> heads;   // grp -> the head stored
        for (auto &member : bucket)
        {
            if (member.tmdb <= 0)
                continue;
            std::optional<groups::Member> row;
            if (!build_.find(member.skey, &row))
                return write_failed();
            if (!row)
            {
                member.known_grp = member.skey;
                continue;
            }
            member.known_grp = row->grp;
            stored.push_back(member.skey);
            heads.emplace(row->grp, row->head);
        }
        std::sort(stored.begin(), stored.end());
        GroupInput in{std::move(bucket)};
        const auto out = assign_groups(in);
        const auto fold_here = [&](std::string_view skey) -> const std::string *
        {
            for (const auto &member : in.members)
                if (member.skey == skey)
                    return &member.fold;
            return nullptr;
        };
        std::map<std::string, std::string, std::less<>> chosen; // grp -> head
        for (const auto &row : out)
        {
            if (row.size < 2 || chosen.count(row.grp) != 0)
                continue;
            std::string head(row.head);
            if (const auto old = heads.find(std::string(row.grp));
                old != heads.end() && old->second != head)
            {
                std::optional<std::string> old_fold;
                if (const auto *here = fold_here(old->second))
                    old_fold = *here;
                else if (old_fold = fold_of(old->second); !old_fold)
                    return stopped() ? stop(GroupOutcome::interrupted, 0)
                                     : stop(GroupOutcome::busy, sources_.size());
                const auto &new_fold = *fold_here(head);
                if (!old_fold->empty() &&
                    std::tie(*old_fold, old->second) < std::tie(new_fold, head))
                    head = old->second;
                else
                {
                    std::vector<groups::Member> members;
                    if (!build_.group(row.grp, &members))
                        return write_failed();
                    for (const auto &member : members)
                        if (!build_.set_head(member.skey, head))
                            return write_failed();
                }
            }
            chosen.emplace(std::string(row.grp), std::move(head));
        }
        for (const auto &row : out)
            if (row.size >= 2 &&
                !std::binary_search(stored.begin(), stored.end(), row.skey, std::less<>()))
                if (const Step step = put(row.skey, row.grp, chosen.find(row.grp)->second);
                    step != Step::ok)
                    return step;
        return Step::ok;
    }

    jobs::Job &job_;
    GroupStore::Build &build_;
    const std::span<const SourceStore *const> sources_;
    GroupReport &report_;
    Kind kind_ = Kind::movies;
    bool by_norm_ = false;
    std::vector<Stream> streams_;
    std::vector<Cluster> pending_;
    std::size_t pending_ids_ = 0;
};
} // namespace

GroupReport build_groups(jobs::Job &job, GroupStore &groups,
                         std::span<const SourceStore *const> sources, std::string_view source_set)
{
    GroupReport report;
    const auto stopped = [&] { return job.cancelled() || job.interrupted(); };
    for (unsigned attempt = 0;; ++attempt)
    {
        auto build = groups.build();
        if (!build)
        {
            report.outcome = stopped() ? GroupOutcome::interrupted : GroupOutcome::failed;
            report.source = sources.size();
            break;
        }
        Builder builder(job, *build, sources, report);
        Step step = Step::ok;
        for (const auto kind : {Kind::movies, Kind::series})
            if (step = builder.run(kind); step != Step::ok)
                break;
        if (step == Step::changed)
        {
            if (attempt < group_job::kMostRestarts)
            {
                ++report.restarts;
                continue;
            }
            report.outcome = GroupOutcome::busy;
            report.source = sources.size();
            break;
        }
        if (step == Step::stop)
            break;
        if (stopped())
        {
            report.outcome = GroupOutcome::interrupted;
            break;
        }
        report.rows = build->written();
        if (!build->flip(source_set))
        {
            report.outcome = stopped() ? GroupOutcome::interrupted : GroupOutcome::failed;
            report.source = sources.size();
            break;
        }
        build.reset();
        report.outcome = GroupOutcome::done;
        groups.prune(); // cut, the next build ends it
        break;
    }
    report.gen = groups.info().gen;
    return report;
}

GroupJob::GroupJob(std::string groups_path, std::vector<GroupSource> sources,
                   std::string source_set)
    : jobs::Job(jobs::JobClass::group), path_(std::move(groups_path)),
      sources_(std::move(sources)), source_set_(std::move(source_set))
{
}

void GroupJob::run()
{
    const auto stopped = [&] { return cancelled() || interrupted(); };
    const auto groups = GroupStore::open(path_, GroupStore::Role::writer, *this);
    if (!groups)
    {
        report_.outcome = stopped() ? GroupOutcome::interrupted : GroupOutcome::failed;
        report_.source = sources_.size();
        return;
    }
    std::vector<std::unique_ptr<SourceStore>> stores;
    std::vector<const SourceStore *> readers;
    for (std::size_t at = 0; at < sources_.size(); ++at)
    {
        auto opened = store::Opened::failed;
        auto store = SourceStore::open(sources_[at].path, sources_[at].fp, store::Role::reader,
                                       *this, &opened);
        if (!store && opened != store::Opened::none && opened != store::Opened::other_source)
        {
            report_.outcome = stopped() || opened == store::Opened::cancelled
                                  ? GroupOutcome::interrupted
                              : opened == store::Opened::busy ? GroupOutcome::busy
                                                              : GroupOutcome::failed;
            report_.source = at;
            report_.gen = groups->info().gen;
            return;
        }
        readers.push_back(store.get());
        stores.push_back(std::move(store));
    }
    report_ = build_groups(*this, *groups, readers, source_set_);
}
} // namespace ptv
