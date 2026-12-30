// ProsperoTV - One source's channels, films and series in a SQLite file, read a page at a time.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/source_store.hpp"
#include "iptv_store.h"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/title_keys.hpp"
#include <sqlite3.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ptv
{
using namespace store;
namespace
{
constexpr int kLayout = 2;                   // user_version
constexpr sqlite3_int64 kMagic = 0x50545653; // application_id, "PTVS"
constexpr std::int64_t kTickSeconds = 2;     // no drive's file times are coarser
constexpr int kWriterWaitsMs = 2000;
constexpr int kCheckWaitsMs = 10000;      // for a reader that checks the file as it opens it
constexpr int kLookWaitsMs = 100;         // for one file set aside, twice
constexpr int kMarkWaitsMs = 500;         // to mark the file clean; its job may be let go
constexpr unsigned kCandidates = 50;      // rows a search looks at between two cancel checks
constexpr unsigned kPageBatches = 20;     // of those, for one page
constexpr unsigned kCountBatches = 40;    // and for a count
constexpr std::size_t kMostTerms = 1024;  // more words than this start so: every title is read
constexpr std::int64_t kMarkEvery = 64;   // ranks from one row of `mark` to the next
constexpr unsigned kBatchEntries = 20000; // index rows in one transaction, at most
// Of a row where its key does not belong, or with a key of another type: a search by key misses it,
// and what goes on after it may never end. quick_check passes such a file.
constexpr int kMisplaced = SQLITE_CORRUPT | 0xff << 8;
constexpr std::int64_t kKnownDamaged = -1; // the flag `clean` of a file with one
constexpr unsigned kWordRanks = 128;       // titles in one row of `word`, at most
constexpr unsigned kVacuumPages = 256;     // given back in one transaction: it fits the cache
constexpr std::size_t kRowMemory = 1 << 19, kKeyMemory = 1 << 18; // to sort in, then a run
constexpr std::size_t kMergeMemory = 1 << 19; // the blocks of the runs merged at once

// Measured with tools/bench-source-store.sh. Every table a save fills begins with gen, and a new
// gen is the largest: rows are appended in key order, and no page is written twice.
constexpr const char *kNewFile = "PRAGMA page_size=8192;" // on any other they would write
                                 "PRAGMA auto_vacuum=INCREMENTAL;";
constexpr const char *kPragmas = "PRAGMA cache_size=-4096;"
                                 "PRAGMA mmap_size=0;"
                                 "PRAGMA secure_delete=OFF;" // freed pages are not written again
                                 "PRAGMA journal_mode=DELETE;"
                                 "PRAGMA synchronous=NORMAL;";
// A row's `words` is NULL when its fold shows them all, each at the start of a word.
// The part of a file that every build reads in every other's, so it never changes: application_id,
// the layout in user_version, and this table. A row is a whole list in the file (0 live, 1 movies,
// 2 series). Of two files the higher turn has the later list; no clock is asked.
constexpr const char *kKept = "CREATE TABLE kept(list INTEGER PRIMARY KEY,turn INTEGER)";
constexpr const char *kSchema =
    "CREATE TABLE meta(key TEXT PRIMARY KEY,value) WITHOUT ROWID;"
    "CREATE TABLE list(name TEXT PRIMARY KEY,gen INTEGER,saved INTEGER,source_fp INTEGER,"
    "state INTEGER,rows INTEGER,origin INTEGER,keys INTEGER,behind INTEGER,known BLOB,extra BLOB) "
    "WITHOUT ROWID;"
    "CREATE TABLE channel(gen INTEGER,pos INTEGER,id TEXT,name TEXT,fold TEXT,"
    "country TEXT,copy_key INTEGER,quality INTEGER,weak INTEGER,lone INTEGER,cat INTEGER,number "
    "INTEGER,logo "
    "TEXT,url TEXT,"
    "tvg_id TEXT,tvg_name TEXT,first_seen INTEGER,extra BLOB,words TEXT,PRIMARY KEY(gen,pos)) "
    "WITHOUT ROWID;"
    "CREATE TABLE alt(gen INTEGER,pos INTEGER,slot INTEGER,url TEXT,grp TEXT,"
    "PRIMARY KEY(gen,pos,slot)) WITHOUT ROWID;"
    "CREATE TABLE title(gen INTEGER,rank INTEGER,id TEXT,name TEXT,fold TEXT,tmdb INTEGER,"
    "year INTEGER,cat INTEGER,added INTEGER,adult INTEGER,logo TEXT,rating INTEGER,ext TEXT,"
    "words TEXT,PRIMARY KEY(gen,rank)) WITHOUT ROWID;"
    // Some of a list's keys in name order, to begin looking for the others from.
    "CREATE TABLE mark(gen INTEGER,fold TEXT,id TEXT,rank INTEGER,PRIMARY KEY(gen,fold,id)) "
    "WITHOUT ROWID;"
    // Every index over a list's rows (i_...), for channels and titles alike.
    "CREATE TABLE entry(gen INTEGER,ix INTEGER,a INTEGER,b INTEGER,at INTEGER,"
    "PRIMARY KEY(gen,ix,a,b,at)) WITHOUT ROWID;"
    // The ranks of the titles with a word, some in a row: `last`, and in `ranks` those before it,
    // each as its distance from the one before it.
    "CREATE TABLE word(gen INTEGER,w TEXT,last INTEGER,ranks BLOB,PRIMARY KEY(gen,w,last)) "
    "WITHOUT ROWID;"
    "CREATE TABLE cat(gen INTEGER,cat INTEGER,name TEXT,titles INTEGER,adult INTEGER,pos INTEGER,"
    "PRIMARY KEY(gen,cat)) WITHOUT ROWID;"
    "CREATE TABLE detail(id TEXT PRIMARY KEY,plot TEXT,cast_names TEXT,genre TEXT,poster TEXT,"
    "complete INTEGER) WITHOUT ROWID;"
    "CREATE TABLE episode(series TEXT,gen INTEGER,season INTEGER,number INTEGER,id TEXT,name TEXT,"
    "still TEXT,ext TEXT,plot TEXT,PRIMARY KEY(series,gen,season,number,id)) WITHOUT ROWID;";

// entry.ix, and what a and b hold. `at` is the row's own key: a channel's pos, a title's rank.
// A hash may be shared: the row says whose it is.
enum : int
{
    i_id = 1,   // hash of the id, 0
    i_cat,      // category, 0
    i_newest,   // category, ~added
    i_tmdb,     // TMDB id, 0
    i_norm,     // hash of the norm, 0
    i_name,     // channels: 0, rank
    i_cat_name, // channels: category, rank
    i_copy,     // copy key, rank
};

enum Sql : unsigned
{
    s_meta,
    s_set_meta,
    s_set_clean,
    s_journal,
    s_list,
    s_any_ready,
    s_kept,
    s_keep,
    s_unkeep,
    s_set_origin,
    s_add_list,
    s_flip,
    s_channels,
    s_channels_by,
    s_channel_at,
    s_channel_key,
    s_alts,
    s_alts_of,
    s_titles,
    s_titles_by,
    s_title_at,
    s_title_key,
    s_title_keys,
    s_mark,
    s_cats,
    s_term,
    s_term_rank,
    s_detail,
    s_episodes,
    s_add_channel,
    s_add_alt,
    s_add_title,
    s_add_entry,
    s_add_mark,
    s_add_word,
    s_add_cat,
    s_add_detail,
    s_add_episode,
    s_channel_gen,
    s_drop_channels,
    s_drop_alts,
    s_title_gen,
    s_drop_titles,
    s_mark_gen,
    s_drop_marks,
    s_cat_gen,
    s_drop_cats,
    s_entry_gen,
    s_entries,
    s_drop_entries,
    s_word_gen,
    s_words,
    s_drop_words,
    s_episode_lists,
    s_drop_episodes,
    s_last_gen,
    s_rollback,
    s_count,
};
#define PTV_CHANNEL                                                                                \
    "SELECT t.id,t.name,t.fold,t.country,t.copy_key,t.quality,t.cat,t.number,t.logo,t.url,"        \
    "t.tvg_id,t.tvg_name,t.first_seen,t.extra,t.words,t.pos,t.weak,t.lone FROM "
#define PTV_TITLE                                                                                  \
    "SELECT t.id,t.name,t.fold,t.tmdb,t.year,t.cat,t.added,t.adult,t.logo,t.rating,t.ext,t.words " \
    "FROM "
// CROSS JOIN: SQLite keeps the order of the two.
#define PTV_BY(table, key)                                                                         \
    "entry e CROSS JOIN " table " t ON t.gen=e.gen AND t." key "=e.at "                            \
    "WHERE e.gen=?1 AND e.ix=?2 AND e.a=?3 AND (e.b,e.at)>=(?4,?5) ORDER BY e.b,e.at LIMIT ?6"
#define PTV_RANKED                                                                                 \
    "entry e CROSS JOIN channel t ON t.gen=e.gen AND t.pos=e.at "                                  \
    "WHERE e.gen=?1 AND e.a=0 AND e.b=?2 AND e.ix=?3"
#define PTV_LAST(table) "ifnull((SELECT max(gen) FROM " table " WHERE gen<?1),0)"
constexpr const char *kSql[] = {
    "SELECT value FROM meta WHERE key=?1",
    "INSERT OR REPLACE INTO meta VALUES(?1,?2)",
    "UPDATE meta SET value=1 WHERE key='clean'",
    "PRAGMA journal_mode=DELETE",
    "SELECT gen,saved,source_fp,state,rows,origin,keys,behind,known,extra FROM list WHERE name=?1",
    "SELECT 1 FROM kept WHERE list>=0 LIMIT 1",
    "SELECT list,turn FROM kept WHERE list>=-3", // doubt_row() of each kind too
    "INSERT OR REPLACE INTO kept VALUES(?1,?2)",
    "DELETE FROM kept WHERE list=?1",
    "UPDATE list SET origin=?4 WHERE name=?1 AND gen=?2 AND source_fp=?3 AND state=1 "
    "AND origin<>3", // Origin::rejected: its rows may be gone
    "INSERT OR IGNORE INTO list VALUES(?1,0,0,?2,0,0,0,0,0,NULL,NULL)",
    "INSERT OR REPLACE INTO list VALUES(?1,?2,?3,?4,1,?5,?6,?7,?8,?9,?10)",
    PTV_CHANNEL "channel t WHERE gen=?1 AND pos>=?2 ORDER BY pos LIMIT ?3",
    PTV_CHANNEL PTV_BY("channel", "pos"),
    PTV_CHANNEL PTV_RANKED,
    "SELECT t.fold,t.id FROM " PTV_RANKED,
    "SELECT url,grp FROM alt WHERE gen=?1 AND pos=?2 ORDER BY slot",
    "SELECT pos,url,grp FROM alt WHERE gen=?1 AND pos>=?2 AND pos<=?3 ORDER BY pos,slot",
    PTV_TITLE "title t WHERE gen=?1 AND rank>=?2 ORDER BY rank LIMIT ?3",
    PTV_TITLE PTV_BY("title", "rank"),
    PTV_TITLE "title t WHERE gen=?1 AND rank=?2",
    "SELECT fold,id FROM title WHERE gen=?1 AND rank=?2",
    "SELECT e.a,e.at,t.id,t.name FROM entry e CROSS JOIN title t ON t.gen=e.gen AND "
    "t.rank=e.at WHERE e.gen=?1 AND e.ix=?2 AND (e.a,e.b,e.at)>(?3,0,?4) "
    "ORDER BY e.a,e.b,e.at",
    "SELECT rank FROM mark WHERE gen=?1 AND (fold,id)<=(?2,?3) ORDER BY fold DESC,id DESC LIMIT 1",
    "SELECT cat,name,titles,adult,pos FROM cat WHERE gen=?1 ORDER BY cat",
    "SELECT w FROM word WHERE gen=?1 AND w>=?2 AND w<?3 ORDER BY w LIMIT 1",
    "SELECT last,ranks FROM word WHERE gen=?1 AND w=?2 AND last>=?3 ORDER BY last LIMIT 1",
    "SELECT id,plot,cast_names,genre,poster,complete FROM detail WHERE id=?1",
    "SELECT season,number,id,name,still,ext,plot FROM episode WHERE series=?1 AND gen=?2 "
    "ORDER BY season,number,id",
    "INSERT INTO channel "
    "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19)",
    "INSERT INTO alt VALUES(?1,?2,?3,?4,?5)",
    "INSERT INTO title VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14)",
    "INSERT INTO entry VALUES(?1,?2,?3,?4,?5)",
    "INSERT INTO mark VALUES(?1,?2,?3,?4)",
    "INSERT INTO word VALUES(?1,?2,?3,?4)",
    "INSERT OR REPLACE INTO cat VALUES(?1,?2,?3,?4,?5,?6)",
    "INSERT OR REPLACE INTO detail VALUES(?1,?2,?3,?4,?5,?6)",
    "INSERT OR REPLACE INTO episode VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)",
    "SELECT gen,pos FROM channel WHERE gen>?1 ORDER BY gen,pos LIMIT 1",
    "DELETE FROM channel WHERE gen=?1 AND pos<?2",
    "DELETE FROM alt WHERE gen=?1 AND pos<?2",
    "SELECT gen,rank FROM title WHERE gen>?1 ORDER BY gen,rank LIMIT 1",
    "DELETE FROM title WHERE gen=?1 AND rank<?2",
    "SELECT gen FROM mark WHERE gen>?1 ORDER BY gen LIMIT 1",
    "DELETE FROM mark WHERE gen=?1",
    "SELECT gen FROM cat WHERE gen>?1 ORDER BY gen LIMIT 1",
    "DELETE FROM cat WHERE gen=?1",
    "SELECT gen FROM entry WHERE gen>?1 ORDER BY gen LIMIT 1",
    "SELECT ix,a,b,at FROM entry WHERE gen=?1 ORDER BY ix,a,b,at LIMIT ?2",
    "DELETE FROM entry WHERE gen=?1 AND (ix,a,b,at)<=(?2,?3,?4,?5)",
    "SELECT gen FROM word WHERE gen>?1 ORDER BY gen LIMIT 1",
    "SELECT w,last FROM word WHERE gen=?1 ORDER BY w,last LIMIT ?2",
    "DELETE FROM word WHERE gen=?1 AND (w,last)<=(?2,?3)",
    "SELECT name,gen FROM list WHERE name>?1 AND name<'episodes;' ORDER BY name LIMIT 1",
    "DELETE FROM episode WHERE series=?1 AND gen<?2",
    "SELECT max(ifnull((SELECT max(gen) FROM list WHERE name IN('live','movies','series') AND "
    "gen<?1),0)," PTV_LAST("channel") "," PTV_LAST("alt") "," PTV_LAST("title") "," PTV_LAST(
        "entry") "," PTV_LAST("mark") "," PTV_LAST("word") "," PTV_LAST("cat") ")",
    "ROLLBACK",
};
#undef PTV_LAST
#undef PTV_CHANNEL
#undef PTV_TITLE
#undef PTV_BY
#undef PTV_RANKED
static_assert(std::size(kSql) == s_count);

const char *list_name(Kind kind)
{
    constexpr const char *names[] = {"live", "movies", "series"};
    return names[static_cast<unsigned>(kind)];
}
constexpr std::string_view kEpisodes = "episodes:";

// The only look at whether a file is there.
enum class Presence : std::uint8_t
{
    absent,
    there,
    unknown, // the drive or the folder gave no answer: nothing is deleted or renamed for it
};
Presence presence(const std::string &path)
{
    struct stat file = {}; // not opened: closing it would drop this process's locks on it
    if (stat(path.c_str(), &file) == 0)
        return Presence::there;
    return errno == ENOENT || errno == ENOTDIR ? Presence::absent : Presence::unknown;
}
bool exists(const std::string &path) // or may
{
    return presence(path) != Presence::absent;
}
std::string journal_of(const std::string &path)
{
    return path + "-journal";
}
// SQLite's word for a file it could not open, but for want of handles: it is as good as before.
// Before anything else is asked of `db`, which forgets the reason.
int why_not_opened(sqlite3 *db, int result)
{
    if ((result & 0xff) != SQLITE_CANTOPEN || db == nullptr)
        return result;
    const int why = sqlite3_system_errno(db);
    return why == EMFILE || why == ENFILE ? SQLITE_NOMEM : result;
}

// Saved rows depend on word_byte, has_word and hash_of: a change to one is a new kLayout.
// ASCII letters and digits, and every byte of a longer character.
bool word_byte(char byte)
{
    const auto c = static_cast<unsigned char>(byte);
    return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool has_word(std::string_view text, std::string_view start)
{
    for (auto at = text.find(start); at != std::string_view::npos; at = text.find(start, at + 1))
        if (at == 0 || !word_byte(text[at - 1]))
            return true;
    return false;
}
bool only_digits(std::string_view word)
{
    return std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; });
}
std::size_t characters(std::string_view text)
{
    return static_cast<std::size_t>(
        std::count_if(text.begin(), text.end(),
                      [](char c) { return (static_cast<unsigned char>(c) >> 6) != 2; }));
}
// FNV-1a, for ids and norms in the index.
std::int64_t hash_of(std::string_view text)
{
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (const char c : text)
        hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return static_cast<std::int64_t>(hash);
}
// The first text after every one that starts so. UTF-8 has no 0xff.
std::string after_prefix(std::string_view prefix)
{
    std::string end(prefix);
    if (!end.empty())
        end.back() = static_cast<char>(static_cast<unsigned char>(end.back()) + 1);
    return end;
}
} // namespace

// One per path while any store of it is open.
struct SourceStore::File
{
    explicit File(std::string path) : path(std::move(path))
    {
    }
    const std::string path;
    enum class Holder : std::uint8_t
    {
        none,
        checker, // a reader that is the first to open the file
        writer,
    };
    std::mutex mutex;
    Holder holder = Holder::none;                       // mutex
    std::uint64_t source_fp = 0;                        // mutex; whom it was checked for
    std::vector<std::weak_ptr<Connection>> connections; // mutex; the readers'
    std::atomic<bool> checked{false}, replacing{false};
    std::atomic<bool> wanted{false};   // a read was refused, and none has gone through since
    std::atomic<KindMask> outdated{0}; // lists here with a later one in another build's file

    // The writer, between two transactions. One outgrows its cache and shuts readers out long
    // before it commits, and the next would begin at once: a refused reader, back within 100 ms,
    // would find it shut again and again.
    void give_way(const iptv::StoreWatch &watch)
    {
        for (int waited = 0; wanted.load() && waited < 150 && !watch.cancelled(); waited += 2)
            platform::sleep_ms(2);
        wanted.store(false);
    }

