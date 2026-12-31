// ProsperoTV - The groups file: which films and series are versions of one title, across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "iptv_store.h"
#include "tv/workers.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace ptv
{
// A cache: not backed up, deleted when it can't be read, rebuilt by the group job, its only
// writer. Only members of groups of 2 or more have a row. A build writes generation gen+1 beside
// the one read, in transactions of up to kChunkRows rows; flip() makes it the current one.
// Jobs only: every call is refused on the UI thread.
namespace groups
{
enum class Read : std::uint8_t
{
    ok,
    busy, // the writer has the file: ask again soon
    cancelled,
    failed,
};
struct Member
{
    std::string skey;
    int kind = 0;
    std::string grp, head;
};
struct Info
{
    Read state = Read::failed;
    std::int64_t gen = 0; // 0: never built
    std::string sources;  // what the current generation was built from
};
template <class Row> struct Rows
{
    Read state = Read::failed;
    std::vector<Row> rows;
};
} // namespace groups

class GroupStore
{
  public:
    static constexpr unsigned kChunkRows = 2000;
    enum class Role : std::uint8_t
    {
        reader,
        writer,
    };
    // A writer makes the file, and replaces one it can't use. A reader of no file gets nullptr.
    // The job must outlive the store.
    static std::unique_ptr<GroupStore> open(const std::string &path, Role role, jobs::Job &job);
    ~GroupStore();
    GroupStore(const GroupStore &) = delete;
    GroupStore &operator=(const GroupStore &) = delete;

    groups::Info info() const;
    // The rows of `gen` among these keys, in skey order.
    groups::Rows<groups::Member> members(std::int64_t gen,
                                         std::span<const std::string_view> skeys) const;
    // One group's members, in skey order.
    groups::Rows<groups::Member> group(std::int64_t gen, std::string_view grp) const;
    // Rows of every generation, for the tests.
    std::int64_t rows() const;

    // Generation gen+1, written beside the current one. Left before flip(), the old one stays
    // and the next build or prune() clears the rest. One at a time; writer only.
    class Build
    {
      public:
        ~Build();
        Build(const Build &) = delete;
        Build &operator=(const Build &) = delete;
        std::int64_t gen() const
        {
            return gen_;
        }
        // Adds or replaces a row of this generation.
        bool put(const groups::Member &member);
        // This generation's row, written or not yet committed.
        bool find(std::string_view skey, std::optional<groups::Member> *out);
        bool group(std::string_view grp, std::vector<groups::Member> *out);
        bool set_head(std::string_view skey, std::string_view head);
        // Commits what is left, then makes this generation the current one.
        bool flip(std::string_view sources);
        std::int64_t written() const
        {
            return written_;
        }

      private:
        friend class GroupStore;
        Build(GroupStore &store, std::int64_t gen) : store_(store), gen_(gen)
        {
        }
        bool room();
        GroupStore &store_;
        const std::int64_t gen_;
        unsigned in_chunk_ = 0;
        std::int64_t written_ = 0;
        bool open_ = false, ended_ = false;
    };
    std::unique_ptr<Build> build();
    // Deletes the rows of every other generation, in small transactions. True once none is left.
    bool prune();

    struct Db;

  private:
    GroupStore(std::unique_ptr<Db> db, Role role);
    bool clear_other(std::int64_t keep, bool *left);
    std::unique_ptr<Db> db_;
    const Role role_;
    bool building_ = false;
};
} // namespace ptv
