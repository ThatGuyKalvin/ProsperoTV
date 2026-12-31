// ProsperoTV - The group job: finds the versions of each film and series across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/group_store.hpp"
#include "tv/source_store.hpp"
#include "tv/workers.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{
struct GroupSource
{
    std::string path; // the source's store file
    std::uint64_t fp = 0;
};
enum class GroupOutcome : std::uint8_t
{
    done,
    interrupted, // the old generation stays
    busy,        // a source's writer held its file past kBusyMs: run again later
    stale,       // a list of `source` has keys of another version: save it, then run again
    failed,      // `source`'s file, or the groups file (source == sources.size())
};
struct GroupReport
{
    GroupOutcome outcome = GroupOutcome::failed;
    std::int64_t gen = 0;    // current after the job
    std::size_t source = 0;  // busy, stale, failed: which
    std::int64_t rows = 0;   // written into the new generation
    std::size_t clusters = 0, largest = 0; // candidate clusters of 2 or more, both passes
    std::size_t held_most = 0;             // titles held at once, the cursors' batches included
    unsigned restarts = 0;                 // a list was saved again meanwhile
};

namespace group_job
{
inline constexpr unsigned kBatch = 500;       // cursor rows, and ids a lookup gathers
inline constexpr unsigned kBusyMs = 2000;     // retried at once till then: a writer gives way 150 ms
inline constexpr unsigned kMostRestarts = 3;
} // namespace group_job

// Pass 1 streams every source's by_tmdb in a k-way merge and groups one TMDB cluster at a time;
// pass 2 does the same with by_norm, and titles without an id join a titled member's group.
// Members of groups of 2 or more go into the next generation, which is flipped, then the old one
// pruned. `sources` are readers, any order, null for one with no file; `source_set` goes into
// meta for the owner to compare.
GroupReport build_groups(jobs::Job &job, GroupStore &groups,
                         std::span<const SourceStore *const> sources, std::string_view source_set);

// The groups file's only writer: one at a time. Runs with no Model.
class GroupJob final : public jobs::Job
{
  public:
    GroupJob(std::string groups_path, std::vector<GroupSource> sources, std::string source_set);
    void run() override;
    // After ended().
    const GroupReport &report() const
    {
        return report_;
    }

  private:
    const std::string path_;
    const std::vector<GroupSource> sources_;
    const std::string source_set_;
    GroupReport report_;
};
} // namespace ptv