    // Waits for a checker, and for no writer.
    Opened claim(Holder as, const iptv::StoreWatch &watch)
    {
        for (int waited = 0;; waited += 2)
        {
            {
                const std::lock_guard lock(mutex);
                if (holder == Holder::writer)
                    return Opened::other_writer;
                if (holder == Holder::none)
                {
                    holder = as;
                    return Opened::ok;
                }
            }
            if (watch.cancelled())
                return Opened::cancelled;
            if (waited >= kCheckWaitsMs)
                return Opened::busy;
            platform::sleep_ms(2);
        }
    }
    void unclaim()
    {
        const std::lock_guard lock(mutex);
        holder = Holder::none;
    }
    bool held()
    {
        const std::lock_guard lock(mutex);
        return holder != Holder::none;
    }
    bool checked_for(std::uint64_t source)
    {
        const std::lock_guard lock(mutex);
        return checked.load() && source_fp == source;
    }
};

struct SourceStore::Connection
{
    std::mutex use; // one call at a time; and the writer that replaces the file closes it
    sqlite3 *db = nullptr;
    sqlite3_stmt *statements[s_count] = {};
    int error = SQLITE_OK;      // the first since it was cleared
    int detail = SQLITE_OK;     // the same with SQLite's extended code
    bool tuned = false;         // a reader's cache size is set
    int no_journal = SQLITE_OK; // why a mark that failed left it so: it may not write
    bool drive_failed = false;  // under a rollback or a mark, whatever `error` says: to be doubted

    Connection() = default;
    ~Connection()
    {
        close();
    }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;
    void close()
    {
        for (auto &statement : statements)
            sqlite3_finalize(std::exchange(statement, nullptr));
        sqlite3_close(std::exchange(db, nullptr));
        tuned = false;
    }
    int open(const std::string &path, int flags)
    {
        int result = sqlite3_open_v2(path.c_str(), &db, flags | SQLITE_OPEN_NOMUTEX, nullptr);
        result = why_not_opened(db, result);
        if (result == SQLITE_IOERR && db != nullptr)
            result = sqlite3_extended_errcode(db);
        if (result != SQLITE_OK)
            close();
        return result == SQLITE_IOERR_NOMEM ? SQLITE_NOMEM : result;
    }
    void note(int result)
    {
        if (error == SQLITE_OK && result != SQLITE_OK && result != SQLITE_ROW &&
            result != SQLITE_DONE)
        {
            result = why_not_opened(db, result);
            error = detail = result == SQLITE_IOERR_NOMEM ? SQLITE_NOMEM : result;
            if (error == SQLITE_IOERR && db != nullptr)
                if (const int code = sqlite3_extended_errcode(db); (code & 0xff) == SQLITE_IOERR)
                    detail = code;
        }
    }
    // Its end is prepared first: that should not fail for lack of memory.
    bool begin(const char *how)
    {
        if (auto *&rollback = statements[s_rollback]; rollback == nullptr)
            note(sqlite3_prepare_v3(db, kSql[s_rollback], -1, SQLITE_PREPARE_PERSISTENT, &rollback,
                                    nullptr));
        return end() && error == SQLITE_OK && run(how);
    }
    void note_drive(int result)
    {
        drive_failed |= (result & 0xff) == SQLITE_IOERR && result != SQLITE_IOERR_NOMEM;
    }
    // Undoes what is not committed. False when it can't yet, for lack of memory: the next use does.
    bool end()
    {
        if (db == nullptr || sqlite3_get_autocommit(db))
            return true;
        const int result = sqlite3_step(statements[s_rollback]);
        sqlite3_reset(statements[s_rollback]);
        note_drive(result);
        if (sqlite3_get_autocommit(db))
            return true;
        note(result);
        note(SQLITE_NOMEM);
        return false;
    }
    std::int64_t pragma(const char *sql)
    {
        sqlite3_stmt *statement = nullptr;
        std::int64_t value = -1;
        int result = sqlite3_prepare_v2(db, sql, -1, &statement, nullptr);
        if (result == SQLITE_OK && (result = sqlite3_step(statement)) == SQLITE_ROW)
            value = sqlite3_column_int64(statement, 0);
        note(result);
        sqlite3_finalize(statement);
        return value;
    }
    bool run(const char *sql)
    {
        const int result = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
        note(result);
        return result == SQLITE_OK;
    }
};

namespace
{
using Connection = SourceStore::Connection;

// A statement in use: bound in order, reset at the end. Bound texts must outlive it.
class Query
{
  public:
    template <class... Values>
    Query(Connection &connection, Sql sql, const Values &...values) : connection_(connection)
    {
        auto *&statement = connection.statements[sql];
        if (statement == nullptr)
            connection.note(sqlite3_prepare_v3(connection.db, kSql[sql], -1,
                                               SQLITE_PREPARE_PERSISTENT, &statement, nullptr));
        statement_ = statement;
        (bind(values), ...);
    }
    ~Query()
    {
        if (statement_ == nullptr)
            return;
        sqlite3_reset(statement_);
        sqlite3_clear_bindings(statement_);
    }
    Query(const Query &) = delete;
    Query &operator=(const Query &) = delete;
    template <class Value> void bind(const Value &value)
    {
        if (statement_ == nullptr)
            return;
        ++bound_;
        if constexpr (std::is_same_v<Value, std::optional<std::int64_t>>)
            connection_.note(value ? sqlite3_bind_int64(statement_, bound_, *value)
                                   : sqlite3_bind_null(statement_, bound_));
        else if constexpr (std::is_same_v<Value, std::nullptr_t>)
            connection_.note(sqlite3_bind_null(statement_, bound_));
        // A 64-bit hash keeps its bits: SQLite's integers are signed.
        else if constexpr (std::is_integral_v<Value> || std::is_enum_v<Value>)
            connection_.note(
                sqlite3_bind_int64(statement_, bound_, static_cast<sqlite3_int64>(value)));
        else
        {
            const std::string_view text(value);
            connection_.note(sqlite3_bind_text(statement_, bound_, text.data() ? text.data() : "",
                                               static_cast<int>(text.size()), SQLITE_STATIC));
        }
    }
    void bind_blob(std::string_view bytes)
    {
        ++bound_;
        if (statement_ != nullptr)
            connection_.note(sqlite3_bind_blob(statement_, bound_, bytes.data(),
                                               static_cast<int>(bytes.size()), SQLITE_STATIC));
    }
    bool row()
    {
        if (statement_ == nullptr || connection_.error != SQLITE_OK)
            return false;
        const int result = sqlite3_step(statement_);
        connection_.note(result);
        return result == SQLITE_ROW;
    }
    // A statement with no rows.
    bool done()
    {
        return !row() && connection_.error == SQLITE_OK;
    }
    std::int64_t number(int column) const
    {
        return sqlite3_column_int64(statement_, column);
    }
    bool null(int column) const
    {
        return sqlite3_column_type(statement_, column) == SQLITE_NULL;
    }
    // Good until the next row.
    std::string_view text(int column) const
    {
        const auto *bytes = static_cast<const char *>(sqlite3_column_blob(statement_, column));
        const int size = sqlite3_column_bytes(statement_, column);
        return bytes != nullptr && size > 0
                   ? std::string_view(bytes, static_cast<std::size_t>(size))
                   : std::string_view();
    }
    std::optional<std::int64_t> maybe(int column) const
    {
        return null(column) ? std::nullopt : std::optional(number(column));
    }

  private:
    Connection &connection_;
    sqlite3_stmt *statement_ = nullptr;
    int bound_ = 0;
};

// After a mark in place. Lack of memory passes: it is tried again then.
void journal_again(Connection &connection)
{
    const int before = std::exchange(connection.error, SQLITE_OK);
    {
        Query back(connection, s_journal);
        const bool done = back.row() && back.text(0) == "delete";
        connection.no_journal = done                               ? SQLITE_OK
                                : connection.error == SQLITE_NOMEM ? SQLITE_NOMEM
                                                                   : SQLITE_IOERR;
    }
    connection.error = before;
}

// Undone unless committed.
class Transaction
{
  public:
    Transaction(Connection &connection, jobs::Job &job)
        : connection_(connection), job_(job),
          open_(connection.error == SQLITE_OK && journaled(connection) &&
                connection.begin("BEGIN IMMEDIATE"))
    {
    }
    ~Transaction()
    {
        (void)connection_.end();
    }
    Transaction(const Transaction &) = delete;
    Transaction &operator=(const Transaction &) = delete;
    bool commit()
    {
        if (!open_ || connection_.error != SQLITE_OK)
            return false;
        // SQLite calls it with readers shut out and nothing of the commit written yet.
        sqlite3_commit_hook(
            connection_.db,
            [](void *job)
            {
                (void)static_cast<jobs::Job *>(job)->checkpoint("store/commit");
                return 0;
            },
            &job_);
        open_ = !connection_.run("COMMIT");
        sqlite3_commit_hook(connection_.db, nullptr, nullptr);
        return !open_;
    }

  private:
    static bool journaled(Connection &connection)
    {
        if (connection.no_journal == SQLITE_NOMEM)
            journal_again(connection);
        connection.note(connection.no_journal);
        return connection.no_journal == SQLITE_OK;
    }
    Connection &connection_;
    jobs::Job &job_;
    bool open_;
};

// The job's cancel reaches SQLite's long statements while it lives. A transaction left open is
// ended first: SQLite refuses pragmas inside one as if they were wrong.
class Watched
{
  public:
    Watched(Connection &connection, const jobs::Job &job, int busy_ms)
        : watch{&job.store(), busy_ms}, connection_(connection)
    {
        connection.error = SQLITE_OK;
        (void)connection.end();
        watch.attach(connection.db);
    }
    ~Watched()
    {
        if (connection_.db == nullptr)
            return;
        sqlite3_progress_handler(connection_.db, 0, nullptr, nullptr);
        sqlite3_busy_handler(connection_.db, nullptr, nullptr);
    }
    Watched(const Watched &) = delete;
    Watched &operator=(const Watched &) = delete;
    const iptv::StoreWatch watch;

  private:
    Connection &connection_;
};

std::optional<std::int64_t> meta(Connection &connection, std::string_view key)
{
    Query query(connection, s_meta, key);
    return query.row() ? query.maybe(0) : std::nullopt;
}
bool set_meta(Connection &connection, std::string_view key, std::int64_t value)
{
    return Query(connection, s_set_meta, key, value).done();
}

std::mutex g_files_mutex;
std::map<std::string, std::weak_ptr<SourceStore::File>> g_files;
sqlite3_file *main_file(sqlite3 *db)
{
    sqlite3_file *file = nullptr;
    if (sqlite3_file_control(db, "main", SQLITE_FCNTL_FILE_POINTER, &file) != SQLITE_OK)
        return nullptr;
    return file && file->pMethods ? file : nullptr;
}
// The drive could not give what is there: EIO is a "corrupt file system" to SQLite. Not a write, a
// lock or a delete that failed.
bool read_failed(int error)
{
    return error == SQLITE_IOERR_READ || error == SQLITE_IOERR_CORRUPTFS;
}
// The numbers at the start of the file, as they lie there; zeros when it has none.
struct Header
{
    explicit Header(sqlite3 *db)
    {
        auto *file = main_file(db);
        const int result =
            file ? file->pMethods->xRead(file, bytes, sizeof bytes, 0) : SQLITE_CANTOPEN;
        error = result;
        known = result == SQLITE_OK || result == SQLITE_IOERR_SHORT_READ;
        if (result != SQLITE_OK)
            std::fill(std::begin(bytes), std::end(bytes), static_cast<unsigned char>(0));
    }
    std::uint32_t number(std::size_t at) const
    {
        return static_cast<std::uint32_t>(bytes[at]) << 24 |
               static_cast<std::uint32_t>(bytes[at + 1]) << 16 |
               static_cast<std::uint32_t>(bytes[at + 2]) << 8 | bytes[at + 3];
    }
    std::uint32_t changes() const
    {
        return number(24);
    }
    // None was ever made in it. For a file SQLite could read.
    bool no_table() const
    {
        return number(40) == 0;
    }
    // Else SQLite goes by the file's size.
    bool page_count_valid() const
    {
        return number(28) != 0 && number(92) == changes();
    }
    bool ours() const
    {
        return number(68) == kMagic;
    }
    int layout() const
    {
        return static_cast<int>(number(60));
    }
    unsigned char bytes[100] = {};
    bool known = false;    // else it could not be read
    int error = SQLITE_OK; // why
};

// What tells one state of a file from another without going through it.
struct Look
{
    explicit Look(const std::string &path)
    {
        there = stat(path.c_str(), &file) == 0;
        sqlite3 *db = nullptr; // through SQLite, which keeps this process's locks on the file
        if (there && sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX,
                                     nullptr) == SQLITE_OK)
            changes = Header(db).changes();
        sqlite3_close(db);
    }
    bool operator==(const Look &other) const
    {
        return there && other.there && file.st_ino == other.file.st_ino &&
               file.st_size == other.file.st_size &&
               file.st_mtim.tv_sec == other.file.st_mtim.tv_sec &&
               file.st_mtim.tv_nsec == other.file.st_mtim.tv_nsec && changes == other.changes;
    }
    bool there = false;
    struct stat file = {};
    std::uint32_t changes = 0;
};
// Why readers got no store, for as long as the file is the one they were told of: a check is not
// made again for each. A writer that opens the file, or removes it, clears it.
struct Refusal
{
    std::uint64_t source_fp = 0;
    Opened result = Opened::ok;
    Look file;
};
std::map<std::string, Refusal> g_refusals; // g_files_mutex
// `before` and `now`: from before the file was looked at. One written within a tick of that, or in
// the future, may be replaced and look the same: it is looked at again next time.
void refuse(const std::string &path, std::uint64_t source_fp, Opened result, const Look &before,
            std::int64_t now)
{
    if (now - static_cast<std::int64_t>(before.file.st_mtim.tv_sec) <= kTickSeconds)
        return;
    const std::lock_guard lock(g_files_mutex);
    g_refusals.insert_or_assign(path, Refusal{source_fp, result, before});
}
void forget_refusal(const std::string &path)
{
    const std::lock_guard lock(g_files_mutex);
    g_refusals.erase(path);
}
Opened refused(const std::string &path, std::uint64_t source_fp, const Look &now)
{
    const std::lock_guard lock(g_files_mutex);
    const auto found = g_refusals.find(path);
    return found != g_refusals.end() && found->second.source_fp == source_fp &&
                   found->second.file == now
               ? found->second.result
               : Opened::ok;
}
// Why a file is looked at by whoever opens it next, whatever its flag says. The worst counts.
enum class Doubt
{
    drive,   // it failed under the file
    damaged, // SQLite says so: a check tells
    known,   // rows out of order: no check sees that
};
std::map<std::string, Doubt> g_doubts; // g_files_mutex; outlives every store of the file
std::optional<Doubt> doubted(const std::string &path)
{
    const std::lock_guard lock(g_files_mutex);
    const auto found = g_doubts.find(path);
    return found == g_doubts.end() ? std::nullopt : std::optional(found->second);
}
bool damaged(const std::string &path) // or said to be
{
    return doubted(path) >= Doubt::damaged;
}
void forget_doubt(const std::string &path)
{
    const std::lock_guard lock(g_files_mutex);
    g_doubts.erase(path);
}
// It is the file's, wherever that lies.
void move_doubt(const std::string &from, const std::string &to)
{
    const std::lock_guard lock(g_files_mutex);
    g_doubts.erase(to);
    if (auto held = g_doubts.extract(from))
    {
        held.key() = to;
        g_doubts.insert(std::move(held));
    }
}
// The highest turn seen in any of a store's files since the app was started; every store it opens
// may be the last for a while.
std::map<std::string, std::int64_t> g_turns; // g_files_mutex
std::int64_t highest_turn(const std::string &path, std::int64_t seen = 0)
{
    const std::lock_guard lock(g_files_mutex);
    auto &highest = g_turns[path];
    return highest = std::max(highest, seen);
}
// A mistake of ours, not the drive's. A damaged file may cause SQLITE_CONSTRAINT too.
void report(int error)
{
    if (error &= 0xff; error == SQLITE_CONSTRAINT || error == SQLITE_MISUSE)
        diag::log("source store: SQLite refused what it was asked, error %d", error);
}
// SQLITE_ERROR too: every statement is known to be good, so a table is no longer what it was made
// as.
bool is_damage(int error)
{
    error &= 0xff;
    return error == SQLITE_CORRUPT || error == SQLITE_NOTADB || error == SQLITE_ERROR;
}
void doubt(SourceStore::File &file, int error)
{
    const auto why = error == kMisplaced ? Doubt::known
                     : is_damage(error)  ? Doubt::damaged
                                         : Doubt::drive;
    {
        const std::lock_guard lock(g_files_mutex);
        auto &worst = g_doubts.try_emplace(file.path, why).first->second;
        worst = std::max(worst, why);
    }
    if (why != Doubt::drive)
        file.checked.store(false);
}
// One spelling for a file: without "//", "/./" and "folder/..". The app's folders are no links.
std::string plain(std::string_view path)
{
    const bool rooted = path.starts_with('/');
    std::vector<std::string_view> parts;
    while (!path.empty())
    {
        const auto part = path.substr(0, path.find('/'));
        path.remove_prefix(std::min(part.size() + 1, path.size()));
        if (part.empty() || part == ".")
            continue;
        if (part != "..")
            parts.push_back(part);
        else if (!parts.empty() && parts.back() != "..")
            parts.pop_back();
        else if (!rooted)
            parts.push_back(part);
    }
    std::string text;
    for (const auto part : parts)
        text.append(text.empty() && !rooted ? "" : "/").append(part);
    return text;
}
std::shared_ptr<SourceStore::File> file_of(const std::string &spelled)
{
    const auto path = plain(spelled);
    const std::lock_guard lock(g_files_mutex);
    std::erase_if(g_files, [](const auto &entry) { return entry.second.expired(); });
    auto file = g_files[path].lock();
    if (!file)
        g_files[path] = file = std::make_shared<SourceStore::File>(path);
    return file;
}

// Runs `replace` with no reader's connection open: SQLite must not see a file renamed or deleted
// under it. Readers get Read::busy meanwhile and open the new file afterwards. Under claim().
template <class Replace> bool replace_file(SourceStore::File &file, const Replace &replace)
{
    file.checked.store(false);
    file.replacing.store(true);
    std::vector<std::weak_ptr<Connection>> connections;
    {
        const std::lock_guard lock(file.mutex);
        connections = file.connections;
    }
    for (const auto &held : connections)
        if (const auto connection = held.lock())
        {
            const std::lock_guard lock(connection->use); // one page's read, at most
            connection->close();
        }
    const bool ok = replace(file.path);
    file.replacing.store(false);
    return ok;
}

