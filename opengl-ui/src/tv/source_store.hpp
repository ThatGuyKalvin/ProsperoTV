// ProsperoTV - One source's channels, films and series in a SQLite file, read a page at a time.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/channel_copy.hpp"
#include "tv/workers.hpp"
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{
// Jobs only: every call here is refused on the UI thread, and first reported as a violation, on
// purpose. But rest() touches no disk, and a Writer may end there: the next open, save or
// prune cleans up after it.
//
// A save writes a new generation beside the one being read, in small transactions, and one last
// transaction makes it the current one. Rows are numbered (rank) in (fold, id) order within a
// generation, and channels keep the provider's order (pos) beside it; a key holds fold and id, so a
// list read page by page goes on across a save.
namespace store
{
enum class Kind : std::uint8_t
{
    live,
    movies,
    series,
};
using KindMask = unsigned;
constexpr KindMask mask(Kind kind)
{
    return 1u << static_cast<unsigned>(kind);
}
inline constexpr KindMask kAllKinds = 7u;
enum class Role : std::uint8_t
{
    reader,
    writer,
};
// What SourceStore::open() found.
enum class Opened : std::uint8_t
{
    ok,
    none,         // readers: no file, or its first save was cut
    other_source, // readers: a file saved for another source
    damaged,      // readers; a writer sets it aside
    other_writer,
    // A reader checked the file for longer than anyone waits, or a list aside can't be moved back
    // now. That lasts as long as the drive fails; remove() is the way out.
    busy,
    cancelled, // the job was let go
    memory,    // too little: the file is as good as before, try again later
    // A read of the file failed; it stays: see set_aside_unreadable(). For a reader this or
    // `failed` may speak of a file aside: then that does nothing, and a writer's open is the way
    // out.
    unreadable,
    failed,
    // Writers: a file of another build or source is in the place, and none of the eight aside may
    // go for it. The next start of the app is the way out where a folder can't be synced; else
    // remove(), which takes the lists of them all.
    no_place,
};
enum class Read : std::uint8_t
{
    ok,
    busy,      // a writer has the file: ask again later
    none,      // no such list yet, or it was saved for another source
    stale,     // saved with keys of another version: save the list again
    changed,   // Cursor: a newer list took its place; start again
    cancelled, // the job was let go
    memory,    // too little: not at once again, and no reason to open anything anew
    // Also when the store was opened beside a writer that then let the file be: open it again.
    failed,
};
enum class Fault : std::uint8_t
{
    none,
    cancelled,
    full,   // the drive
    busy,   // a reader held the file longer than a writer waits
    memory, // too little: file and store are as good as before, try again later
    // The write itself, and then this store may take no more; or it was not possible at all:
    // another Writer is alive, a reader's store, the UI thread. Not again at once.
    failed,
    note_too_long, // nothing was begun: shorten it, the list can be saved
    // The file was found damaged since this store was opened, and the list is not saved. Close the
    // store, open a writer, which checks the file, and save again, once: the second time it is as
    // good as `failed`.
    doubted,
};

// Where a page ended. Empty: the start. `added` counts only in TitleQuery::newest, and `pos` in
// the provider's order.
struct Key
{
    std::string fold, id;
    std::int64_t added = INT64_MAX, pos = -1;
    // The first row whose fold is `letter` or later; not for the provider's order.
    static Key at_letter(std::string_view letter)
    {
        return {std::string(letter), {}};
    }
};

// Where a list came from, for its owner. The store itself reads only `rejected`: such a list is
// none, and prune() removes its rows.
enum class Origin : std::uint8_t
{
    copied, // from the file an older build keeps
    verified,
    native, // saved here
    rejected,
};
// Kept with a list and given back.
struct ListNote
{
    static constexpr std::size_t kMostKnown = 256, kMostExtra = 64 << 10; // bytes
    Origin origin = Origin::native;
    bool behind = false; // older than one that was shown before
    std::string known, extra;
};

// ---- rows to save: the store works out the keys from the name (title_keys, channel_copy) ----
// Texts are read before the call returns.
struct AltIn
{
    std::string_view url, group;
};
struct ChannelIn
{
    std::string_view id, name;
    std::int64_t cat = 0, number = 0;
    std::string_view logo, url, tvg_id, tvg_name, extra;
    std::span<const AltIn> alts;
    std::int64_t first_seen = 0; // 0: the old generation's, else the time of the save
};
struct TitleIn
{
    std::string_view id, name;
    std::optional<std::int64_t> tmdb;
    int year = 0;
    std::int64_t cat = 0, added = 0;
    bool adult = false;
    std::string_view logo;
    int rating = 0;
    std::string_view ext;
};

// ---- rows read ----
struct CategoryRow
{
    std::int64_t cat = 0;
    std::string name;
    std::int64_t titles = 0, adult = 0, pos = 0;
};
struct AltRow
{
    std::string url, group;
};
struct ChannelRow
{
    std::string id, name, fold;
    CopyKey copy;
    std::int64_t cat = 0, number = 0;
    std::string logo, url, tvg_id, tvg_name;
    std::int64_t first_seen = 0;
    std::int64_t pos = 0; // the provider's order; with gaps where a row was listed twice
    std::string extra;
    std::vector<AltRow> alts;
};
struct TitleRow
{
    Kind kind = Kind::movies;
    std::string id, name, fold, norm;
    std::optional<std::int64_t> tmdb;
    int year = 0;
    std::int64_t cat = 0, added = 0;
    bool adult = false;
    std::string logo;
    int rating = 0;
    std::string ext;
};
struct SearchRow
{
    Kind kind = Kind::live;
    std::string id, name, fold, logo;
    std::int64_t cat = 0;
    int year = 0;
    bool adult = false;
};
struct Details
{
    std::string id, plot, cast, genre, poster;
    bool complete = false;
};
struct EpisodeRow
{
    int season = 0, number = 0;
    std::string id, name, still, ext, plot;
};

template <class Row> struct Page
{
    Read state = Read::failed;
    std::vector<Row> rows;
    Key next;          // ask for the next page with it
    bool more = false; // there may be rows after `next`
    // Search only: it stopped after 1,000 candidates, before the page was full.
    bool partial = false;
    // Search only: one or two letters, or nothing but numbers, are looked for at the start of
    // names; a number further on was not.
    bool starts_only = false;
    KindMask stale = 0; // Search only: lists left out as Read::stale; it is the state with no other
};
template <class Row> struct Rows
{
    Read state = Read::failed;
    std::vector<Row> rows;
    KindMask stale = 0; // by_ids() only: as Page's
};
struct ListInfo
{
    Read state = Read::failed;
    std::int64_t gen = 0;
    std::uint64_t saved = 0;
    std::int64_t rows = 0;
    // Another build left one that is later, or may be, which this one can't read: a refresh is due.
    // Saving a list that is neither copied nor behind ends that. False proves nothing: that file
    // may be unreadable, and with no list here nothing is compared.
    bool outdated = false;
    ListNote note;
};
// In the provider's order a page goes on after its last channel, wherever a save has moved it, or
// after the place it had when it is gone. So across a save a channel moved past that point can be
// missed or come twice, and when the last one is gone as many can be missed as went before it.
// By name nothing is. After a save the caller finds its place again by the focused item's id.
struct ChannelQuery
{
    std::optional<std::int64_t> cat;
    bool by_name = false;
};
struct TitleQuery
{
    Kind kind = Kind::movies;
    std::optional<std::int64_t> cat;
    bool newest = false; // by added, newest first; only within a category, as its index is
};
struct SearchCount
{
    static constexpr unsigned kMost = 250;
    Read state = Read::failed;
    unsigned matches = 0;
    bool more = false;        // "250+", or it stopped looking
    bool starts_only = false; // as Page's
    KindMask stale = 0;       // as Page's
};
} // namespace store

class SourceStore
{
  public:
    static constexpr unsigned kBatchRows = 2000; // list rows in one transaction, at most

    // A writer makes the file when there is none; one writer to a file. It puts a file saved for
    // another source aside, deletes one whose first save was cut, and renames a damaged one to
    // .bad. A reader gets nullptr for any such file. The first to open a file that was not closed
    // checks it, and others, readers too, wait for that up to 10 s. What a reader found wrong is
    // remembered until a writer opens the file or it changes, once the file is a few seconds old.
    // nullptr too on the UI thread or for no path; `result` says why.
    //
    // One process uses the files: the app, with its phone page and its recorder.
    //
    // A file of another layout, a newer build's too, reads as none. A writer's open puts it, or
    // another source's, aside: .old to .old9, eight at most. A writer that ends without a list, or
    // whose open fails, puts the file back; after a cut the next open does, a reader's too. So does
    // this build's own file when another build left one in its place, which goes aside. For that a
    // reader renames files, and deletes one known to have no whole list, such as one whose lists
    // were all rejected; it changes nothing else. A list of this build's that can't be moved back
    // now is Opened::busy, never `none` nor a new file.
    //
    // A file aside goes once each of its lists has a later one here, saved for good, and another
    // source's or program's once any list was. So a native save deletes a copied list of another
    // build's, and rejecting that save later brings nothing back. Nothing goes while it is not
    // known that the save outlasts a power cut: on a system that can't sync a folder, not before
    // the app is started again.
    //
    // Only when there are eight aside a writer's open lets one more go, with no list saved for
    // it: another program's or source's file, the one saved first before others; else another
    // layout's whose lists all have later ones elsewhere, for certain; else one the drive can't
    // read becomes .unreadable1 and so on. So with a login changed more than eight times and no
    // list saved for good, the lists of the first ones are lost. Files that can't tell their lists,
    // are damaged or may have the latest never go: with eight of those it is Opened::no_place. The
    // same where a folder can't be synced and this run made them all. Nor is a new file made while
    // there are nine, a swap having failed half way: that is Opened::busy until one is back.
    //
    // Which list is later its turn says, not the clock: one above all that were seen. A save that
    // could not read some file takes a turn 2^32 higher and marks it, for the list there may have
    // a higher one yet. A list saved as copied, verified or behind takes the lowest turn and the
    // mark, whatever is made of it later. A marked list covers none and is covered only by a save
    // of that list that read it. Every later layout must keep the step, the mark and the highest
    // turn, 2^62, and `source_fp` in `meta`, or have it taken for this source's.
    //
    // Damage met later, in a file that was closed whole: that read says Read::failed, and so do all
    // others until a writer is opened, or the save Fault::doubted, and that writer takes no more.
    // So after Read::failed open a writer, and after a failed write close it and open another: it
    // checks the file and sets a damaged one aside. A reader writes nothing down: after a restart
    // its first read of the damaged page fails again, and the same follows.
    static std::unique_ptr<SourceStore> open(const std::string &path, std::uint64_t source_fp,
                                             store::Role role, jobs::Job &job,
                                             store::Opened *result = nullptr);
    // Deletes the file and what lies beside it, or as much of it as it can. False when some is
    // left, while a writer has it, or when let go as it waits for a reader's check.
    static bool remove(const std::string &path, jobs::Job &job);
    // For a file a writer's open found Opened::unreadable again after a restart, never the first
    // time. It is renamed, not deleted, so that the bad part of the drive stays taken; three are
    // kept beside the newest once a list is saved. False when it can be read after all, or not be
    // renamed, or when somebody has the file.
    static bool set_aside_unreadable(const std::string &path, jobs::Job &job);
    // Whether a file was set aside, damaged or unreadable, since the last drop_bad().
    static bool has_bad(const std::string &path);
    ~SourceStore();
    SourceStore(const SourceStore &) = delete;
    SourceStore &operator=(const SourceStore &) = delete;

    // Gives back the memory of a reader that is idle: none of its pages is on the screen and none
    // is being asked for, which only its owner knows. The next page is read from the drive.
    void rest() const;

    // ---- reading: once open, never waits for a writer (Read::busy) ----
    store::ListInfo info(jobs::Job &job, store::Kind list) const;
    // Goes through the whole file, as the open of one that was not closed does.
    store::Read check(jobs::Job &job) const;
    store::Rows<store::CategoryRow> categories(jobs::Job &job, store::Kind list) const;
    store::Page<store::ChannelRow> channels(jobs::Job &job, const store::ChannelQuery &query,
                                            const store::Key &after = {},
                                            unsigned limit = 50) const;
    store::Page<store::TitleRow> titles(jobs::Job &job, const store::TitleQuery &query,
                                        const store::Key &after = {}, unsigned limit = 50) const;
    // Titles with every word of `query`, each as the start of a word, in (fold, id) order over
    // all kinds asked for.
    store::Page<store::SearchRow> search(jobs::Job &job, std::string_view query,
                                         store::KindMask kinds, const store::Key &after = {},
                                         unsigned limit = 50) const;
    store::SearchCount count(jobs::Job &job, std::string_view query, store::KindMask kinds) const;
    // In the order asked for; ids not in the lists are left out.
    store::Rows<store::TitleRow> by_ids(jobs::Job &job,
                                        std::span<const std::string_view> ids) const;
    // Of every country, and weak keys too: copy_groups() sorts them out. Lone rows (headers) are
    // copies of nothing and never among them. Its CopyItem is a row's
    // `copy` and `tvg_id`, and which source this store is of. By name, so none is missed across a
    // save; ask until there is no more.
    store::Page<store::ChannelRow> by_copy_key(jobs::Job &job, std::uint64_t key,
                                               const store::Key &after = {},
                                               unsigned limit = 500) const;
    // Live channels in the order asked for, whatever the keys' version; the rest are left out.
    store::Rows<store::ChannelRow> channels_by_id(jobs::Job &job,
                                                  std::span<const std::string_view> ids) const;
    store::Rows<store::Details> details(jobs::Job &job, std::string_view id) const;
    store::Rows<store::EpisodeRow> episodes(jobs::Job &job, std::string_view series) const;

    // One list's (key, id) pairs, a batch at a time: the file is free in between. By TMDB id in its
    // order. By norm, equal ones come together, in an order that means nothing but is the same each
    // time. Under one key the titles are in (fold, id) order.
    class Cursor
    {
      public:
        struct Item
        {
            std::int64_t tmdb = 0;
            std::string norm, id;
        };
        static constexpr unsigned kMost = 2000;
        // Appends up to `limit`, 1 to kMost; none appended with Read::ok is the end.
        store::Read next(jobs::Job &job, std::vector<Item> *out, unsigned limit = 500);

      private:
        friend class SourceStore;
        Cursor(const SourceStore &store, store::Kind kind, bool by_norm)
            : store_(store), kind_(kind), by_norm_(by_norm)
        {
        }
        const SourceStore &store_;
        store::Kind kind_;
        bool by_norm_;
        std::int64_t gen_ = 0;
        struct
        {
            std::int64_t key = INT64_MIN, rank = -1;
            // Of the norms that share the hash `key`: this one's titles, then the one's at `other`.
            std::string norm;
            std::vector<std::string> done;
            std::optional<std::int64_t> other;
            bool fresh = true;
        } at_;
    };
    Cursor by_tmdb(store::Kind kind) const
    {
        return {*this, kind, false};
    }
    Cursor by_norm(store::Kind kind) const
    {
        return {*this, kind, true};
    }

    // The whole live list in the provider's order, whatever the keys' version, a batch at a time:
    // the file is free in between.
    class ChannelScan
    {
      public:
        static constexpr unsigned kMost = 2000;
        // Texts in a batch, about; its last row may go over it.
        static constexpr std::size_t kMostBytes = std::size_t{2} << 20;
        // Appends up to `limit`, 1 to kMost; none appended with Read::ok is the end.
        store::Read next(jobs::Job &job, std::vector<store::ChannelRow> *out,
                         unsigned limit = kMost);

      private:
        friend class SourceStore;
        explicit ChannelScan(const SourceStore &store) : store_(store)
        {
        }
        const SourceStore &store_;
        std::int64_t gen_ = 0, pos_ = 0;
    };
    ChannelScan scan() const
    {
        return ChannelScan(*this);
    }

    // ---- writing: Role::writer only ----
    // One list's new generation: stage() and categories(), then order_chunk() until done, then
    // flip(). Left before flip(), the old list stays and prune() clears the rest. After a false
    // or failed answer nothing more is written; fault() says why. The job and the store must
    // outlive it.
    class Writer
    {
      public:
        ~Writer();
        Writer(const Writer &) = delete;
        Writer &operator=(const Writer &) = delete;
        bool stage(std::span<const store::ChannelIn> rows);
        bool stage(std::span<const store::TitleIn> rows);
        bool categories(std::span<const store::CategoryRow> rows);
        enum class Step : std::uint8_t
        {
            more,
            done,
            failed,
        };
        Step order_chunk();
        bool flip();
        void abandon();
        store::Fault fault() const
        {
            return fault_;
        }

      private:
        friend class SourceStore;
        Writer(SourceStore &store, store::Kind kind, std::uint64_t saved, store::ListNote note,
               jobs::Job &job);
        bool begin();
        bool usable();
        void fail(bool cancelled);
        bool order_rows();
        bool place_channels();
        bool order_keys();
        void end();
        SourceStore &store_;
        const store::Kind kind_;
        const std::uint64_t saved_;
        const store::ListNote note_;
        jobs::Job &job_;
        struct Sorting;
        std::unique_ptr<Sorting> sorting_;
        std::int64_t gen_ = 0, old_gen_ = 0, pages_ = 0, staged_ = 0, rank_ = 0, version_ = 0;
        bool begun_ = false, ordered_ = false, ended_ = false;
        store::Fault fault_ = store::Fault::none;
    };
    // `saved`: unix time. nullptr while another Writer is alive (Fault::failed), when the file
    // is in doubt (Fault::doubted) or can't be written, or for a note too long; `why` says so.
    std::unique_ptr<Writer> write(store::Kind list, std::uint64_t saved, jobs::Job &job,
                                  store::ListNote note = {}, store::Fault *why = nullptr);
    // Changes a saved list's origin. Reject only one saved as copied: another build's file may
    // have gone for one saved as native. False too when `gen` is no longer the current one, or was
    // rejected.
    bool mark(jobs::Job &job, store::Kind list, std::int64_t gen, store::Origin origin);
    // After a list was saved here: deletes a damaged file set aside before, and counts an
    // unreadable one, which stays, no longer.
    bool drop_bad();
    // Deletes what no list uses, in small transactions, and shrinks the file, but for the room the
    // largest list's next save will need. True once nothing is left.
    bool prune(jobs::Job &job);
    // One transaction each, up to kBatchRows rows.
    bool save_details(jobs::Job &job, std::span<const store::Details> rows);
    bool save_episodes(jobs::Job &job, std::string_view series, std::uint64_t saved,
                       std::span<const store::EpisodeRow> rows);

    // Every statement it runs on rows, for the tests to look at the plans.
    static std::span<const char *const> statements();

    struct Connection;
    struct File;

  private:
    class Snapshot;
    class Search;
    SourceStore(std::shared_ptr<File> file, std::shared_ptr<Connection> connection,
                store::Role role, std::uint64_t source_fp);
    bool prune_rows(jobs::Job &job);
    bool set_origin(jobs::Job &job, store::Kind list, std::int64_t gen, store::Origin origin);
    bool add_details(jobs::Job &job, std::span<const store::Details> rows);
    bool add_episodes(jobs::Job &job, std::string_view series, std::uint64_t saved,
                      std::span<const store::EpisodeRow> rows);
    bool may_write();
    void settle(bool changed);
    bool settled(bool ok);
    std::shared_ptr<File> file_;
    std::shared_ptr<Connection> connection_;
    const store::Role role_;
    const std::uint64_t source_fp_;
    bool writing_ = false;
    bool unmarked_ = false;  // no memory to mark the file clean: tried again later
    bool sort_left_ = false; // a Writer ended on the UI thread: its .sort file may be there
};
} // namespace ptv