// Whether a reader's connection is open, or being used; its writer's is not among them.
bool being_read(SourceStore::File &file)
{
    const std::lock_guard lock(file.mutex);
    return std::any_of(file.connections.begin(), file.connections.end(),
                       [](const auto &held)
                       {
                           const auto connection = held.lock();
                           if (!connection)
                               return false;
                           const std::unique_lock use(connection->use, std::try_to_lock);
                           return !use || connection->db != nullptr;
                       });
}
// A cut between a vacuum's commit and its truncate leaves pages past the end the header gives: they
// are dropped, as SQLite would have. Only by the writer, and with no reader that may use them; not
// when SQLite goes by the file's size instead of that count, nor beside a journal, which may put
// pages back.
bool ends_where_it_says(Connection &db, SourceStore::File &store, Role role, sqlite3_file *file)
{
    const auto size = db.pragma("PRAGMA page_size");
    sqlite3_int64 bytes = 0;
    if (db.error != SQLITE_OK || file->pMethods->xFileSize(file, &bytes) != SQLITE_OK)
        return false;
    const auto end = [&]
    {
        const Header header(db.db);
        return header.page_count_valid() ? header.number(28) * size : bytes;
    };
    if (bytes <= end())
        return true;
    // The journal of a cut transaction is played back here.
    if (role != Role::writer || !db.begin("BEGIN EXCLUSIVE"))
        return false;
    if (file->pMethods->xFileSize(file, &bytes) == SQLITE_OK && bytes > end() &&
        !exists(journal_of(store.path)) && !being_read(store))
    {
        diag::log("source store: cut from %lld to %lld bytes, as its header says",
                  static_cast<long long>(bytes), static_cast<long long>(end()));
        (void)file->pMethods->xTruncate(file, end());
    }
    (void)db.run("COMMIT");
    return db.end() && db.error == SQLITE_OK &&
           file->pMethods->xFileSize(file, &bytes) == SQLITE_OK && bytes <= end();
}
// Marks a file clean that is known to be whole; all it vouches for is synced first. On a full drive
// there is no room for a journal, and none is needed: one bit of the row changes in place, beside
// the counters in page 1, and whatever part of that a power cut lets through leaves a whole file.
void set_clean(Connection &db, SourceStore::File &store, Role role)
{
    if (db.drive_failed) // under the rollback before it
        return;
    auto *file = main_file(db.db);
    if (db.no_journal == SQLITE_NOMEM)
        journal_again(db);
    if (db.no_journal || file == nullptr || !ends_where_it_says(db, store, role, file))
        return;
    db.note(file->pMethods->xSync(file, SQLITE_SYNC_NORMAL));
    if (db.error != SQLITE_OK || !db.run("PRAGMA synchronous=FULL") ||
        Query(db, s_set_clean).done())
        return;
    if (const int error = db.error & 0xff; error != SQLITE_FULL && error != SQLITE_CANTOPEN)
        return;
    db.error = SQLITE_OK;
    if (db.run("PRAGMA journal_mode=MEMORY"))
        (void)Query(db, s_set_clean).done();
    journal_again(db);
}
// What a line of quick_check means. It tells of a page it could not read as it does of damage.
int check_error(std::string_view line)
{
    if (line == "ok")
        return SQLITE_OK;
    constexpr std::string_view kCode = "error code=";
    int code = SQLITE_CORRUPT;
    if (const auto at = line.find(kCode); at != line.npos)
        (void)std::from_chars(line.data() + at + kCode.size(), line.data() + line.size(), code);
    if (code == SQLITE_IOERR_NOMEM)
        return SQLITE_NOMEM;
    return (code & 0xff) == SQLITE_IOERR || code == SQLITE_NOMEM ? code : SQLITE_CORRUPT;
}
// Why quick_check could not get the page it names, which it doesn't say; nullopt when it names
// none. Read once more: the drive fails again, or the page is there now.
std::optional<int> unread_page(Connection &db, std::string_view line)
{
    constexpr std::string_view kPage = "failed to get page ",
                               kMapped = "Failed to read ptrmap key=";
    const bool mapped = line.find(kMapped) != line.npos; // a page's entry in a page of pointers
    const auto kFailed = mapped ? kMapped : kPage;
    const auto at = line.find(kFailed);
    if (at == line.npos)
        return std::nullopt;
    std::int64_t page = 0;
    (void)std::from_chars(line.data() + at + kFailed.size(), line.data() + line.size(), page);
    const auto size = db.pragma("PRAGMA page_size");
    auto *file = main_file(db.db);
    if (page < 1 || size < 1 || file == nullptr)
        return SQLITE_NOMEM;
    if (mapped)
        page = (std::max<std::int64_t>(page, 2) - 2) / (size / 5 + 1) * (size / 5 + 1) + 2;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    const int result =
        file->pMethods->xRead(file, bytes.data(), static_cast<int>(size), (page - 1) * size);
    if (result == SQLITE_IOERR_NOMEM)
        return SQLITE_NOMEM;
    return result == SQLITE_IOERR_SHORT_READ ? SQLITE_CORRUPT : result; // it ends before
}
// quick_check, on a file that was not closed or is in doubt. Damage becomes the connection's error.
// It does not look at how the tables were made: the statements do.
void check(Connection &db)
{
    diag::event("source store: checking a file that was not closed, or is in doubt");
    for (bool last = false;; last = true)
    {
        sqlite3_stmt *check = nullptr;
        db.note(sqlite3_prepare_v2(db.db, "PRAGMA quick_check(1)", -1, &check, nullptr));
        const int result = check ? sqlite3_step(check) : SQLITE_NOMEM;
        db.note(result);
        std::string line;
        if (result == SQLITE_ROW)
        {
            if (const auto *text = sqlite3_column_text(check, 0))
                line = reinterpret_cast<const char *>(text);
            else
                db.note(SQLITE_NOMEM);
        }
        sqlite3_finalize(check);
        // A read that failed or damage, it doesn't say which.
        if (!last && line.find("Failed to read ptrmap key=") != line.npos)
            continue;
        const auto unread = result == SQLITE_ROW ? unread_page(db, line) : std::nullopt;
        if (unread == SQLITE_OK && !last && db.error == SQLITE_OK)
            continue;
        if (result == SQLITE_ROW)
            db.note(unread == SQLITE_OK && line.find("ptrmap") == line.npos ? SQLITE_NOMEM
                    : unread.value_or(SQLITE_OK) != SQLITE_OK               ? *unread
                                                                            : check_error(line));
        break;
    }
    for (const char *sql : kSql)
    {
        sqlite3_stmt *statement = nullptr;
        db.note(sqlite3_prepare_v2(db.db, sql, -1, &statement, nullptr));
        sqlite3_finalize(statement);
    }
}

// ---- the store's files ----
// Nothing else deletes or renames one. A file goes only once it is known to have no whole list, or
// after the save that replaces it: committed, and known to outlast a power cut.

// What a save sorts in. Nothing in it is worth keeping past the save.
std::string scratch_of(const std::string &path)
{
    return path + ".sort";
}
std::string bad_of(const std::string &path) // damaged
{
    return path + ".bad";
}
// Set aside since the last list was saved here.
std::string unreadable_of(const std::string &path)
{
    return path + ".unreadable";
}
// Those before it: they only keep the bad parts of the drive taken. Three stay after a save.
constexpr int kMostUnreadable = 3, kUnreadablePlaces = 9;
std::string taken_of(const std::string &path, int number)
{
    return unreadable_of(path) + std::to_string(number + 1);
}
// Files of other layouts and sources: eight stay, and a name for one that changes places.
constexpr int kAsides = 9;
std::string aside_of(const std::string &path, int number)
{
    return path + ".old" + (number == 0 ? "" : std::to_string(number + 1));
}

// Whether what was renamed, deleted and committed in the file's folder outlasts a power cut.
enum class Synced : std::uint8_t
{
    yes,
    cannot, // not on this system
    failed,
};
Synced sync_folder(const std::string &path)
{
    const auto slash = path.rfind('/');
    const auto folder = slash == path.npos ? "." : path.substr(0, slash + 1);
    const auto told = [](int error)
    {
        return error == EIO || error == EMFILE || error == ENFILE || error == ENOMEM ||
                       error == EINTR || error == ENOSPC
                   ? Synced::failed
                   : Synced::cannot;
    };
    const int file = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (file < 0)
        return told(errno);
    const auto result = fsync(file) == 0 ? Synced::yes : told(errno);
    ::close(file);
    return result;
}
// The file goes first: a journal without one is dropped by the next open, but a damaged file
// without its journal could pass for a whole one.
bool delete_file(const std::string &path)
{
    const auto gone = [](const std::string &name)
    {
        const auto now = presence(name);
        return now == Presence::absent ||
               (now == Presence::there && std::remove(name.c_str()) == 0);
    };
    if (!gone(path))
        return false;
    forget_doubt(path);
    return gone(journal_of(path));
}
// Names a file was moved to in this run. Where a folder can't be synced nothing says that the drive
// has it there yet.
std::set<std::string> g_moved; // g_files_mutex
// To a free name. Each step is on the drive before the next: no other file's journal is left
// beside one, and none is made in the old place while the drive has this one there.
bool move_file(const std::string &from, const std::string &to)
{
    const auto journal = presence(journal_of(from));
    if (presence(from) != Presence::there || journal == Presence::unknown ||
        presence(to) != Presence::absent || !delete_file(to) || sync_folder(to) == Synced::failed)
        return false;
    if (std::rename(from.c_str(), to.c_str()) != 0)
        return false;
    move_doubt(from, to);
    {
        const std::lock_guard lock(g_files_mutex);
        g_moved.insert(to);
    }
    return (journal == Presence::absent ||
            std::rename(journal_of(from).c_str(), journal_of(to).c_str()) == 0) &&
           sync_folder(to) != Synced::failed;
}
bool keep_taken(const std::string &path, const std::string &file)
{
    int number = 0;
    while (number < kUnreadablePlaces && exists(taken_of(path, number)))
        ++number;
    return number < kUnreadablePlaces && move_file(file, taken_of(path, number));
}
bool drop_scratch(const std::string &scratch)
{
    return delete_file(scratch);
}
// One without a file belongs to nothing.
bool drop_lone_journal(const std::string &path)
{
    return presence(path) == Presence::absent && delete_file(path);
}
// For a file a check found damaged. So was the one there before, and nothing reads it.
bool set_damaged_aside(const std::string &path)
{
    return delete_file(bad_of(path)) && move_file(path, bad_of(path));
}
bool set_unreadable_aside(const std::string &path)
{
    const auto name = unreadable_of(path);
    return (!exists(name) || keep_taken(path, name)) && move_file(path, name);
}
// Once its owner has a list again: the damaged one goes, and the unreadable one is one of many.
bool settle_bad(const std::string &path)
{
    const auto unreadable = unreadable_of(path);
    const bool kept = !exists(unreadable) || keep_taken(path, unreadable);
    return delete_file(bad_of(path)) && kept;
}
// All of them, as they were asked to go.
bool delete_all(const std::string &path)
{
    bool gone = true; // each is tried, whatever became of others
    // The asides first: without its file one would be back.
    for (int number = 0; number < kAsides; ++number)
        gone = delete_file(aside_of(path, number)) && gone;
    if (sync_folder(path) == Synced::failed)
        return false;
    for (const auto &name : {path, bad_of(path), unreadable_of(path), scratch_of(path)})
        gone = delete_file(name) && gone;
    for (int number = 0; number < kUnreadablePlaces; ++number)
        gone = delete_file(taken_of(path, number)) && gone;
    return sync_folder(path) != Synced::failed && gone;
}

// Turns go up by one. Where one could not be read, at the flip or before, the next is this much
// higher, which passes any that went up by ones; 2^30 such steps fit below the last. Every later
// layout must keep both numbers.
constexpr std::int64_t kUnseenStep = std::int64_t{1} << 32, kLastTurn = std::int64_t{1} << 62;
// Such a list may be later than one with a higher turn, so its turn is there twice: in the row of
// -1 - its kind too. It counts for as long as the two are the same.
constexpr int doubt_row(std::size_t kind)
{
    return -1 - static_cast<int>(kind);
}
// What passes: the same file may open the next time.
bool passes(int error)
{
    const int kind = error & 0xff;
    return error == SQLITE_IOERR_NOMEM || kind == SQLITE_NOMEM || kind == SQLITE_BUSY ||
           kind == SQLITE_LOCKED || kind == SQLITE_INTERRUPT;
}
std::string seen_key(Kind kind)
{
    return std::string("seen:") + list_name(kind);
}
struct Held
{
    enum class State : std::uint8_t
    {
        absent,
        cut, // no whole list
        lists,
        untold, // another layout's, from before `kept`, or that part of it is damaged
        damaged,
        foreign,  // lists of another source, whose login may be typed again: compared with none
        no_store, // another program's
        unknown,  // no memory for it, the drive failed, or somebody has it
    };
    State state = State::absent;
    bool ours = false; // this layout's
    int layout = 0;    // a store's
    int error = SQLITE_OK;
    std::array<std::int64_t, 3> turns{}; // by Kind; 0: no such list
    KindMask doubtful = 0;               // those that may be later than their turns say
    // The highest of the doubtful turns aside as each list was saved here: it is later than those.
    std::array<std::int64_t, 3> seen{};
    bool others = false; // lists of kinds this build doesn't know
    // Higher in a file saved later, whosever: its turns may be another source's, or the lowest.
    std::int64_t order = 0;
    std::int64_t last() const
    {
        return *std::ranges::max_element(turns);
    }
    // Else its turns may be later than those it shows.
    bool told() const
    {
        return state != State::untold && state != State::damaged && state != State::unknown;
    }
    // What this build shows.
    bool own() const
    {
        return ours && state == State::lists;
    }
};
bool read_kept(Connection &db, Held *held)
{
    Query query(db, s_kept);
    std::array<std::int64_t, 3> doubts{};
    while (query.row())
    {
        held->others |= query.number(0) >= static_cast<std::int64_t>(doubts.size());
        for (std::size_t kind = 0; kind < doubts.size(); ++kind)
        {
            const auto turn = std::clamp<std::int64_t>(query.number(1), 1, kLastTurn);
            if (query.number(0) == static_cast<std::int64_t>(kind))
                held->turns[kind] = turn;
            else if (query.number(0) == doubt_row(kind))
                doubts[kind] = turn;
        }
    }
    for (std::size_t kind = 0; kind < doubts.size(); ++kind)
        if (doubts[kind] != 0 && doubts[kind] == held->turns[kind])
            held->doubtful |= 1u << kind;
    return db.error == SQLITE_OK;
}
Held look_at(const std::string &path, std::uint64_t source_fp)
{
    Held held;
    if (!exists(path))
        return held;
    held.state = Held::State::unknown;
    Connection db;
    held.error = db.open(path, SQLITE_OPEN_READWRITE);
    if (held.error != SQLITE_OK)
        return held;
    sqlite3_busy_timeout(db.db, kLookWaitsMs);
    const bool empty = db.pragma("PRAGMA page_count") == 0; // takes back a cut transaction
    const Header header(db.db);
    held.layout = header.known && header.ours() ? header.layout() : 0;
    held.ours = held.layout == kLayout;
    if (db.error == SQLITE_OK && !empty)
        (void)read_kept(db, &held);
    held.error = db.error == SQLITE_OK ? SQLITE_OK : db.detail;
    const int error = db.error & 0xff;
    if (!header.known)
        held.error = passes(held.error) ? held.error : header.error;
    else if ((error == SQLITE_OK || error == SQLITE_ERROR) && (empty || header.no_table()) &&
             held.last() == 0 && !held.others)
        held.state = Held::State::cut; // as it was made
    else if (error == SQLITE_OK)
        held.state = !header.ours()     ? Held::State::no_store
                     : held.last() != 0 ? Held::State::lists
                     : held.others      ? Held::State::untold
                                        : Held::State::cut;
    else if (is_damage(db.error))
        held.state = header.ours() && !held.ours               ? Held::State::untold
                     : !header.ours() && error == SQLITE_ERROR ? Held::State::no_store
                                                               : Held::State::damaged;
    held.order = held.last();
    if (held.state != Held::State::lists)
        return held;
    const auto source = meta(db, "source_fp");
    held.order = std::max(held.order, std::min(meta(db, "order").value_or(0), kLastTurn));
    if (held.ours)
        for (const auto kind : {Kind::live, Kind::movies, Kind::series})
            held.seen[static_cast<std::size_t>(kind)] = meta(db, seen_key(kind)).value_or(0);
    if (db.error != SQLITE_OK && !is_damage(db.error))
    {
        held.state = Held::State::unknown;
        held.error = db.detail;
    }
    else if (held.ours && db.error != SQLITE_OK)
        held.state = Held::State::damaged;
    // Another layout may not say whose it is.
    else if (source ? *source != static_cast<std::int64_t>(source_fp) : held.ours)
        held.state = Held::State::foreign;
    if (held.state == Held::State::foreign)
        held.turns = {};
    return held;
}
// Once more where it could not be told: one bad read makes no difference then.
Held held_at(const std::string &path, std::uint64_t source_fp)
{
    const auto held = look_at(path, source_fp);
    return held.state == Held::State::unknown ? look_at(path, source_fp) : held;
}
bool any_aside(const std::string &path)
{
    for (int number = 0; number < kAsides; ++number)
        if (exists(aside_of(path, number)))
            return true;
    return false;
}
bool name_free(const std::string &path)
{
    for (int number = 0; number < kAsides; ++number)
        if (!exists(aside_of(path, number)))
            return true;
    return false;
}
using Asides = std::array<Held, kAsides>;
Asides asides_at(const std::string &path, std::uint64_t source_fp)
{
    Asides asides;
    for (int number = 0; number < kAsides; ++number)
        asides[static_cast<std::size_t>(number)] = held_at(aside_of(path, number), source_fp);
    return asides;
}
// The one to have in the file's place: one this build reads, else the latest. -1: none.
int best_of(const Asides &asides)
{
    const auto worth = [](const Held &held)
    {
        const int rank = held.own()                            ? 6
                         : held.state == Held::State::lists    ? 5
                         : held.state == Held::State::untold   ? 4
                         : held.state == Held::State::damaged  ? 3
                         : held.state == Held::State::foreign  ? 2
                         : held.state == Held::State::no_store ? 1
                                                               : 0;
        return std::pair(rank, held.last());
    };
    int best = -1;
    for (int number = 0; number < kAsides; ++number)
        if (const auto now = worth(asides[static_cast<std::size_t>(number)]);
            now.first != 0 && (best < 0 || now > worth(asides[static_cast<std::size_t>(best)])))
            best = number;
    return best;
}
// The lists of `main` that may have a later one aside.
KindMask outdated_by(const Held &main, const Asides &asides)
{
    KindMask outdated = 0;
    for (const auto &held : asides)
        for (std::size_t kind = 0; kind < held.turns.size(); ++kind)
            if (main.turns[kind] != 0 &&
                (held.turns[kind] > main.turns[kind] ||
                 ((held.doubtful & (1u << kind)) != 0 && held.turns[kind] > main.seen[kind])))
                outdated |= 1u << kind;
    return outdated;
}
// Leaves at least `names` free ones for files aside, with `main` in the store's place. No list has
// been saved for what goes, so only this may: a file nobody here reads, the one saved first before
// others; one whose lists all have later ones elsewhere; and one the drive can't read, which is
// renamed. Opened::ok, or why not. Under claim().
Opened free_aside(const std::string &path, const Held &main, std::uint64_t source_fp, int names)
{
    using State = Held::State;
    const auto asides = asides_at(path, source_fp);
    if (std::ranges::count(asides, State::absent, &Held::state) >= names)
        return Opened::ok;
    // Where that can't be known, not what this run has put there.
    const auto synced = sync_folder(path);
    if (synced == Synced::failed)
        return Opened::failed;
    std::array<bool, kAsides> lies{};
    {
        const std::lock_guard lock(g_files_mutex);
        for (std::size_t at = 0; at < lies.size(); ++at)
            lies[at] =
                synced == Synced::yes || !g_moved.contains(aside_of(path, static_cast<int>(at)));
    }
    // What can't show its lists passes none.
    const auto later = [&](const Held &other, std::size_t kind, std::int64_t turn)
    {
        return other.state == State::lists && other.turns[kind] > turn &&
               (other.doubtful & (1u << kind)) == 0;
    };
    const auto passed = [&](const Held &held)
    {
        if (held.state != State::lists || held.others || held.doubtful != 0)
            return false;
        for (std::size_t kind = 0; kind < held.turns.size(); ++kind)
        {
            // `main` is to be moved next.
            bool found = held.turns[kind] == 0 ||
                         (synced == Synced::yes && later(main, kind, held.turns[kind]));
            for (std::size_t at = 0; !found && at < asides.size(); ++at)
                found = lies[at] && later(asides[at], kind, held.turns[kind]);
            if (!found)
                return false;
        }
        return true;
    };
    const auto idle = [](const Held &held)
    { return held.state == State::foreign || held.state == State::no_store; };
    const auto lost = [](const Held &held)
    { return held.state == State::unknown && read_failed(held.error); };
    const auto first = [&](const auto &which)
    {
        std::optional<int> found;
        for (std::size_t at = 0; at < asides.size(); ++at)
            if (lies[at] && which(asides[at]) &&
                (!found || asides[at].order < asides[static_cast<std::size_t>(*found)].order))
                found = static_cast<int>(at);
        return found;
    };
    auto goes = first(idle);
    if (!goes)
        goes = first(passed);
    bool freed = false;
    if (goes)
        freed = delete_file(aside_of(path, *goes));
    else if (const auto retires = first(lost))
        freed = keep_taken(path, aside_of(path, *retires));
    else
        return Opened::no_place;
    if (!freed)
        return Opened::failed;
    // Nine aside need one more to go.
    return free_aside(path, main, source_fp, names);
}
// Puts files of other layouts right after a cut, a save that failed or a change of builds: with no
// whole list in the file's place the best one is back in it, and one this build can read comes
// before one it can't, which goes aside. What can't be told is left alone. SQLITE_OK, or why there
// is no list of this build's in the place, though one aside is or may be such: it can't be read, or
// not be moved now. Under claim().
int settle_asides(SourceStore::File &file, std::uint64_t source_fp)
{
    const auto &path = file.path;
    file.outdated.store(0);
    if (!any_aside(path))
        return SQLITE_OK;
    Held main;
    Asides asides;
    for (bool again = false;; again = true)
    {
        main = held_at(path, source_fp);
        if (main.state == Held::State::damaged || main.state == Held::State::unknown)
            return SQLITE_OK; // whoever opens it finds out
        (void)highest_turn(path, main.order);
        asides = asides_at(path, source_fp);
        for (const auto &held : asides)
            (void)highest_turn(path, held.order);
        const int best = best_of(asides);
        if (best < 0)
            break;
        const auto &back = asides[static_cast<std::size_t>(best)];
        const auto *const free = std::ranges::find(asides, Held::State::absent, &Held::state);
        const bool none = main.state == Held::State::absent || main.state == Held::State::cut;
        if (!none && (main.own() || !back.own()))
            break;
        // Nine beside one in the place: only a power cut can leave that.
        if (!none && free == asides.end())
        {
            if (again || free_aside(path, main, source_fp, 1) != Opened::ok)
                break;
            continue;
        }
        const auto aside = aside_of(path, static_cast<int>(free - asides.begin()));
        const auto from = aside_of(path, best);
        const bool moved =
            replace_file(file,
                         [&](const std::string &place) {
                             return (none ? delete_file(place) : move_file(place, aside)) &&
                                    move_file(from, place);
                         });
        if (moved)
            diag::log("source store: a file set aside is back");
        // Half of it may be done: the place is looked at again, and what is left tried once more.
        if (!moved && again)
        {
            main = held_at(path, source_fp);
            asides = asides_at(path, source_fp);
            break;
        }
    }
    if (main.own())
    {
        file.outdated.store(outdated_by(main, asides));
        return SQLITE_OK;
    }
    if (std::ranges::any_of(asides, &Held::own))
        return SQLITE_BUSY;
    for (const auto &held : asides)
        if (held.state == Held::State::unknown)
            return held.error;
    return SQLITE_OK;
}
// Which files aside have nothing left to keep, by what is in the file's place. `saved`: the lists
// just saved there for certain, with every file aside read.
std::array<bool, kAsides> spent(const Held &main, const Asides &asides, KindMask saved)
{
    using State = Held::State;
    // Each of its lists has a later one in `main`, for certain.
    const auto covered = [&](const Held &held)
    {
        for (std::size_t kind = 0; kind < held.turns.size(); ++kind)
            if (const auto bit = 1u << kind;
                held.turns[kind] != 0 &&
                (held.turns[kind] >= main.turns[kind] || (main.doubtful & bit) != 0 ||
                 (held.doubtful & ~saved & bit) != 0))
                return false;
        return held.state == State::lists && !held.others;
    };
    std::array<bool, kAsides> gone{};
    std::ranges::transform(
        asides, gone.begin(),
        [&](const Held &held)
        {
            return held.state == State::cut || covered(held) ||
                   (saved != 0 && (held.state == State::foreign || held.state == State::no_store));
        });
    return gone;
}
// Files with a list saved in this run. On a system that can't say whether the save outlasts a power
// cut, nothing is deleted for them before the next run.
std::set<std::string> g_saved; // g_files_mutex
// Carries that out. Only a writer's, with the file known to be whole.
void sweep(const SourceStore::File &file, std::uint64_t source_fp, KindMask saved = 0)
{
    const auto &path = file.path;
    if (!file.checked.load() || doubted(path) || exists(journal_of(path)))
        return;
    const auto durable = [&]
    {
        const auto synced = sync_folder(path);
        const std::lock_guard lock(g_files_mutex);
        return synced == Synced::yes || (synced == Synced::cannot && !g_saved.contains(path));
    };
    const bool taken = saved != 0 && exists(taken_of(path, kMostUnreadable));
    if (!any_aside(path) && !taken)
        return;
    const auto main = held_at(path, source_fp);
    if (!main.own() || !durable())
        return;
    const auto gone = spent(main, asides_at(path, source_fp), saved);
    for (std::size_t at = 0; at < gone.size(); ++at)
        if (gone[at])
            (void)delete_file(aside_of(path, static_cast<int>(at)));
    for (int number = kMostUnreadable; taken && number < kUnreadablePlaces; ++number)
        (void)delete_file(taken_of(path, number));
}
Opened not_opened(int error)
{
    if (error == SQLITE_NOMEM || error == SQLITE_IOERR_NOMEM)
        return Opened::memory;
    if ((error & 0xff) == SQLITE_BUSY)
        return Opened::busy;
    return read_failed(error) ? Opened::unreadable : Opened::failed;
}
// Makes room for a new file. What is there goes aside until that has a list, unless it is known to
// have none. Opened::ok, or why not.
Opened clear_place(SourceStore::File &file, std::uint64_t source_fp)
{
    const auto held = held_at(file.path, source_fp);
    if (held.state == Held::State::unknown)
        return not_opened(held.error);
    (void)highest_turn(file.path, held.order);
    const bool empty = held.state == Held::State::cut || held.state == Held::State::absent;
    if (!empty)
        if (const auto why = free_aside(file.path, held, source_fp, 2); why != Opened::ok)
            return why;
    int number = 0;
    while (!empty && number < kAsides && exists(aside_of(file.path, number)))
        ++number;
    if (held.layout != 0 && !held.ours)
        diag::log("source store: layout %d replaced by %d", held.layout, kLayout);
    return number < kAsides &&
                   replace_file(file,
                                [&](const std::string &path) {
                                    return empty ? delete_file(path)
                                                 : move_file(path, aside_of(path, number));
                                })
               ? Opened::ok
               : Opened::failed;
}
// The file opened for writing once it is known to be whole and this source's. A writer replaces
// any other; a reader changes nothing but what settle_asides() does, and says what it found. Under
// claim().
Opened open_checked(SourceStore::File &file, std::uint64_t source_fp, Role role, jobs::Job &job,
                    std::shared_ptr<Connection> *opened)
{
    const bool writer = role == Role::writer;
    if (writer)
        (void)drop_scratch(scratch_of(file.path)); // a killed save's
    // A writer waits only for what passes, or a lost file aside would keep it from ever saving.
    const auto unsettled = [&](int error)
    { return error != SQLITE_OK && (!writer || passes(error)); };
    if (const int error = settle_asides(file, source_fp); unsettled(error))
        return not_opened(error);
    // A damaged file, one back in its place, a new one.
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        if (!exists(file.path))
        {
            if (!writer)
                return Opened::none;
            // One of nine aside belongs in the place, and could not be moved back now.
            if (!name_free(file.path))
                return Opened::busy;
            if (!drop_lone_journal(file.path))
                return Opened::failed;
        }
        auto connection = std::make_shared<Connection>();
        auto &db = *connection;
        if (const int result =
                db.open(file.path, SQLITE_OPEN_READWRITE | (writer ? SQLITE_OPEN_CREATE : 0));
            result != SQLITE_OK)
            return not_opened(result);
        const Watched watched(db, job, kWriterWaitsMs);
        // The first read: it also takes back what a cut transaction had written.
        const bool empty = db.pragma("PRAGMA page_count") == 0;
        if (empty && !writer)
            return Opened::none;
        if (empty)
            (void)db.run(kNewFile);
        const bool tuned = db.error == SQLITE_OK && db.run(kPragmas);
        if (tuned && empty)
        {
            Transaction creation(db, job);
            (void)(db.error == SQLITE_OK && db.run(kSchema) && db.run(kKept) &&
                   db.run("PRAGMA application_id=0x50545653") && db.run("PRAGMA user_version=2") &&
                   set_meta(db, "source_fp", static_cast<std::int64_t>(source_fp)) &&
                   set_meta(db, "clean", 1) && creation.commit());
        }
        else if (tuned)
        {
            const bool known = db.pragma("PRAGMA application_id") == kMagic &&
                               db.pragma("PRAGMA user_version") == kLayout;
            const auto source = known ? meta(db, "source_fp") : std::nullopt;
            const bool ours = source == static_cast<std::int64_t>(source_fp);
            if (!(ours && Query(db, s_any_ready).row()) && db.error == SQLITE_OK)
            {
                connection->close();
                if (!writer) // no list yet when it is ours: its first save was cut
                    return source && !ours ? Opened::other_source : Opened::none;
                if (const auto kept = clear_place(file, source_fp); kept != Opened::ok)
                    return kept;
                continue;
            }
            const auto flag = db.error == SQLITE_OK ? meta(db, "clean") : std::nullopt;
            if (flag == kKnownDamaged || doubted(file.path) == Doubt::known)
                db.note(kMisplaced);
            else if (db.error == SQLITE_OK && (flag != 1 || doubted(file.path)))
            {
                (void)job.checkpoint("store/check");
                ptv::check(db);
                if (db.error == SQLITE_OK)
                {
                    set_clean(db, file, role);
                    db.note_drive(db.error);
                    db.error = SQLITE_OK; // it is whole, marked or not
                }
            }
        }
        const int error = db.error & 0xff;
        if (error == SQLITE_OK)
        {
            forget_doubt(file.path);
            if (std::exchange(db.drive_failed, false))
                doubt(file, SQLITE_IOERR);
            {
                const std::lock_guard lock(file.mutex);
                file.source_fp = source_fp;
                file.checked.store(true);
            }
            if (writer)
                sweep(file, source_fp);
            *opened = std::move(connection);
            return Opened::ok;
        }
        const Header header(db.db);
        connection->close();
        if (error == SQLITE_INTERRUPT || (error == SQLITE_BUSY && watched.watch.cancelled()))
            return Opened::cancelled;
        if (error == SQLITE_BUSY)
            return Opened::busy;
        if (!is_damage(error))
            return not_opened(db.detail);
        if (!header.known)
            return not_opened(header.error);
        // A newer build's tables may mean nothing to this one: that is no damage. Nor is an error
        // of a file not known to be a store.
        if (header.ours() ? header.layout() != kLayout : error == SQLITE_ERROR)
        {
            if (!writer)
                return Opened::none;
            if (const auto kept = clear_place(file, source_fp); kept != Opened::ok)
                return kept;
            continue;
        }
        if (!writer)
            return Opened::damaged;
        diag::event("source store: damaged, set aside");
        if (!replace_file(file, set_damaged_aside))
            return Opened::failed;
        if (const int again = settle_asides(file, source_fp); unsettled(again))
            return not_opened(again);
    }
    return Opened::failed;
}

// ---- records: a row, or an index's key, as bytes ----
void put_number(std::string &out, std::int64_t value) // small ones of either sign are short
{
    auto bits = (static_cast<std::uint64_t>(value) << 1) ^ static_cast<std::uint64_t>(value >> 63);
    for (; bits >= 0x80; bits >>= 7)
        out.push_back(static_cast<char>(bits | 0x80));
    out.push_back(static_cast<char>(bits));
}
void put_text(std::string &out, std::string_view text)
{
    put_number(out, static_cast<std::int64_t>(text.size()));
    out.append(text);
}
struct Unpack
{
    std::string_view rest;
    std::int64_t number()
    {
        std::uint64_t bits = 0;
        for (unsigned shift = 0; !rest.empty() && shift < 64; shift += 7)
        {
            const auto byte = static_cast<unsigned char>(rest.front());
            rest.remove_prefix(1);
            bits |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
            if (byte < 0x80)
                break;
        }
        return static_cast<std::int64_t>((bits >> 1) ^ (0 - (bits & 1)));
    }
    std::string_view text()
    {
        const auto size = std::min(static_cast<std::size_t>(number()), rest.size());
        const auto text = rest.substr(0, size);
        rest.remove_prefix(size);
        return text;
    }
};
std::size_t text_bytes(const ChannelRow &row) // without its alternates'
{
    std::size_t bytes = 0;
    for (const auto *text : {&row.id, &row.name, &row.fold, &row.logo, &row.url, &row.tvg_id,
                             &row.tvg_name, &row.extra})
        bytes += text->size();
    return bytes;
}
ChannelRow channel_row(const Query &query)
{
    ChannelRow row;
    row.id = query.text(0);
    row.name = query.text(1);
    row.fold = query.text(2);
    row.copy.country = query.text(3);
    row.copy.key = static_cast<std::uint64_t>(query.number(4));
    row.copy.quality = static_cast<Quality>(query.number(5));
    row.copy.weak = query.number(16) != 0;
    row.copy.lone = query.number(17) != 0;
    row.cat = query.number(6);
    row.number = query.number(7);
    row.logo = query.text(8);
    row.url = query.text(9);
    row.tvg_id = query.text(10);
    row.tvg_name = query.text(11);
    row.first_seen = query.number(12);
    row.extra = query.text(13);
    row.pos = query.number(15);
    return row;
}
TitleRow title_row(const Query &query, Kind kind)
{
    TitleRow row;
    row.kind = kind;
    row.id = query.text(0);
    row.name = query.text(1);
    row.fold = query.text(2);
    row.norm = norm_title(row.name);
    row.tmdb = query.maybe(3);
    row.year = static_cast<int>(query.number(4));
    row.cat = query.number(5);
    row.added = query.number(6);
    row.adult = query.number(7) != 0;
    row.logo = query.text(8);
    row.rating = static_cast<int>(query.number(9));
    row.ext = query.text(10);
    return row;
}
template <class Row> void end_page(Page<Row> *page, unsigned limit)
{
    page->more = page->rows.size() > limit;
    if (page->more)
        page->rows.resize(limit);
    if (page->rows.empty())
        return;
    page->next.fold = page->rows.back().fold;
    page->next.id = page->rows.back().id;
}
unsigned page_limit(unsigned limit)
{
    return std::clamp(limit, 1u, 500u);
}
// `mark` on a connection between two calls, also for a job let go meanwhile: it is one row. False
// when there was no memory for it, twice.
template <class Mark> bool mark(Connection &db, const Mark &mark)
{
    sqlite3_busy_timeout(db.db, kMarkWaitsMs);
    for (int left = 2; left > 0; --left)
    {
        db.error = SQLITE_OK;
        if (db.end())
            mark();
        if (db.error != SQLITE_NOMEM)
            break;
    }
    db.note_drive(db.error);
    sqlite3_busy_timeout(db.db, 0);
    return db.error != SQLITE_NOMEM;
}
bool mark_clean(Connection &db, SourceStore::File &store)
{
    return mark(db, [&] { set_clean(db, store, Role::writer); });
}
// So that the doubt outlasts the app. On a full drive there is no journal for it, and it lives in
// memory alone: the next damaged read doubts the file again, and a writer's open sets it aside.
void mark_doubtful(Connection &db, const std::string &path)
{
    (void)mark(db,
               [&]
               {
                   const bool known = doubted(path) == Doubt::known;
                   const auto flag = meta(db, "clean");
                   const std::int64_t wanted = known ? kKnownDamaged : 0;
                   if (!db.no_journal && flag != wanted && (known || flag == 1) &&
                       db.run("PRAGMA synchronous=FULL"))
                       (void)set_meta(db, "clean", wanted);
               });
    db.drive_failed = false; // it is doubted already
}
} // namespace

// One read transaction: everything in it sees one generation. Never waits.
class SourceStore::Snapshot
{
  public:
    Snapshot(const SourceStore &store, jobs::Job &job, const char *site)
        : db(*store.connection_), store_(store), job_(job), disk_(jobs::Disk::bulk, site)
    {
        if (jobs::on_ui_thread())
            return;
        auto &file = *store.file_;
        use_ = std::unique_lock(db.use, std::try_to_lock);
        if (!use_ || file.replacing.load() || !file.checked.load())
        {
            if (use_ && store.role_ == Role::writer) // damaged: its own reads won't mend
                return;
            // Its writer has yet to look at it, or let it be before it had; or it was removed.
            if (!use_ || file.replacing.load() || file.held() || file.checked.load())
                state_ = Read::busy;
            else if (!exists(file.path))
                state_ = Read::none;
            return;
        }
        // Not read-only: whoever reads first after a crash takes back the cut transaction.
        if (db.db == nullptr)
        {
            if (const int result = db.open(file.path, SQLITE_OPEN_READWRITE); result != SQLITE_OK)
            {
                if (!exists(file.path))
                    state_ = Read::none;
                else if (result == SQLITE_NOMEM)
                    state_ = Read::memory;
                return;
            }
            sqlite3_exec(db.db, "PRAGMA query_only=1;PRAGMA mmap_size=0", nullptr, nullptr,
                         nullptr);
        }
        watched_.emplace(db, job, store.role_ == Role::writer ? kWriterWaitsMs : 0);
        if (db.begin("BEGIN") && !db.tuned && store.role_ == Role::reader)
            db.tuned = db.run("PRAGMA cache_size=-1024");
        state_ = Read::ok;
    }
    ~Snapshot()
    {
        if (const auto end = state(); end == Read::busy)
            store_.file_->wanted.store(true);
        else if (end == Read::ok || end == Read::none || end == Read::stale)
            store_.file_->wanted.store(false);
        if (!use_) // another thread has the connection
            return;
        const int error = db.error;
        // Left open it would keep a writer out until the next read; a closed one is opened by that.
        if (!db.end() && store_.role_ == Role::reader)
            db.close();
        if (state_ == Read::ok)
            report(error);
        const bool damaged = state_ == Read::ok && is_damage(error);
        if (!damaged && !db.drive_failed)
            return;
        db.drive_failed = false;
        doubt(*store_.file_, damaged ? error : SQLITE_IOERR);
        if (store_.role_ == Role::writer)
            mark_doubtful(db, store_.file_->path);
    }
    Snapshot(const Snapshot &) = delete;
    Snapshot &operator=(const Snapshot &) = delete;
    // What went wrong, if anything has.
    Read state() const
    {
        if (state_ != Read::ok || db.error == SQLITE_OK)
            return state_;
        switch (db.error & 0xff)
        {
        case SQLITE_BUSY:
        case SQLITE_LOCKED:
            return Read::busy;
        case SQLITE_INTERRUPT:
            return Read::cancelled;
        case SQLITE_NOMEM:
            return Read::memory;
        default:
            return Read::failed;
        }
    }
    bool ok() const
    {
        return state() == Read::ok;
    }
    bool cancelled()
    {
        if (ok() && watched_->watch.cancelled())
            state_ = Read::cancelled;
        return !ok();
    }
    bool batch()
    {
        (void)job_.checkpoint("store/read");
        return !cancelled();
    }
    // Read::none when there is no such list; the snapshot goes on. `keyed`: its rows hold keys,
    // which must be of this version. `whole`: with the texts of its note.
    ListInfo find(std::string_view name, bool keyed = false, bool whole = false)
    {
        ListInfo info;
        if (ok())
        {
            Query query(db, s_list, name);
            if (query.row() && static_cast<std::uint64_t>(query.number(2)) == store_.source_fp_ &&
                query.number(3) == 1 && query.number(5) != static_cast<int>(Origin::rejected))
            {
                info.state =
                    keyed && query.number(6) != std::int64_t{kKeysVersion} ? Read::stale : Read::ok;
                info.gen = query.number(0);
                info.saved = static_cast<std::uint64_t>(query.number(1));
                info.rows = query.number(4);
                info.note.origin = static_cast<Origin>(query.number(5));
                info.note.behind = query.number(7) != 0;
                if (whole)
                {
                    info.note.known = query.text(8);
                    info.note.extra = query.text(9);
                }
                return info;
            }
        }
        info.state = ok() ? Read::none : state();
        return info;
    }
    ListInfo find(Kind kind)
    {
        return find(list_name(kind), true);
    }
    // Without the list there is nothing more to read.
    template <class List> ListInfo list(const List &list)
    {
        const auto info = find(list);
        if (ok())
            state_ = info.state;
        return info;
    }
    // The first rank after `key`, whether or not its row is still there: ranks have no gaps.
    std::int64_t rank_after(Sql row_key, const ListInfo &info, const Key &key)
    {
        if (key.fold.empty() && key.id.empty())
            return 0;
        std::int64_t low = 0, high = 0;
        if (Query query(db, s_mark, info.gen, key.fold, key.id); query.row())
        {
            low = query.number(0) + 1;
            high = std::min(info.rows, low + kMarkEvery - 1);
        }
        while (low < high && ok())
        {
            const auto middle = low + (high - low) / 2;
            Query query(db, row_key, info.gen, middle);
            if (row_key == s_channel_key)
                query.bind(i_name);
            if (!query.row())
                break;
            const int order = query.text(0).compare(key.fold);
            if (order > 0 || (order == 0 && query.text(1) > key.id))
                high = middle;
            else
                low = middle + 1;
        }
        return low;
    }
    // Where to go on in the provider's order: after the channel itself, wherever it is now, or
    // after the place it had. An id listed under two names counts where it is nearest to that.
    std::int64_t pos_after(std::int64_t gen, const Key &key)
    {
        std::optional<std::int64_t> found;
        if (!key.id.empty())
        {
            Query query(db, s_channels_by, gen, i_id, hash_of(key.id), 0, 0, -1);
            while (query.row())
                if (const auto pos = query.number(15);
                    query.text(0) == key.id &&
                    (!found || std::abs(pos - key.pos) < std::abs(*found - key.pos)))
                    found = pos;
        }
        return found.value_or(key.pos) + 1;
    }
    // A page in name order goes on after `from`, or its reader would never come to the end.
    void goes_on(const Key &from, const Key &to)
    {
        if (ok() && std::tie(to.fold, to.id) <= std::tie(from.fold, from.id))
            db.note(kMisplaced);
    }
    void add_alts(std::int64_t gen, ChannelRow *row)
    {
        Query query(db, s_alts, gen, row->pos);
        while (query.row())
            row->alts.push_back({std::string(query.text(0)), std::string(query.text(1))});
    }
    // The same for rows that follow each other, until they hold `most` bytes: how many rows have
    // all of theirs, one at least.
    std::size_t add_alts(std::int64_t gen, std::span<ChannelRow> rows, std::size_t most)
    {
        Query query(db, s_alts_of, gen, rows.front().pos, rows.back().pos);
        bool more = query.row();
        std::size_t bytes = 0;
        for (std::size_t at = 0; at < rows.size(); ++at)
        {
            auto &row = rows[at];
            if (bytes >= most)
                return at;
            bytes += text_bytes(row);
            for (; more && query.number(0) <= row.pos; more = query.row())
                if (query.number(0) == row.pos)
                {
                    row.alts.push_back({std::string(query.text(1)), std::string(query.text(2))});
                    bytes += row.alts.back().url.size() + row.alts.back().group.size();
                }
        }
        return rows.size();
    }
    Connection &db;

  private:
    const SourceStore &store_;
    jobs::Job &job_;
    const jobs::DiskScope disk_;
    std::unique_lock<std::mutex> use_;
    std::optional<Watched> watched_;
    Read state_ = Read::failed;
};

SourceStore::SourceStore(std::shared_ptr<File> file, std::shared_ptr<Connection> connection,
                         Role role, std::uint64_t source_fp)
    : file_(std::move(file)), connection_(std::move(connection)), role_(role), source_fp_(source_fp)
{
}
SourceStore::~SourceStore()
{
    if (role_ != Role::writer)
        return;
    if (unmarked_ && !jobs::on_ui_thread())
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::~SourceStore");
        settle(true);
    }
    connection_->close(); // before the next writer may open the file
    if (!jobs::on_ui_thread())
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::~SourceStore");
        (void)settle_asides(*file_, source_fp_);
        sweep(*file_, source_fp_);
    }
    file_->unclaim();
}

std::unique_ptr<SourceStore> SourceStore::open(const std::string &path, std::uint64_t source_fp,
                                               Role role, jobs::Job &job, Opened *result)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::open");
    auto state = Opened::failed;
    auto &told = result ? *result : state;
    told = Opened::failed;
    if (jobs::on_ui_thread())
        return nullptr;
    auto file = file_of(path);
    if (file->path.empty()) // SQLite would make a temporary file
        return nullptr;
    std::shared_ptr<Connection> connection;
    const iptv::StoreWatch watch{&job.store(), 0};
    if (role == Role::writer)
    {
        told = file->claim(File::Holder::writer, watch);
        if (told != Opened::ok)
            return nullptr;
        forget_refusal(file->path);
        told = open_checked(*file, source_fp, role, job, &connection);
        if (told != Opened::ok)
        {
            (void)settle_asides(*file, source_fp); // what it had moved is back
            file->unclaim();
            return nullptr;
        }
        return std::unique_ptr<SourceStore>(
            new SourceStore(std::move(file), std::move(connection), role, source_fp));
    }
    if (!file->checked_for(source_fp))
    {
        told = file->claim(File::Holder::checker, watch);
        if (told == Opened::ok)
        {
            const bool checked = file->checked_for(source_fp); // by the one it waited for
            const auto now = static_cast<std::int64_t>(platform::unix_time());
            const std::optional<Look> before =
                checked ? std::nullopt : std::optional<Look>(std::in_place, file->path);
            if (before)
                told = refused(file->path, source_fp, *before);
            if (before && told == Opened::ok)
            {
                told = open_checked(*file, source_fp, role, job, &connection);
                if (told == Opened::none || told == Opened::other_source || told == Opened::damaged)
                    refuse(file->path, source_fp, told, *before, now);
            }
            connection.reset();
            file->unclaim();
        }
        // A writer has checked the file or is doing so: reads are busy until then.
        else if (told == Opened::other_writer)
            told = Opened::ok;
        if (told != Opened::ok)
            return nullptr;
    }
    told = Opened::ok;
    connection = std::make_shared<Connection>();
    {
        const std::lock_guard lock(file->mutex);
        std::erase_if(file->connections, [](const auto &held) { return held.expired(); });
        file->connections.push_back(connection);
    }
    return std::unique_ptr<SourceStore>(
        new SourceStore(std::move(file), std::move(connection), role, source_fp));
}

bool SourceStore::remove(const std::string &path, jobs::Job &job)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::remove");
    const auto file = file_of(path);
    const iptv::StoreWatch watch{&job.store(), 0};
    if (jobs::on_ui_thread() || file->path.empty() ||
        file->claim(File::Holder::writer, watch) != Opened::ok)
        return false;
    forget_refusal(file->path);
    const bool ok = replace_file(*file, delete_all);
    file->unclaim();
    return ok;
}

bool SourceStore::set_aside_unreadable(const std::string &path, jobs::Job &job)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::set_aside_unreadable");
    const auto file = file_of(path);
    const iptv::StoreWatch watch{&job.store(), 0};
    if (jobs::on_ui_thread() || file->path.empty() ||
        file->claim(File::Holder::writer, watch) != Opened::ok)
        return false;
    // Its word is not taken for it: the whole file is read once more.
    bool failed = false;
    if (exists(file->path))
    {
        Connection db;
        if (const int result = db.open(file->path, SQLITE_OPEN_READWRITE); result != SQLITE_OK)
            failed = read_failed(result);
        else
        {
            const Watched watched(db, job, kWriterWaitsMs);
            failed = read_failed(Header(db.db).error);
            if (!failed)
                ptv::check(db);
            failed = failed || (db.error != SQLITE_OK && read_failed(db.detail));
        }
    }
    const bool ok = failed && replace_file(*file, set_unreadable_aside);
    if (ok)
    {
        diag::log("source store: unreadable again, set aside");
        forget_refusal(file->path);
        forget_doubt(file->path);
    }
    file->unclaim();
    return ok;
}
bool SourceStore::has_bad(const std::string &path)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::has_bad");
    const auto file = plain(path);
    return exists(bad_of(file)) || exists(unreadable_of(file));
}
bool SourceStore::drop_bad()
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::drop_bad");
    if (role_ != Role::writer || jobs::on_ui_thread())
        return false;
    return settle_bad(file_->path);
}

void SourceStore::rest() const
{
    const std::unique_lock use(connection_->use, std::try_to_lock);
    if (use && connection_->db != nullptr)
        (void)sqlite3_db_release_memory(connection_->db);
}

std::span<const char *const> SourceStore::statements()
{
    return kSql;
}

// ---- reading ----

ListInfo SourceStore::info(jobs::Job &job, Kind list) const
{
    auto info = Snapshot(*this, job, "SourceStore::info").find(list_name(list), true, true);
    info.outdated = (file_->outdated.load() & mask(list)) != 0;
    return info;
}

Rows<CategoryRow> SourceStore::categories(jobs::Job &job, Kind list) const
{
    Rows<CategoryRow> result;
    Snapshot read(*this, job, "SourceStore::categories");
    if (const auto info = read.list(list); read.ok())
    {
        Query query(read.db, s_cats, info.gen);
        while (query.row())
            result.rows.push_back({query.number(0), std::string(query.text(1)), query.number(2),
                                   query.number(3), query.number(4)});
    }
    result.state = read.state();
    return result;
}

Page<ChannelRow> SourceStore::channels(jobs::Job &job, const ChannelQuery &query, const Key &after,
                                       unsigned limit) const
{
    limit = page_limit(limit);
    Page<ChannelRow> page;
    page.next = after;
    Snapshot read(*this, job, "SourceStore::channels");
    if (const auto info = read.list(Kind::live); read.ok())
    {
        const auto take = [&](Query &&rows, std::int64_t last = INT64_MIN)
        {
            while (rows.row())
            {
                page.rows.push_back(channel_row(rows));
                const auto before = std::exchange(last, page.rows.back().pos);
                if (!query.by_name && last <= before)
                    read.db.note(kMisplaced);
                read.add_alts(info.gen, &page.rows.back());
            }
        };
        const auto cat = query.cat.value_or(0);
        if (!query.by_name && !query.cat)
            take(Query(read.db, s_channels, info.gen, read.pos_after(info.gen, after), limit + 1));
        else if (!query.by_name)
            take(Query(read.db, s_channels_by, info.gen, i_cat, cat, 0,
                       read.pos_after(info.gen, after), limit + 1));
        else
            take(Query(read.db, s_channels_by, info.gen, query.cat ? i_cat_name : i_name, cat,
                       read.rank_after(s_channel_key, info, after), 0, limit + 1));
        end_page(&page, limit);
        if (page.more && query.by_name)
            read.goes_on(after, page.next);
        if (!page.rows.empty())
            page.next.pos = page.rows.back().pos;
    }
    page.state = read.state();
    return page;
}

Page<TitleRow> SourceStore::titles(jobs::Job &job, const TitleQuery &query, const Key &after,
                                   unsigned limit) const
{
    limit = page_limit(limit);
    Page<TitleRow> page;
    page.next = after;
    if (query.kind == Kind::live || (query.newest && !query.cat))
        return page;
    Snapshot read(*this, job, "SourceStore::titles");
    if (const auto info = read.list(query.kind); read.ok())
    {
        const auto take = [&](Query &&rows)
        {
            while (rows.row())
                page.rows.push_back(title_row(rows, query.kind));
        };
        const auto rank = read.rank_after(s_title_key, info, after);
        if (!query.cat)
            take(Query(read.db, s_titles, info.gen, rank, limit + 1));
        else
            take(Query(read.db, s_titles_by, info.gen, query.newest ? i_newest : i_cat, *query.cat,
                       query.newest ? ~after.added : 0, rank, limit + 1));
        end_page(&page, limit);
        if (!page.rows.empty())
            page.next.added = page.rows.back().added;
        if (page.more && (!query.newest || page.next.added >= after.added))
            read.goes_on(after, page.next);
    }
    page.state = read.state();
    return page;
}

// Finds matches in (fold, id) order over several lists, some candidates at a time. Each list is
// walked by rank. The ranks of a prefix are its words' ranks merged: the index is in rank order
// within one word only. With too many words, and for one or two letters, titles are read in turn.
class SourceStore::Search
{
  public:
    Search(Snapshot &read, std::string_view query, KindMask kinds, const Key &after,
           unsigned most_batches)
        : read_(read), fold_(trimmed(fold_word(query))), words_(title_words(query)),
          batches_left_(most_batches)
    {
        for (const auto &word : words_)
            if (!only_digits(word) && characters(word) > characters(driver_))
                driver_ = word;
        by_name_ = driver_.empty() || characters(fold_) <= 2;
        if (fold_.empty())
            return;
        // With one or two letters it starts at the first name that starts so.
        Key start{after.fold, after.id};
        if (by_name_ && start.fold < fold_)
            start = {fold_, {}};
        bool any = false;
        for (const auto kind : {Kind::live, Kind::movies, Kind::series})
        {
            if ((kinds & mask(kind)) == 0)
                continue;
            const auto info = read.find(kind);
            if (info.state == Read::stale)
                stale_ |= mask(kind);
            if (info.state != Read::ok)
                continue;
            any = true;
            List list;
            list.kind = kind;
            list.gen = info.gen;
            list.covered = after;
            list.rank =
                read.rank_after(kind == Kind::live ? s_channel_key : s_title_key, info, start);
            list.ended = list.rank >= info.rows;
            if (!by_name_ && !list.ended)
                find_terms(list);
            for (std::uint32_t term = 0; term < list.terms.size(); ++term)
                push(list, term, list.rank);
            lists_.push_back(std::move(list));
        }
        state_ = any ? Read::ok : stale_ != 0 ? Read::stale : Read::none;
    }
    // The next match; false at the end, or when it has looked at enough (partial()).
    bool next(SearchRow *row)
    {
        for (;;)
        {
            List *empty = nullptr, *first = nullptr;
            for (auto &list : lists_)
                if (list.found.empty())
                {
                    if (!list.ended && (!empty || before(list.covered, empty->covered)))
                        empty = &list;
                }
                else if (!first || before(list.found.back(), first->found.back()))
                    first = &list;
            if (empty && batches_left_ != 0)
            {
                --batches_left_;
                if (!read_.batch())
                    return false;
                look(*empty);
                if (!read_.ok())
                    return false;
                continue;
            }
            // Out of batches: a match before every list's reach is still in order.
            if (!first || (empty && before(empty->covered, first->found.back())))
            {
                partial_ = empty != nullptr;
                if (empty)
                    reach_ = empty->covered;
                return false;
            }
            *row = std::move(first->found.back());
            first->found.pop_back();
            return true;
        }
    }
    bool partial() const
    {
        return partial_;
    }
    bool more() const
    {
        return std::any_of(lists_.begin(), lists_.end(),
                           [](const List &list) { return !list.ended || !list.found.empty(); });
    }
    const Key &reach() const
    {
        return reach_;
    }
    bool starts_only() const
    {
        return by_name_;
    }
    Read state() const // of the lists asked for: ok with one of them
    {
        return state_;
    }
    KindMask stale() const
    {
        return stale_;
    }

  private:
    static std::string trimmed(std::string text)
    {
        text.erase(text.find_last_not_of(' ') + 1);
        text.erase(0, std::min(text.find_first_not_of(' '), text.size()));
        return text;
    }
    struct Head
    {
        std::int64_t rank;
        std::uint32_t term;
        bool operator<(const Head &other) const // the heap's top is the smallest
        {
            return rank > other.rank;
        }
    };
    struct List
    {
        Kind kind = Kind::live;
        std::int64_t gen = 0, rank = 0; // the next one to look at
        bool ended = false;
        bool by_term = false;
        std::vector<std::string> terms;
        Key covered; // every match up to here was found
        std::vector<Head> heads;
        std::vector<SearchRow> found; // last first
    };
    template <class Left, class Right> static bool before(const Left &left, const Right &right)
    {
        const int order = left.fold.compare(right.fold);
        return order != 0 ? order < 0 : left.id < right.id;
    }
    void find_terms(List &list)
    {
        const auto end = after_prefix(driver_);
        std::string from(driver_);
        list.by_term = true;
        while (!read_.cancelled())
        {
            Query query(read_.db, s_term, list.gen, from, end);
            if (!query.row())
                return;
            if (list.terms.size() == kMostTerms)
            {
                list.by_term = false;
                list.terms.clear();
                return;
            }
            list.terms.emplace_back(query.text(0));
            from.assign(list.terms.back()).push_back('\0'); // the least text after it
        }
    }
    void push(List &list, std::uint32_t term, std::int64_t rank)
    {
        Query query(read_.db, s_term_rank, list.gen, list.terms[term], rank);
        if (!query.row())
            return;
        auto found = query.number(0);
        if (found < rank)
        {
            read_.db.note(kMisplaced);
            return;
        }
        std::int64_t at = 0;
        for (Unpack in{query.text(1)}; !in.rest.empty();)
            if (at += in.number(); at >= rank)
            {
                found = at;
                break;
            }
        list.heads.push_back({found, term});
        std::push_heap(list.heads.begin(), list.heads.end());
    }
    // The next rank to look at, once each.
    bool next_rank(List &list, std::int64_t *rank)
    {
        if (!list.by_term)
        {
            *rank = list.rank++;
            return true;
        }
        if (list.heads.empty())
            return false;
        *rank = list.heads.front().rank;
        while (!list.heads.empty() && list.heads.front().rank == *rank)
        {
            std::pop_heap(list.heads.begin(), list.heads.end());
            const auto term = list.heads.back().term;
            list.heads.pop_back();
            push(list, term, *rank + 1);
        }
        return true;
    }
    void look(List &list)
    {
        const bool live = list.kind == Kind::live;
        std::vector<SearchRow> found;
        for (unsigned at = 0; at < kCandidates; ++at)
        {
            std::int64_t rank = 0;
            if (!next_rank(list, &rank))
            {
                list.ended = true;
                break;
            }
            Query query(read_.db, live ? s_channel_at : s_title_at, list.gen, rank);
            if (live)
                query.bind(i_name);
            if (!query.row())
            {
                list.ended = true;
                break;
            }
            const auto fold = query.text(2);
            if (by_name_ && !fold.starts_with(fold_))
            {
                list.ended = true;
                break;
            }
            list.covered.fold = fold;
            list.covered.id = query.text(0);
            const auto words = query.text(live ? 14 : 11);
            if (!std::all_of(words_.begin(), words_.end(), [&](const auto &word)
                             { return has_word(fold, word) || has_word(words, word); }))
                continue;
            auto &row = found.emplace_back();
            row.kind = list.kind;
            row.id = list.covered.id;
            row.fold = list.covered.fold;
            row.name = query.text(1);
            row.logo = query.text(8);
            row.cat = query.number(live ? 6 : 5);
            row.year = live ? 0 : static_cast<int>(query.number(4));
            row.adult = !live && query.number(7) != 0;
        }
        std::reverse(found.begin(), found.end());
        list.found = std::move(found);
    }
    Snapshot &read_;
    const std::string fold_;
    const std::vector<std::string> words_;
    std::string_view driver_; // the longest of words_
    bool by_name_ = false, partial_ = false;
    KindMask stale_ = 0;
    Read state_ = Read::ok;
    unsigned batches_left_;
    std::vector<List> lists_;
    Key reach_;
};

Page<SearchRow> SourceStore::search(jobs::Job &job, std::string_view query, KindMask kinds,
                                    const Key &after, unsigned limit) const
{
    limit = page_limit(limit);
    Page<SearchRow> page;
    page.next = after;
    Snapshot read(*this, job, "SourceStore::search");
    if (read.ok())
    {
        Search matches(read, query, kinds, after, kPageBatches);
        SearchRow row;
        while (page.rows.size() < limit && matches.next(&row))
            page.rows.push_back(std::move(row));
        page.more = matches.more();
        page.partial = matches.partial();
        page.starts_only = matches.starts_only();
        if (page.partial)
            page.next = matches.reach();
        else if (!page.rows.empty())
            page.next = {page.rows.back().fold, page.rows.back().id};
        if (page.more || page.partial)
            read.goes_on(after, page.next);
        page.stale = matches.stale();
        page.state = read.ok() ? matches.state() : read.state();
    }
    else
        page.state = read.state();
    if (page.state != Read::ok) // half a page is none
    {
        page.rows.clear();
        page.more = page.partial = false;
        page.next = after;
    }
    return page;
}

SearchCount SourceStore::count(jobs::Job &job, std::string_view query, KindMask kinds) const
{
    SearchCount result;
    Snapshot read(*this, job, "SourceStore::count");
    if (read.ok())
    {
        Search matches(read, query, kinds, {}, kCountBatches);
        SearchRow row;
        while (result.matches < SearchCount::kMost && matches.next(&row))
            ++result.matches;
        result.more =
            matches.partial() || (result.matches == SearchCount::kMost && matches.next(&row));
        // It may have run out of candidates while looking for one more.
        result.more = result.more || matches.partial();
        result.starts_only = matches.starts_only();
        result.stale = matches.stale();
        if (read.ok() && matches.state() == Read::stale)
        {
            result.state = Read::stale;
            return result;
        }
    }
    result.state = read.state();
    return result;
}

Rows<TitleRow> SourceStore::by_ids(jobs::Job &job, std::span<const std::string_view> ids) const
{
    Rows<TitleRow> result;
    Snapshot read(*this, job, "SourceStore::by_ids");
    constexpr Kind kKinds[] = {Kind::movies, Kind::series};
    const ListInfo lists[] = {read.find(kKinds[0]), read.find(kKinds[1])};
    for (unsigned at = 0; at < 2; ++at)
        if (lists[at].state == Read::stale)
            result.stale |= mask(kKinds[at]);
    for (const auto id : ids)
    {
        if (read.cancelled())
            break;
        bool found = false;
        for (unsigned at = 0; at < 2 && !found; ++at)
        {
            if (lists[at].state != Read::ok)
                continue;
            Query query(read.db, s_titles_by, lists[at].gen, i_id, hash_of(id), 0, 0, -1);
            while (!found && query.row())
                if (query.text(0) == id)
                {
                    result.rows.push_back(title_row(query, kKinds[at]));
                    found = true;
                }
        }
    }
    result.state = read.state();
    if (result.stale != 0 && read.ok() && lists[0].state != Read::ok && lists[1].state != Read::ok)
        result.state = Read::stale;
    return result;
}

Page<ChannelRow> SourceStore::by_copy_key(jobs::Job &job, std::uint64_t key, const Key &after,
                                          unsigned limit) const
{
    limit = page_limit(limit);
    Page<ChannelRow> page;
    page.next = after;
    Snapshot read(*this, job, "SourceStore::by_copy_key");
    if (const auto info = read.list(Kind::live); read.ok())
    {
        Query query(read.db, s_channels_by, info.gen, i_copy, key,
                    read.rank_after(s_channel_key, info, after), 0, limit + 1);
        while (query.row())
        {
            page.rows.push_back(channel_row(query));
            read.add_alts(info.gen, &page.rows.back());
        }
        end_page(&page, limit);
        if (page.more)
            read.goes_on(after, page.next);
    }
    page.state = read.state();
    return page;
}

Rows<ChannelRow> SourceStore::channels_by_id(jobs::Job &job,
                                             std::span<const std::string_view> ids) const
{
    Rows<ChannelRow> result;
    Snapshot read(*this, job, "SourceStore::channels_by_id");
    if (const auto info = read.list(list_name(Kind::live)); read.ok())
        for (const auto id : ids)
        {
            if (read.cancelled())
                break;
            Query query(read.db, s_channels_by, info.gen, i_id, hash_of(id), 0, 0, -1);
            while (query.row())
                if (query.text(0) == id)
                {
                    result.rows.push_back(channel_row(query));
                    read.add_alts(info.gen, &result.rows.back());
                    break;
                }
        }
    result.state = read.state();
    if (result.state != Read::ok)
        result.rows.clear();
    return result;
}

Read SourceStore::check(jobs::Job &job) const
{
    Snapshot read(*this, job, "SourceStore::check");
    if (read.ok())
        ptv::check(read.db);
    return read.state();
}

Read SourceStore::ChannelScan::next(jobs::Job &job, std::vector<ChannelRow> *out, unsigned limit)
{
    limit = std::clamp(limit, 1u, kMost);
    Snapshot read(store_, job, "SourceStore::ChannelScan");
    const auto info = read.list(list_name(Kind::live));
    if (!read.ok())
        return read.state();
    if (gen_ != 0 && gen_ != info.gen)
        return Read::changed;
    const auto before = out->size();
    auto pos = pos_;
    std::size_t bytes = 0;
    {
        Query query(read.db, s_channels, info.gen, pos, limit);
        while (bytes < kMostBytes && query.row())
        {
            auto row = channel_row(query);
            if (row.pos < pos)
                read.db.note(kMisplaced);
            pos = row.pos + 1;
            bytes += text_bytes(row);
            out->push_back(std::move(row));
        }
    }
    if (out->size() != before)
    {
        const auto with = read.add_alts(info.gen, std::span(*out).subspan(before), kMostBytes);
        out->resize(before + with);
        pos = out->back().pos + 1;
    }
    if (!read.ok()) // the same batch again next time
    {
        out->resize(before);
        return read.state();
    }
    gen_ = info.gen;
    pos_ = pos;
    return Read::ok;
}

Rows<Details> SourceStore::details(jobs::Job &job, std::string_view id) const
{
    Rows<Details> result;
    Snapshot read(*this, job, "SourceStore::details");
    if (read.ok())
        if (Query query(read.db, s_detail, id); query.row())
            result.rows.push_back({std::string(query.text(0)), std::string(query.text(1)),
                                   std::string(query.text(2)), std::string(query.text(3)),
                                   std::string(query.text(4)), query.number(5) != 0});
    result.state = read.state();
    return result;
}

Rows<EpisodeRow> SourceStore::episodes(jobs::Job &job, std::string_view series) const
{
    Rows<EpisodeRow> result;
    Snapshot read(*this, job, "SourceStore::episodes");
    if (const auto info = read.list(std::string(kEpisodes).append(series)); read.ok())
    {
        Query query(read.db, s_episodes, series, info.gen);
        while (query.row())
            result.rows.push_back({static_cast<int>(query.number(0)),
                                   static_cast<int>(query.number(1)), std::string(query.text(2)),
                                   std::string(query.text(3)), std::string(query.text(4)),
                                   std::string(query.text(5)), std::string(query.text(6))});
    }
    result.state = read.state();
    return result;
}

Read SourceStore::Cursor::next(jobs::Job &job, std::vector<Item> *out, unsigned limit)
{
    limit = std::clamp(limit, 1u, kMost);
    Snapshot read(store_, job, "SourceStore::Cursor");
    const auto info = read.list(kind_);
    if (!read.ok())
        return read.state();
    if (gen_ != 0 && gen_ != info.gen)
        return Read::changed;
    const auto before = out->size();
    auto at = at_;
    for (bool again = true; again && read.ok() && out->size() - before < limit;)
    {
        again = false;
        // The rows under one hash are gone through once for each norm among them.
        const auto next_norm = [&]
        {
            if (!at.other)
                return false;
            at.done.push_back(std::exchange(at.norm, {}));
            at.rank = *std::exchange(at.other, std::nullopt) - 1;
            at.fresh = true;
            return true;
        };
        Query query(read.db, s_title_keys, info.gen, by_norm_ ? i_norm : i_tmdb, at.key, at.rank);
        while (out->size() - before < limit)
        {
            const bool row = query.row();
            if (by_norm_ && (!row || query.number(0) != at.key) && next_norm())
            {
                again = true;
                break;
            }
            if (!row)
                break;
            const auto key = query.number(0), rank = query.number(1);
            if (std::tie(key, rank) <= std::tie(at.key, at.rank))
            {
                read.db.note(kMisplaced);
                break;
            }
            if (!by_norm_)
                out->push_back({key, {}, std::string(query.text(2))});
            else
            {
                auto norm = norm_title(query.text(3));
                if (key != at.key)
                {
                    at.done.clear();
                    at.fresh = true;
                }
                if (std::exchange(at.fresh, false))
                    at.norm = norm;
                if (norm == at.norm)
                    out->push_back({0, std::move(norm), std::string(query.text(2))});
                else if (!at.other && std::ranges::find(at.done, norm) == at.done.end())
                    at.other = rank;
            }
            at.key = key;
            at.rank = rank;
        }
    }
    if (!read.ok()) // the same batch again next time
    {
        out->resize(before);
        return read.state();
    }
    gen_ = info.gen;
    at_ = std::move(at);
    return Read::ok;
}

// ---- writing ----
namespace
{
Fault fault_of(const Connection &db, bool cancelled)
{
    switch (db.error & 0xff)
    {
    case SQLITE_OK:
        return cancelled ? Fault::cancelled : Fault::failed;
    case SQLITE_FULL:
        return Fault::full;
    case SQLITE_BUSY:
        return cancelled ? Fault::cancelled : Fault::busy; // it had stopped waiting
    case SQLITE_INTERRUPT:
        return Fault::cancelled;
    case SQLITE_NOMEM:
        return Fault::memory;
    default:
        return Fault::failed;
    }
}
// Bytes that sort as the numbers do: a tag for the sign and the length, then the bytes that count.
void put_sorted(std::string &out, std::int64_t value)
{
    const auto bits = static_cast<std::uint64_t>(value);
    unsigned bytes = 0;
    for (auto left = value < 0 ? ~bits : bits; left != 0; left >>= 8)
        ++bytes;
    out.push_back(static_cast<char>(value < 0 ? 0x7f - bytes : 0x80 + bytes));
    while (bytes-- != 0)
        out.push_back(static_cast<char>(bits >> (8 * bytes)));
}
std::int64_t take_sorted(std::string_view &in)
{
    const auto tag = static_cast<unsigned char>(in.front());
    const std::size_t bytes = tag < 0x80 ? 0x7f - tag : tag - 0x80;
    std::uint64_t bits = tag < 0x80 ? ~std::uint64_t{0} : 0;
    for (std::size_t at = 1; at <= bytes; ++at)
        bits = (bits << 8) | static_cast<unsigned char>(in[at]);
    in.remove_prefix(1 + bytes);
    return static_cast<std::int64_t>(bits);
}
bool key_before(std::string_view left, std::string_view right)
{
    return left < right;
}
// A row begins with its fold, its id and its place among those staged.
bool row_before(std::string_view left, std::string_view right)
{
    Unpack a{left}, b{right};
    for (int text = 0; text < 2; ++text)
        if (const int order = a.text().compare(b.text()); order != 0)
            return order < 0;
    return a.number() < b.number();
}

// Blocks of records in a file of its own, made when first needed. No journal and no sync: after a
// crash it is deleted. Out of the store's file it locks no reader out and leaves no hole.
class Scratch
{
  public:
    explicit Scratch(std::string path) : path_(std::move(path))
    {
    }
    ~Scratch()
    {
        sqlite3_finalize(add_);
        sqlite3_finalize(get_);
        sqlite3_close(db_);
        if (used_ && !jobs::on_ui_thread()) // left to the next save or writer there
            (void)drop_scratch(path_);
    }
    Scratch(const Scratch &) = delete;
    Scratch &operator=(const Scratch &) = delete;
    bool begin()
    {
        if (!used_)
        {
            used_ = true;
            if (!drop_scratch(path_))
                error_ = SQLITE_CANTOPEN;
            note(sqlite3_open_v2(path_.c_str(), &db_,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                                 nullptr));
            run("PRAGMA page_size=8192;PRAGMA journal_mode=OFF;PRAGMA synchronous=OFF;"
                "PRAGMA locking_mode=EXCLUSIVE;PRAGMA cache_size=-256;"
                "CREATE TABLE block(n INTEGER PRIMARY KEY,bytes BLOB)");
            prepare("INSERT INTO block VALUES(?1,?2)", &add_);
            prepare("SELECT bytes FROM block WHERE n=?1", &get_);
        }
        run("BEGIN");
        return error_ == SQLITE_OK;
    }
    bool commit()
    {
        run("COMMIT");
        return error_ == SQLITE_OK;
    }
    bool add(std::string_view bytes)
    {
        if (error_ != SQLITE_OK)
            return false;
        sqlite3_bind_int64(add_, 1, blocks_++);
        note(sqlite3_bind_blob(add_, 2, bytes.data(), static_cast<int>(bytes.size()),
                               SQLITE_STATIC));
        note(sqlite3_step(add_));
        sqlite3_reset(add_);
        return error_ == SQLITE_OK;
    }
    bool get(std::int64_t block, std::string *bytes)
    {
        if (error_ != SQLITE_OK)
            return false;
        sqlite3_bind_int64(get_, 1, block);
        const int result = sqlite3_step(get_);
        note(result == SQLITE_DONE ? SQLITE_CORRUPT : result);
        if (result == SQLITE_ROW)
            bytes->assign(static_cast<const char *>(sqlite3_column_blob(get_, 0)),
                          static_cast<std::size_t>(sqlite3_column_bytes(get_, 0)));
        sqlite3_reset(get_);
        return error_ == SQLITE_OK;
    }
    std::int64_t blocks() const
    {
        return blocks_;
    }
    // Damage in it is none in the store's file.
    int error() const
    {
        return is_damage(error_) ? SQLITE_IOERR : error_;
    }

  private:
    void note(int result)
    {
        if (error_ == SQLITE_OK && result != SQLITE_OK && result != SQLITE_ROW &&
            result != SQLITE_DONE)
            error_ = result;
    }
    void run(const char *sql)
    {
        if (error_ == SQLITE_OK)
            note(sqlite3_exec(db_, sql, nullptr, nullptr, nullptr));
    }
    void prepare(const char *sql, sqlite3_stmt **statement)
    {
        if (error_ == SQLITE_OK)
            note(sqlite3_prepare_v2(db_, sql, -1, statement, nullptr));
    }
    const std::string path_;
    sqlite3 *db_ = nullptr;
    sqlite3_stmt *add_ = nullptr, *get_ = nullptr;
    std::int64_t blocks_ = 0;
    int error_ = SQLITE_OK;
    bool used_ = false;
};

// Sorts any number of records: as many as its memory holds become a run in the scratch file, and
// the runs are merged as they are read, one block of each in memory. A few never leave it.
class Sorter
{
    auto later() const // a heap's top is its greatest
    {
        return [this](std::size_t left, std::size_t right)
        { return before_(runs_[right].head, runs_[left].head); };
    }

  public:
    using Before = bool (*)(std::string_view, std::string_view);
    Sorter(Scratch &scratch, Before before, std::size_t most)
        : scratch_(scratch), before_(before), most_(most)
    {
    }
    bool add(std::string_view record)
    {
        if (!records_.empty() &&
            bytes_.size() + record.size() + (records_.size() + 1) * sizeof(Record) > most_ &&
            !spill())
            return false;
        records_.push_back(
            {static_cast<std::uint32_t>(bytes_.size()), static_cast<std::uint32_t>(record.size())});
        if (bytes_.size() + record.size() > bytes_.capacity()) // no more than it may hold
            bytes_.reserve(
                std::max(std::min(2 * bytes_.capacity(), most_), bytes_.size() + record.size()));
        bytes_.append(record);
        return true;
    }
    // After the last add(): whether the runs' blocks take too much memory to merge them all.
    bool crowded() const
    {
        std::size_t bytes = 0;
        for (const auto &run : runs_)
            bytes += run.largest;
        return runs_.size() > 1 && bytes > kMergeMemory;
    }
    // Makes one run of the first of them, no more than it must.
    bool merge(const iptv::StoreWatch &watch)
    {
        std::size_t left = 0, bytes = 0, largest = 0, count = 0;
        for (const auto &run : runs_)
            left += run.largest;
        for (; count < runs_.size() &&
               (count < 2 ||
                (bytes + runs_[count].largest <= kMergeMemory && left + largest > kMergeMemory));
             ++count)
        {
            bytes += runs_[count].largest;
            left -= runs_[count].largest;
            largest = std::max(largest, runs_[count].largest);
        }
        Run made;
        std::string_view record;
        if (!open(count) || !begin_run(made))
            return false;
        while (next(&record))
            if (!put(made, record) || watch.cancelled())
                return false;
        if (!end_run(made))
            return false;
        runs_.erase(runs_.begin(), runs_.begin() + static_cast<std::ptrdiff_t>(count));
        runs_.push_back(std::move(made));
        return true;
    }
    // When no longer crowded().
    bool start()
    {
        sort();
        if (!records_.empty())
            runs_.emplace_back(); // the last one, still in memory
        return open(runs_.size());
    }
    // Good until the next call. False at the end too: Scratch::error() tells.
    bool next(std::string_view *record)
    {
        if (taken_)
        {
            taken_ = false;
            if (!advance(heap_.back()))
                return false;
            if (runs_[heap_.back()].ended)
                heap_.pop_back();
            else
                std::push_heap(heap_.begin(), heap_.end(), later());
        }
        if (heap_.empty())
            return false;
        std::pop_heap(heap_.begin(), heap_.end(), later());
        taken_ = true;
        *record = runs_[heap_.back()].head;
        return true;
    }

  private:
    struct Record
    {
        std::uint32_t at, size;
    };
    struct Run
    {
        std::int64_t block = 0, end = 0;
        std::size_t largest = 0; // block
        std::string bytes;
        std::string_view rest, head;
        bool ended = false;
    };
    std::string_view view(Record record) const
    {
        return std::string_view(bytes_).substr(record.at, record.size);
    }
    void sort()
    {
        std::sort(records_.begin(), records_.end(),
                  [this](Record left, Record right) { return before_(view(left), view(right)); });
    }
    // Ready to merge the first `count` runs.
    bool open(std::size_t count)
    {
        heap_.clear();
        for (std::size_t at = 0; at < count; ++at)
        {
            if (!advance(at))
                return false;
            heap_.push_back(at);
        }
        std::make_heap(heap_.begin(), heap_.end(), later());
        return true;
    }
    bool begin_run(Run &run)
    {
        run.block = scratch_.blocks();
        return scratch_.begin();
    }
    bool put(Run &run, std::string_view record)
    {
        constexpr std::size_t kBlock = 8100; // with its number it fills a page of the scratch file
        if (!run.bytes.empty() && run.bytes.size() + record.size() + 5 > kBlock && !put_block(run))
            return false;
        put_text(run.bytes, record);
        return true;
    }
    bool put_block(Run &run)
    {
        run.largest = std::max(run.largest, run.bytes.size());
        const bool ok = scratch_.add(run.bytes);
        run.bytes.clear();
        return ok;
    }
    bool end_run(Run &run)
    {
        const bool ok = put_block(run) && scratch_.commit();
        run.end = scratch_.blocks();
        std::string().swap(run.bytes); // its memory too, until it is read
        return ok;
    }
    bool spill()
    {
        sort();
        Run run;
        if (!begin_run(run))
            return false;
        for (const auto record : records_)
            if (!put(run, view(record)))
                return false;
        if (!end_run(run))
            return false;
        runs_.push_back(std::move(run));
        records_.clear();
        bytes_.clear();
        return true;
    }
    bool advance(std::size_t at)
    {
        auto &run = runs_[at];
        if (run.end == 0) // in memory
        {
            run.ended = taken_records_ == records_.size();
            if (!run.ended)
                run.head = view(records_[taken_records_++]);
            return true;
        }
        if (run.rest.empty())
        {
            run.ended = run.block == run.end;
            if (run.ended)
                return true;
            if (!scratch_.get(run.block++, &run.bytes))
                return false;
            run.rest = run.bytes;
        }
        Unpack in{run.rest};
        run.head = in.text();
        run.rest = in.rest;
        return true;
    }
    Scratch &scratch_;
    const Before before_;
    const std::size_t most_;
    std::string bytes_;
    std::vector<Record> records_;
    std::size_t taken_records_ = 0;
    std::vector<Run> runs_;
    std::vector<std::size_t> heap_;
    bool taken_ = false; // the heap's last is out: its head was given
};

// Changes when any other connection has written to the file.
constexpr const char *kOthersWrites = "PRAGMA data_version";
std::int64_t used_pages(Connection &db)
{
    return db.pragma("PRAGMA page_count") - db.pragma("PRAGMA freelist_count");
}
std::string join(const std::vector<std::string> &words)
{
    std::string text;
    for (const auto &word : words)
        text.append(text.empty() ? "" : " ").append(word);
    return text;
}
} // namespace

// What a save has yet to write, in this order. Channels are numbered by name first, then written
// by pos: a page in the provider's order is then rows that lie together.
struct SourceStore::Writer::Sorting
{
    explicit Sorting(const std::string &path) : scratch(path)
    {
    }
    Scratch scratch; // before those that use it
    std::optional<Sorter> rows{std::in_place, scratch, row_before, kRowMemory};
    std::optional<Sorter> placed;
    std::optional<Sorter> entries{std::in_place, scratch, key_before, kKeyMemory};
    std::optional<Sorter> words{std::in_place, scratch, key_before, kKeyMemory};
    bool started = false;       // the front one of them is being read
    std::string fold, id, made; // the row before; a record being made
    bool any = false;

    Sorter &front()
    {
        return rows ? *rows : placed ? *placed : entries ? *entries : *words;
    }
    void entry(int index, std::int64_t a, std::int64_t b, std::int64_t at)
    {
        made.assign(1, static_cast<char>(index));
        for (const auto value : {a, b, at})
            put_sorted(made, value);
        (void)entries->add(made); // scratch.error() tells
    }
    void word(std::string_view word, std::int64_t rank)
    {
        made.assign(word).push_back('\0'); // no word has one
        put_sorted(made, rank);
        (void)words->add(made);
    }
};

std::unique_ptr<SourceStore::Writer> SourceStore::write(Kind list, std::uint64_t saved,
                                                        jobs::Job &job, ListNote note, Fault *why)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::write");
    if (why)
        *why = Fault::failed;
    if (note.known.size() > ListNote::kMostKnown || note.extra.size() > ListNote::kMostExtra)
    {
        if (why)
            *why = Fault::note_too_long;
        return nullptr;
    }
    if (why && !writing_ && role_ == Role::writer && !jobs::on_ui_thread() && damaged(file_->path))
        *why = Fault::doubted;
    if (writing_ || !may_write())
        return nullptr;
    std::unique_ptr<Writer> writer(new Writer(*this, list, saved, std::move(note), job));
    const bool begun = writer->begin();
    if (why)
        *why = writer->fault();
    return begun ? std::move(writer) : nullptr;
}

SourceStore::Writer::Writer(SourceStore &store, Kind kind, std::uint64_t saved, ListNote note,
                            jobs::Job &job)
    : store_(store), kind_(kind), saved_(saved), note_(std::move(note)), job_(job)
{
    store_.writing_ = true;
}
SourceStore::Writer::~Writer()
{
    abandon();
}
bool SourceStore::Writer::usable()
{
    if (!ended_ && fault_ == Fault::none && damaged(store_.file_->path))
        fault_ = Fault::doubted; // a reader met damage meanwhile
    return !ended_ && fault_ == Fault::none && !jobs::on_ui_thread();
}
// After anything but room, a wait, a cancel, memory or misuse the drive itself may have failed: the
// file is left to be checked. It is so during a save too: synchronous=NORMAL syncs a journal and
// its length at once, and a power cut may keep the length alone.
void SourceStore::Writer::fail(bool cancelled)
{
    fault_ = fault_of(*store_.connection_, cancelled);
    const int error = store_.connection_->error;
    report(error);
    if (fault_ == Fault::failed && error != SQLITE_MISUSE)
        doubt(*store_.file_, error);
}

// One that SQLite called damaged takes no more: the next writer's open sets it aside.
bool SourceStore::may_write()
{
    if (role_ != Role::writer || jobs::on_ui_thread() || damaged(file_->path))
        return false;
    if (std::exchange(sort_left_, false))
        (void)drop_scratch(scratch_of(file_->path));
    return true;
}
// After a change, with no transaction open. `changed`: it had marked the file unclean.
void SourceStore::settle(bool changed)
{
    if (std::exchange(connection_->drive_failed, false))
        doubt(*file_, SQLITE_IOERR);
    if (doubted(file_->path))
        mark_doubtful(*connection_, file_->path);
    else if (changed || unmarked_)
    {
        unmarked_ = !mark_clean(*connection_, *file_);
        if (connection_->drive_failed)
            settle(false);
    }
}
bool SourceStore::settled(bool ok)
{
    if (const int error = connection_->error;
        !ok && error != SQLITE_OK && fault_of(*connection_, false) == Fault::failed)
    {
        report(error);
        if (error != SQLITE_MISUSE)
            doubt(*file_, error);
        settle(false);
    }
    else if (connection_->drive_failed)
        settle(false);
    return ok;
}

bool SourceStore::Writer::begin()
{
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    if (watched.watch.cancelled() || !db.run("PRAGMA synchronous=NORMAL"))
    {
        fail(watched.watch.cancelled());
        return false;
    }
    // Never a number used before, by any list: a cut save may have left rows under it, and the
    // largest goes to the end of every table.
    Transaction change(db, job_);
    {
        Query list(db, s_list, list_name(kind_));
        old_gen_ = list.row() ? list.number(0) : 0;
    }
    // Nor one still in a table, should the number kept be damaged: its rows would mix with these.
    constexpr auto kMostGen = std::int64_t{1} << 62;
    const auto kept = meta(db, "gen").value_or(0);
    {
        Query last(db, s_last_gen, kMostGen);
        gen_ = std::max(kept < kMostGen ? kept : 0, last.row() ? last.number(0) : 0) + 1;
    }
    pages_ = used_pages(db);
    sorting_ = std::make_unique<Sorting>(scratch_of(store_.file_->path));
    if (kind_ == Kind::live)
        sorting_->placed.emplace(sorting_->scratch, key_before, kRowMemory);
    version_ = db.pragma(kOthersWrites);
    if (set_meta(db, "gen", gen_) && set_meta(db, "clean", 0) &&
        Query(db, s_add_list, list_name(kind_), store_.source_fp_).done() && change.commit())
        return begun_ = true;
    fail(watched.watch.cancelled());
    return false;
}

// Sorts rows as `make` puts them, 2,000 at a time. The store's file is not touched.
template <class Row, class Make>
static bool stage_rows(jobs::Job &job, Connection &db, const iptv::StoreWatch &watch,
                       Sorter &sorter, const Scratch &scratch, std::span<const Row> rows,
                       const Make &make)
{
    std::string record;
    while (!rows.empty())
    {
        (void)job.checkpoint("store/stage");
        if (watch.cancelled())
            return false;
        const auto batch = rows.first(std::min<std::size_t>(rows.size(), SourceStore::kBatchRows));
        for (const auto &row : batch)
        {
            if (row.id.empty())
                continue;
            record.clear();
            put_text(record, fold_word(row.name));
            put_text(record, row.id);
            make(row, record);
            if (!sorter.add(record))
            {
                db.note(scratch.error());
                return false;
            }
        }
        rows = rows.subspan(batch.size());
    }
    return true;
}

bool SourceStore::Writer::stage(std::span<const ChannelIn> rows)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::stage");
    if (!usable() || kind_ != Kind::live || sorting_->started)
        return false;
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    const bool ok = stage_rows(
        job_, db, watched.watch, *sorting_->rows, sorting_->scratch, rows,
        [&](const ChannelIn &row, std::string &out)
        {
            // Every field there is: another one must be saved too.
            const auto [key, quality, country, weak, lone] = channel_copy_key(row.name, row.tvg_id);
            put_number(out, staged_++);
            put_text(out, row.name);
            put_text(out, country);
            put_number(out, static_cast<std::int64_t>(key));
            put_number(out, static_cast<std::int64_t>(quality));
            put_number(out, weak);
            put_number(out, lone);
            put_number(out, row.cat);
            put_number(out, row.number);
            for (const auto field : {row.logo, row.url, row.tvg_id, row.tvg_name, row.extra})
                put_text(out, field);
            put_number(out, row.first_seen);
            put_number(out, static_cast<std::int64_t>(row.alts.size()));
            for (const auto &alt : row.alts)
            {
                put_text(out, alt.url);
                put_text(out, alt.group);
            }
        });
    if (!ok)
        fail(watched.watch.cancelled());
    return ok;
}

bool SourceStore::Writer::stage(std::span<const TitleIn> rows)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::stage");
    if (!usable() || kind_ == Kind::live || sorting_->started)
        return false;
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    const bool ok =
        stage_rows(job_, db, watched.watch, *sorting_->rows, sorting_->scratch, rows,
                   [&](const TitleIn &row, std::string &out)
                   {
                       put_number(out, staged_++);
                       put_text(out, row.name);
                       put_number(out, row.tmdb.has_value());
                       put_number(out, row.tmdb.value_or(0));
                       for (const std::int64_t value :
                            {std::int64_t{row.year}, row.cat, row.added, std::int64_t{row.adult}})
                           put_number(out, value);
                       put_text(out, row.logo);
                       put_number(out, row.rating);
                       put_text(out, row.ext);
                   });
    if (!ok)
        fail(watched.watch.cancelled());
    return ok;
}

bool SourceStore::Writer::categories(std::span<const CategoryRow> rows)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::categories");
    if (!usable())
        return false;
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    bool ok = true;
    while (ok && !rows.empty())
    {
        const auto batch = rows.first(std::min<std::size_t>(rows.size(), kBatchRows));
        (void)job_.checkpoint("store/categories");
        store_.file_->give_way(watched.watch);
        ok = !watched.watch.cancelled();
        if (!ok)
            break;
        Transaction change(db, job_);
        for (const auto &row : batch)
            ok = ok && Query(db, s_add_cat, gen_, row.cat, row.name, row.titles, row.adult, row.pos)
                           .done();
        ok = ok && change.commit();
        rows = rows.subspan(batch.size());
    }
    if (!ok)
        fail(watched.watch.cancelled());
    return ok;
}

SourceStore::Writer::Step SourceStore::Writer::order_chunk()
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::order_chunk");
    if (!usable())
        return Step::failed;
    if (ordered_)
        return Step::done;
    (void)job_.checkpoint("store/chunk");
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    const auto failed = [&]
    {
        fail(watched.watch.cancelled());
        return Step::failed;
    };
    store_.file_->give_way(watched.watch);
    if (watched.watch.cancelled())
        return failed();
    auto &sorting = *sorting_;
    if (!sorting.started && sorting.front().crowded())
    {
        if (sorting.front().merge(watched.watch))
            return Step::more;
        db.note(sorting.scratch.error());
        return failed();
    }
    if (!std::exchange(sorting.started, true) && !sorting.front().start())
        db.note(sorting.scratch.error());
    Transaction change(db, job_);
    const bool more = sorting.rows     ? order_rows()
                      : sorting.placed ? place_channels()
                                       : order_keys();
    db.note(sorting.scratch.error());
    if (db.error != SQLITE_OK || !change.commit())
        return failed();
    if (more)
        return Step::more;
    // The next of them; what the last one sorted in is free again.
    sorting.started = false;
    if (sorting.rows)
        sorting.rows.reset();
    else if (sorting.placed)
        sorting.placed.reset();
    else if (sorting.entries)
        sorting.entries.reset();
    else
        ordered_ = true;
    if (!ordered_)
        return Step::more;
    sorting_.reset();
    return Step::done;
}

// Numbers up to kBatchRows rows in name order; writes titles, and puts channels in the provider's.
// False after the last.
bool SourceStore::Writer::order_rows()
{
    auto &db = *store_.connection_;
    auto &sorting = *sorting_;
    const bool live = kind_ == Kind::live;
    std::vector<std::string> of_name;
    std::string all, placed;
    for (unsigned read = 0; read < kBatchRows; ++read)
    {
        std::string_view record;
        if (!sorting.rows->next(&record))
            return false;
        Unpack in{record};
        const auto fold = in.text(), id = in.text();
        const auto pos = in.number();
        if (std::exchange(sorting.any, true) && id == sorting.id && fold == sorting.fold)
            continue; // listed twice: a key names one row, the one listed first
        sorting.id = id;
        sorting.fold = fold;
        const auto rank = rank_++;
        if (rank % kMarkEvery == 0 && !Query(db, s_add_mark, gen_, fold, id, rank).done())
            return false;
        const auto rest = in.rest;
        const auto name = in.text();
        title_words(name, of_name);
        bool hidden = false;
        for (const auto &word : of_name)
        {
            hidden = hidden || !has_word(fold, word);
            if (!only_digits(word)) // Page::starts_only says what that leaves out
                sorting.word(word, rank);
        }
        all = hidden ? join(of_name) : std::string();
        const auto at = live ? pos : rank;
        sorting.entry(i_id, hash_of(id), 0, at);
        if (live)
        {
            (void)in.text();
            const auto key = in.number();
            (void)in.number(); // quality
            (void)in.number(); // weak
            const bool lone = in.number() != 0;
            const auto cat = in.number();
            sorting.entry(i_cat, cat, 0, at);
            sorting.entry(i_name, 0, rank, at);
            sorting.entry(i_cat_name, cat, rank, at);
            if (!lone) // a header is a copy of nothing
                sorting.entry(i_copy, key, rank, at);
            placed.clear();
            put_sorted(placed, pos);
            for (const auto text : {id, fold, std::string_view(all)})
                put_text(placed, text);
            placed.append(rest);
            (void)sorting.placed->add(placed);
            continue;
        }
        const bool has_tmdb = in.number() != 0;
        const auto tmdb = in.number(), year = in.number(), cat = in.number(), added = in.number(),
                   adult = in.number();
        sorting.entry(i_cat, cat, 0, at);
        sorting.entry(i_newest, cat, ~added, at);
        if (has_tmdb)
            sorting.entry(i_tmdb, tmdb, 0, at);
        sorting.entry(i_norm, hash_of(norm_title(name)), 0, at);
        Query add(db, s_add_title, gen_, rank, id, name, fold,
                  has_tmdb ? std::optional(tmdb) : std::nullopt, year, cat, added, adult);
        add.bind(in.text());
        add.bind(in.number());
        add.bind(in.text());
        if (hidden)
            add.bind(all);
        else
            add.bind(nullptr);
        if (!add.done())
            return false;
    }
    return true;
}

// Writes up to kBatchRows channels by pos. False after the last.
bool SourceStore::Writer::place_channels()
{
    auto &db = *store_.connection_;
    for (unsigned read = 0; read < kBatchRows; ++read)
    {
        std::string_view record;
        if (!sorting_->placed->next(&record))
            return false;
        const auto pos = take_sorted(record);
        Unpack in{record};
        const auto id = in.text(), fold = in.text(), words = in.text(), name = in.text(),
                   country = in.text();
        Query add(db, s_add_channel, gen_, pos, id, name, fold, country);
        for (int number = 0; number < 6;
             ++number) // copy key, quality, weak, lone, category, number
            add.bind(in.number());
        for (int text = 0; text < 4; ++text) // logo, url, tvg_id, tvg_name
            add.bind(in.text());
        const auto extra = in.text();
        const auto given = in.number();
        auto first_seen = given ? given : static_cast<std::int64_t>(saved_);
        if (given == 0 && old_gen_ != 0)
        {
            Query seen(db, s_channels_by, old_gen_, i_id, hash_of(id), 0, 0, -1);
            while (seen.row())
                if (seen.text(0) == id)
                {
                    first_seen = seen.number(12);
                    break;
                }
        }
        add.bind(first_seen);
        add.bind_blob(extra);
        if (words.empty())
            add.bind(nullptr);
        else
            add.bind(words);
        if (!add.done())
            return false;
        for (std::int64_t slot = 0, slots = in.number(); slot < slots; ++slot)
        {
            const auto url = in.text(), group = in.text();
            if (!Query(db, s_add_alt, gen_, pos, slot, url, group).done())
                return false;
        }
    }
    return true;
}

// Writes up to kBatchEntries keys of the index, or words with their ranks. False after the last.
bool SourceStore::Writer::order_keys()
{
    auto &db = *store_.connection_;
    std::string_view key;
    if (sorting_->entries)
    {
        for (unsigned read = 0; read < kBatchEntries; ++read)
        {
            if (!sorting_->entries->next(&key))
                return false;
            Query add(db, s_add_entry, gen_, static_cast<int>(key.front()));
            key.remove_prefix(1);
            for (int value = 0; value < 3; ++value)
                add.bind(take_sorted(key));
            if (!add.done())
                return false;
        }
        return true;
    }
    std::string word, ranks;
    std::int64_t last = 0, previous = 0;
    unsigned in_row = 0;
    const auto write = [&]
    {
        if (in_row == 0)
            return true;
        Query add(db, s_add_word, gen_, word, last);
        add.bind_blob(ranks);
        const bool added = add.done();
        ranks.clear();
        return added;
    };
    bool more = true;
    for (unsigned read = 0; read < kBatchEntries; ++read)
    {
        more = sorting_->words->next(&key);
        if (!more)
            break;
        const auto end = key.find('\0');
        const auto next = key.substr(0, end);
        key.remove_prefix(end + 1);
        const auto rank = take_sorted(key);
        if (in_row == kWordRanks || next != word)
        {
            if (!write())
                return false;
            word = next;
            in_row = 0;
            previous = 0;
        }
        else
        {
            put_number(ranks, last - previous);
            previous = last;
        }
        ++in_row;
        last = rank;
    }
    return write() && more;
}

bool SourceStore::Writer::flip()
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::flip");
    if (!usable() || !ordered_)
        return false;
    (void)job_.checkpoint("store/flip");
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    bool ok = !watched.watch.cancelled() && db.run("PRAGMA synchronous=FULL");
    const auto &path = store_.file_->path;
    const auto asides = any_aside(path) ? asides_at(path, store_.source_fp_) : Asides{};
    Held now;
    bool certain = false; // later than any list aside
    if (ok)
    {
        Transaction change(db, job_);
        // Later than any there is, in files of other layouts too.
        std::int64_t turn = read_kept(db, &now) ? now.last() : 0;
        turn = highest_turn(path, turn);
        bool told = true;
        for (const auto &held : asides)
        {
            turn = std::max(turn, held.order);
            told = told && held.told();
        }
        // One not known to be newer than those aside is the earliest there is, and in doubt.
        const bool sure = note_.origin == Origin::native && !note_.behind;
        const auto order = turn + (told ? 1 : kUnseenStep);
        turn = sure ? order : 1;
        certain = sure && told;
        now.state = Held::State::lists;
        const auto kind = static_cast<std::size_t>(kind_);
        now.turns[kind] = turn;
        for (const auto &held : asides)
            if (sure && (held.doubtful & mask(kind_)) != 0)
                now.seen[kind] = std::max(now.seen[kind], held.turns[kind]);
        // All it wrote is there if nobody else wrote: a second writer's prune would delete it.
        const bool alone = db.pragma(kOthersWrites) == version_;
        if (!alone)
            diag::event("source store: another writer in the file, save abandoned");
        const auto add_list = [&]
        {
            Query add(db, s_flip, list_name(kind_), gen_, saved_, store_.source_fp_, rank_,
                      note_.origin, kKeysVersion, note_.behind);
            add.bind_blob(note_.known);
            add.bind_blob(note_.extra);
            return add.done();
        };
        const auto mark_turn = [&] // a statement is used once in an expression
        {
            const auto doubt = doubt_row(static_cast<std::size_t>(kind_));
            return certain ? Query(db, s_unkeep, doubt).done()
                           : Query(db, s_keep, doubt, turn).done();
        };
        ok = alone && mark_turn() && add_list() && Query(db, s_keep, kind_, turn).done() &&
             set_meta(db, std::string("pages:") + list_name(kind_), used_pages(db) - pages_) &&
             set_meta(db, "order", order) &&
             set_meta(db, seen_key(kind_), now.seen[static_cast<std::size_t>(kind_)]) &&
             set_meta(db, "clean", !doubted(store_.file_->path)) && change.commit();
    }
    if (!ok)
    {
        fail(watched.watch.cancelled());
        return false;
    }
    store_.unmarked_ = false; // it marked the file too
    auto &outdated = store_.file_->outdated;
    outdated.fetch_and(~mask(kind_));
    outdated.fetch_or(outdated_by(now, asides) & mask(kind_));
    {
        const std::lock_guard lock(g_files_mutex);
        g_saved.insert(path);
    }
    (void)sync_folder(path); // for its owner, who may delete what it was copied from
    if (certain)
        sweep(*store_.file_, store_.source_fp_, mask(kind_));
    end();
    return true;
}

void SourceStore::Writer::end()
{
    ended_ = true;
    store_.writing_ = false;
    sorting_.reset(); // and its file
}

void SourceStore::Writer::abandon()
{
    if (ended_)
        return;
    const bool ui = jobs::on_ui_thread(); // no disk work there: the next open or save cleans up
    std::optional<jobs::DiskScope> disk;
    if (!ui)
        disk.emplace(jobs::Disk::bulk, "SourceStore::abandon");
    store_.sort_left_ = ui;
    end();
    if (!ui)
        store_.settle(begun_); // before begin() was done, the file is as it was
}

bool SourceStore::prune(jobs::Job &job)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::prune");
    if (writing_ || !may_write())
        return false;
    const bool ok = settled(prune_rows(job));
    settle(true);
    return ok;
}

bool SourceStore::prune_rows(jobs::Job &job)
{
    auto &db = *connection_;
    const Watched watched(db, job, kWriterWaitsMs);
    const auto cut = [&]
    {
        (void)job.checkpoint("store/prune");
        file_->give_way(watched.watch);
        return watched.watch.cancelled() || db.error != SQLITE_OK;
    };
    if (watched.watch.cancelled() || !db.run("PRAGMA synchronous=NORMAL"))
        return false;
    {
        Transaction change(db, job);
        if (!set_meta(db, "clean", 0) || !change.commit())
            return false;
    }
    std::int64_t gens[3] = {}, most_pages = 0;
    for (const auto kind : {Kind::live, Kind::movies, Kind::series})
    {
        if (Query list(db, s_list, list_name(kind));
            list.row() && list.number(5) != static_cast<int>(Origin::rejected))
            gens[static_cast<unsigned>(kind)] = list.number(0);
        most_pages =
            std::max(most_pages, meta(db, std::string("pages:") + list_name(kind)).value_or(0));
    }
    // `drop` deletes the first rows of a generation no list has, in one transaction, until its
    // table has none. They go in key order: each page is emptied once.
    const auto sweep = [&](Sql first, const auto &drop)
    {
        for (std::int64_t passed = -1;;)
        {
            std::int64_t gen = 0;
            {
                Query query(db, first, passed);
                if (!query.row())
                    return db.error == SQLITE_OK;
                gen = query.number(0);
            }
            if (gen <= passed)
            {
                db.note(kMisplaced);
                return false;
            }
            if (std::ranges::find(gens, gen) != std::end(gens))
            {
                passed = gen;
                continue;
            }
            if (cut())
                return false;
            Transaction change(db, job);
            const auto changes = sqlite3_total_changes64(db.db);
            if (!drop(gen))
                return false;
            if (sqlite3_total_changes64(db.db) == changes) // else for ever; or another took them
                if (Query left(db, first, passed); left.row() && left.number(0) == gen)
                    db.note(kMisplaced);
            if (!change.commit())
                return false;
        }
    };
    const auto drop_rows = [&](Sql first, Sql drop, std::int64_t gen)
    {
        std::int64_t end = 0;
        if (Query query(db, first, gen - 1); query.row())
            end = query.number(1) + kBatchRows;
        return Query(db, drop, gen, end).done() &&
               (drop != s_drop_channels || Query(db, s_drop_alts, gen, end).done());
    };
    const auto drop_entries = [&](std::int64_t gen)
    {
        std::int64_t last[4] = {};
        {
            Query query(db, s_entries, gen, kBatchEntries);
            while (query.row())
                for (int column = 0; column < 4; ++column)
                    last[column] = query.number(column);
        }
        return Query(db, s_drop_entries, gen, last[0], last[1], last[2], last[3]).done();
    };
    const auto drop_words = [&](std::int64_t gen)
    {
        std::string word;
        std::int64_t rank = 0;
        {
            Query query(db, s_words, gen, kBatchEntries);
            while (query.row())
            {
                word = query.text(0);
                rank = query.number(1);
            }
        }
        return Query(db, s_drop_words, gen, word, rank).done();
    };
    if (!sweep(s_channel_gen,
               [&](std::int64_t gen) { return drop_rows(s_channel_gen, s_drop_channels, gen); }) ||
        !sweep(s_title_gen,
               [&](std::int64_t gen) { return drop_rows(s_title_gen, s_drop_titles, gen); }) ||
        !sweep(s_entry_gen, drop_entries) || !sweep(s_word_gen, drop_words) ||
        !sweep(s_mark_gen, [&](std::int64_t gen) { return Query(db, s_drop_marks, gen).done(); }) ||
        !sweep(s_cat_gen, [&](std::int64_t gen) { return Query(db, s_drop_cats, gen).done(); }))
        return false;
    std::string name(kEpisodes);
    for (;;)
    {
        std::int64_t gen = 0;
        {
            Query list(db, s_episode_lists, name);
            if (!list.row())
                break;
            name = list.text(0);
            gen = list.number(1);
        }
        if (cut())
            return false;
        Transaction change(db, job);
        if (!Query(db, s_drop_episodes, std::string_view(name).substr(kEpisodes.size()), gen)
                 .done() ||
            !change.commit())
            return false;
    }
    // A save writes its list beside the old one: that much room is taken again by the next. Given
    // back, its pages would be moved here and there each time, and the file would grow again.
    const auto free_pages = [&] { return db.pragma("PRAGMA freelist_count"); };
    for (auto free = free_pages(); db.error == SQLITE_OK && free >= most_pages + kVacuumPages;)
    {
        if (cut())
            return false;
        Transaction change(db, job);
        if (!db.run(("PRAGMA incremental_vacuum(" + std::to_string(kVacuumPages) + ")").c_str()) ||
            !change.commit())
            return false;
        if (const auto before = std::exchange(free, free_pages()); free >= before)
            break; // it gives none back
    }
    return db.error == SQLITE_OK;
}

bool SourceStore::mark(jobs::Job &job, Kind list, std::int64_t gen, Origin origin)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::mark");
    return !writing_ && may_write() && settled(set_origin(job, list, gen, origin));
}
bool SourceStore::set_origin(jobs::Job &job, Kind list, std::int64_t gen, Origin origin)
{
    auto &db = *connection_;
    const Watched watched(db, job, kWriterWaitsMs);
    if (watched.watch.cancelled() || !db.run("PRAGMA synchronous=FULL"))
        return false;
    Transaction change(db, job);
    return Query(db, s_set_origin, list_name(list), gen, source_fp_, origin).done() &&
           sqlite3_changes(db.db) == 1 &&
           (origin != Origin::rejected || Query(db, s_unkeep, list).done()) && change.commit();
}

bool SourceStore::save_details(jobs::Job &job, std::span<const Details> rows)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::save_details");
    return !writing_ && rows.size() <= kBatchRows && may_write() && settled(add_details(job, rows));
}
bool SourceStore::add_details(jobs::Job &job, std::span<const Details> rows)
{
    auto &db = *connection_;
    const Watched watched(db, job, kWriterWaitsMs);
    if (!db.run("PRAGMA synchronous=FULL"))
        return false;
    Transaction change(db, job);
    for (const auto &row : rows)
        if (!Query(db, s_add_detail, row.id, row.plot, row.cast, row.genre, row.poster,
                   row.complete)
                 .done())
            return false;
    return change.commit();
}

bool SourceStore::save_episodes(jobs::Job &job, std::string_view series, std::uint64_t saved,
                                std::span<const EpisodeRow> rows)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::save_episodes");
    return !writing_ && rows.size() <= kBatchRows && may_write() &&
           settled(add_episodes(job, series, saved, rows));
}
bool SourceStore::add_episodes(jobs::Job &job, std::string_view series, std::uint64_t saved,
                               std::span<const EpisodeRow> rows)
{
    auto &db = *connection_;
    const Watched watched(db, job, kWriterWaitsMs);
    const auto name = std::string(kEpisodes).append(series);
    if (!db.run("PRAGMA synchronous=FULL"))
        return false;
    Transaction change(db, job);
    std::int64_t gen = 1;
    if (Query list(db, s_list, name); list.row())
        gen = list.number(0) + 1;
    for (const auto &row : rows)
        if (!Query(db, s_add_episode, series, gen, row.season, row.number, row.id, row.name,
                   row.still, row.ext, row.plot)
                 .done())
            return false;
    return Query(db, s_flip, name, gen, saved, source_fp_, rows.size(), Origin::native,
                 kKeysVersion, 0, nullptr, nullptr)
               .done() &&
           change.commit();
}
} // namespace ptv
