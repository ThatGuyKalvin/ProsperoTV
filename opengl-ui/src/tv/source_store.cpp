// ProsperoTV - One source's channels, films and series in a SQLite file, read a page at a time.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/source_store.hpp"
#include "iptv_store.h"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/title_keys.hpp"
#include <sqlite3.h>
#include <sys/stat.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <type_traits>
#include <utility>

namespace ptv
{
using namespace store;
namespace
{
constexpr int kLayout = 1;                   // user_version
constexpr sqlite3_int64 kMagic = 0x50545653; // application_id, "PTVS"
constexpr int kWriterWaitsMs = 2000;
constexpr int kCheckWaitsMs = 10000;      // for a reader that checks the file as it opens it
constexpr int kMarkWaitsMs = 500;         // to mark the file clean; its job may be let go
constexpr unsigned kCandidates = 50;      // rows a search looks at between two cancel checks
constexpr unsigned kPageBatches = 20;     // of those, for one page
constexpr unsigned kCountBatches = 40;    // and for a count
constexpr std::size_t kMostTerms = 1024;  // more words than this start so: every title is read
constexpr std::int64_t kMarkEvery = 64;   // ranks from one row of `mark` to the next
constexpr unsigned kBatchEntries = 20000; // index rows in one transaction, at most
constexpr unsigned kWordRanks = 128;      // titles in one row of `word`, at most
constexpr unsigned kVacuumPages = 256;    // given back in one transaction: it fits the cache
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
constexpr const char *kSchema =
    "CREATE TABLE meta(key TEXT PRIMARY KEY,value) WITHOUT ROWID;"
    "CREATE TABLE list(name TEXT PRIMARY KEY,gen INTEGER,saved INTEGER,source_fp INTEGER,"
    "state INTEGER,rows INTEGER,legacy_saved INTEGER,keys INTEGER) WITHOUT ROWID;"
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
    s_add_list,
    s_flip,
    s_channels,
    s_channels_by,
    s_channel_at,
    s_channel_key,
    s_alts,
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
constexpr const char *kSql[] = {
    "SELECT value FROM meta WHERE key=?1",
    "INSERT OR REPLACE INTO meta VALUES(?1,?2)",
    "UPDATE meta SET value=1 WHERE key='clean'",
    "PRAGMA journal_mode=DELETE",
    "SELECT gen,saved,source_fp,state,rows,legacy_saved,keys FROM list WHERE name=?1",
    "SELECT 1 FROM list WHERE state=1 LIMIT 1",
    "INSERT OR IGNORE INTO list VALUES(?1,0,0,?2,0,0,0,0)",
    "INSERT OR REPLACE INTO list VALUES(?1,?2,?3,?4,1,?5,?6,?7)",
    PTV_CHANNEL "channel t WHERE gen=?1 AND pos>=?2 ORDER BY pos LIMIT ?3",
    PTV_CHANNEL PTV_BY("channel", "pos"),
    PTV_CHANNEL PTV_RANKED,
    "SELECT t.fold,t.id FROM " PTV_RANKED,
    "SELECT url,grp FROM alt WHERE gen=?1 AND pos=?2 ORDER BY slot",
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
};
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

bool exists(const std::string &path)
{
    if (std::FILE *file = std::fopen(path.c_str(), "rb"))
    {
        std::fclose(file);
        return true;
    }
    return false;
}
std::string journal_of(const std::string &path)
{
    return path + "-journal";
}
// The file goes first: a journal without one is dropped by the next open, but a damaged file
// without its journal could pass for a whole one.
bool delete_file(const std::string &path)
{
    if (exists(path) && std::remove(path.c_str()) != 0)
        return false;
    return !exists(journal_of(path)) || std::remove(journal_of(path).c_str()) == 0;
}
// What a save sorts in. Nothing in it is worth keeping past the save.
std::string scratch_of(const std::string &path)
{
    return path + ".sort";
}
bool set_aside(const std::string &path)
{
    const auto bad = path + ".bad";
    if (!delete_file(bad) || std::rename(path.c_str(), bad.c_str()) != 0)
        return false;
    return !exists(journal_of(path)) ||
           std::rename(journal_of(path).c_str(), journal_of(bad).c_str()) == 0;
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
    std::atomic<bool> wanted{false}; // a read was refused, and none has gone through since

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
    int error = SQLITE_OK;   // the first since it was cleared
    bool tuned = false;      // a reader's cache size is set
    bool no_journal = false; // left so by a mark that failed: it may not write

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
        const int result = sqlite3_open_v2(path.c_str(), &db, flags | SQLITE_OPEN_NOMUTEX, nullptr);
        if (result != SQLITE_OK)
            close();
        return result;
    }
    void note(int result)
    {
        if (error == SQLITE_OK && result != SQLITE_OK && result != SQLITE_ROW &&
            result != SQLITE_DONE)
            error = result;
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

// Undone unless committed.
class Transaction
{
  public:
    Transaction(Connection &connection, jobs::Job &job)
        : connection_(connection), job_(job),
          open_(connection.error == SQLITE_OK && journaled(connection) &&
                connection.run("BEGIN IMMEDIATE"))
    {
    }
    ~Transaction()
    {
        if (open_)
            sqlite3_exec(connection_.db, "ROLLBACK", nullptr, nullptr, nullptr);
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
        if (connection.no_journal) // see set_clean()
            connection.error = SQLITE_IOERR;
        return !connection.no_journal;
    }
    Connection &connection_;
    jobs::Job &job_;
    bool open_;
};

// The job's cancel reaches SQLite's long statements while it lives.
class Watched
{
  public:
    Watched(Connection &connection, const jobs::Job &job, int busy_ms)
        : watch{&job.store(), busy_ms}, connection_(connection)
    {
        connection.error = SQLITE_OK;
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
// Why readers got no store, for as long as the file is the one they were told of: a check is not
// made again for each. A writer that opens the file, or removes it, clears it.
struct Refusal
{
    std::uint64_t source_fp = 0;
    Opened result = Opened::ok;
    struct stat file = {};
};
std::map<std::string, Refusal> g_refusals; // g_files_mutex
void refuse(const std::string &path, std::uint64_t source_fp, Opened result)
{
    Refusal refusal{source_fp, result, {}};
    if (stat(path.c_str(), &refusal.file) != 0)
        return;
    const std::lock_guard lock(g_files_mutex);
    g_refusals[path] = refusal;
}
void forget_refusal(const std::string &path)
{
    const std::lock_guard lock(g_files_mutex);
    g_refusals.erase(path);
}
Opened refused(const std::string &path, std::uint64_t source_fp)
{
    struct stat now = {};
    if (stat(path.c_str(), &now) != 0)
        return Opened::ok; // to be found out
    const std::lock_guard lock(g_files_mutex);
    const auto found = g_refusals.find(path);
    if (found == g_refusals.end())
        return Opened::ok;
    const auto &[source, result, was] = found->second;
    const bool same = now.st_ino == was.st_ino && now.st_size == was.st_size &&
                      now.st_mtim.tv_sec == was.st_mtim.tv_sec &&
                      now.st_mtim.tv_nsec == was.st_mtim.tv_nsec;
    return same && source == source_fp ? result : Opened::ok;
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

// Marks a file clean that is known to be whole. No journal, so it needs no room on a full drive:
// one bit of the row changes in place, beside the counters in page 1, and whatever part of that a
// power cut lets through leaves a whole file. All it vouches for is synced first.
void set_clean(Connection &db)
{
    sqlite3_file *file = nullptr;
    if (sqlite3_file_control(db.db, "main", SQLITE_FCNTL_FILE_POINTER, &file) != SQLITE_OK ||
        file == nullptr || file->pMethods == nullptr ||
        file->pMethods->xSync(file, SQLITE_SYNC_NORMAL) != SQLITE_OK)
        return;
    db.no_journal = true;
    if (db.run("PRAGMA journal_mode=MEMORY"))
        (void)Query(db, s_set_clean).done();
    db.error = SQLITE_OK;
    Query back(db, s_journal);
    db.no_journal = !back.row() || back.text(0) != "delete";
}
// quick_check, on a file that was not closed. Damage becomes the connection's error.
void check(Connection &db)
{
    diag::event("source store: checking a file that was not closed");
    sqlite3_stmt *check = nullptr;
    db.note(sqlite3_prepare_v2(db.db, "PRAGMA quick_check(1)", -1, &check, nullptr));
    const int result = check ? sqlite3_step(check) : SQLITE_ERROR;
    db.note(result);
    const auto *text = result == SQLITE_ROW ? sqlite3_column_text(check, 0) : nullptr;
    if (result == SQLITE_ROW &&
        (text == nullptr || std::string_view(reinterpret_cast<const char *>(text)) != "ok"))
        db.note(SQLITE_CORRUPT);
    sqlite3_finalize(check);
}

// The file opened for writing once it is known to be whole and this source's. A writer replaces
// any other; a reader makes, deletes and renames nothing, and says what it found. Under claim().
Opened open_checked(SourceStore::File &file, std::uint64_t source_fp, Role role, jobs::Job &job,
                    std::shared_ptr<Connection> *opened)
{
    const bool writer = role == Role::writer;
    if (writer)
        (void)delete_file(scratch_of(file.path)); // a killed save's
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        if (!exists(file.path))
        {
            if (!writer)
                return Opened::none;
            if (!delete_file(file.path)) // a journal alone belongs to nothing
                return Opened::failed;
        }
        auto connection = std::make_shared<Connection>();
        auto &db = *connection;
        if (db.open(file.path, SQLITE_OPEN_READWRITE | (writer ? SQLITE_OPEN_CREATE : 0)) !=
            SQLITE_OK)
            return Opened::failed;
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
            (void)(db.error == SQLITE_OK && db.run(kSchema) &&
                   db.run("PRAGMA application_id=0x50545653") && db.run("PRAGMA user_version=1") &&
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
                if (!replace_file(file, delete_file))
                    return Opened::failed;
                continue;
            }
            if (db.error == SQLITE_OK && meta(db, "clean") != 1)
            {
                (void)job.checkpoint("store/check");
                check(db);
                if (db.error == SQLITE_OK)
                {
                    set_clean(db);
                    db.error = SQLITE_OK; // it is whole, marked or not
                }
            }
        }
        const int error = db.error & 0xff;
        if (error == SQLITE_OK)
        {
            const std::lock_guard lock(file.mutex);
            file.source_fp = source_fp;
            file.checked.store(true);
            *opened = std::move(connection);
            return Opened::ok;
        }
        connection->close();
        if (error == SQLITE_INTERRUPT || (error == SQLITE_BUSY && watched.watch.cancelled()))
            return Opened::cancelled;
        if (error == SQLITE_BUSY)
            return Opened::busy;
        if (error != SQLITE_CORRUPT && error != SQLITE_NOTADB)
            return Opened::failed;
        if (!writer)
            return Opened::damaged;
        diag::event("source store: damaged, set aside");
        if (!replace_file(file, set_aside))
            return Opened::failed;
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
            if (db.open(file.path, SQLITE_OPEN_READWRITE) != SQLITE_OK)
            {
                state_ = Read::none;
                return;
            }
            sqlite3_exec(db.db, "PRAGMA query_only=1;PRAGMA mmap_size=0", nullptr, nullptr,
                         nullptr);
        }
        watched_.emplace(db, job, store.role_ == Role::writer ? kWriterWaitsMs : 0);
        begun_ = db.run("BEGIN");
        if (begun_ && !db.tuned && store.role_ == Role::reader)
            db.tuned = db.run("PRAGMA cache_size=-1024");
        state_ = Read::ok;
    }
    ~Snapshot()
    {
        if (const auto end = state(); end == Read::busy)
            store_.file_->wanted.store(true);
        else if (end == Read::ok || end == Read::none || end == Read::stale)
            store_.file_->wanted.store(false);
        if (begun_)
            sqlite3_exec(db.db, "ROLLBACK", nullptr, nullptr, nullptr);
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
    // which must be of this version.
    ListInfo find(std::string_view name, bool keyed = false)
    {
        ListInfo info;
        if (ok())
        {
            Query query(db, s_list, name);
            if (query.row() && static_cast<std::uint64_t>(query.number(2)) == store_.source_fp_ &&
                query.number(3) == 1)
            {
                info.state =
                    keyed && query.number(6) != std::int64_t{kKeysVersion} ? Read::stale : Read::ok;
                info.gen = query.number(0);
                info.saved = static_cast<std::uint64_t>(query.number(1));
                info.rows = query.number(4);
                info.legacy_saved = static_cast<std::uint64_t>(query.number(5));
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
    void add_alts(std::int64_t gen, ChannelRow *row)
    {
        Query query(db, s_alts, gen, row->pos);
        while (query.row())
            row->alts.push_back({std::string(query.text(0)), std::string(query.text(1))});
    }
    Connection &db;

  private:
    const SourceStore &store_;
    jobs::Job &job_;
    const jobs::DiskScope disk_;
    std::unique_lock<std::mutex> use_;
    std::optional<Watched> watched_;
    Read state_ = Read::failed;
    bool begun_ = false;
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
    connection_->close(); // before the next writer may open the file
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
            if (!file->checked_for(source_fp)) // by the one it waited for
                told = refused(file->path, source_fp);
            if (told == Opened::ok && !file->checked_for(source_fp))
            {
                told = open_checked(*file, source_fp, role, job, &connection);
                if (told == Opened::none || told == Opened::other_source || told == Opened::damaged)
                    refuse(file->path, source_fp, told);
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
    const bool ok =
        replace_file(*file,
                     [](const std::string &path)
                     {
                         bool gone = true; // each is tried, whatever became of others
                         for (const auto &name : {path, path + ".bad", scratch_of(path)})
                             gone = delete_file(name) && gone;
                         return gone;
                     });
    file->unclaim();
    return ok;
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
    return Snapshot(*this, job, "SourceStore::info").list(list);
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
        const auto take = [&](Query &&rows)
        {
            while (rows.row())
            {
                page.rows.push_back(channel_row(rows));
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
    }
    page.state = read.state();
    return page;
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
Fault fault_of(const Connection &db, const iptv::StoreWatch &watch)
{
    switch (db.error & 0xff)
    {
    case SQLITE_OK:
        return watch.cancelled() ? Fault::cancelled : Fault::failed;
    case SQLITE_FULL:
        return Fault::full;
    case SQLITE_BUSY:
        return watch.cancelled() ? Fault::cancelled : Fault::busy; // it had stopped waiting
    case SQLITE_INTERRUPT:
        return Fault::cancelled;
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
            (void)delete_file(path_);
    }
    Scratch(const Scratch &) = delete;
    Scratch &operator=(const Scratch &) = delete;
    bool begin()
    {
        if (!used_)
        {
            used_ = true;
            if (!delete_file(path_))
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
    int error() const
    {
        return error_;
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
// Also for a job let go meanwhile: it is one row, and saves the next open a check.
void mark_clean(Connection &db)
{
    db.error = SQLITE_OK;
    sqlite3_busy_timeout(db.db, kMarkWaitsMs);
    set_clean(db);
    sqlite3_busy_timeout(db.db, 0);
}
// A transaction that ended so was taken back whole. After any other error the drive itself may have
// failed: the file is left to be checked. It is so during a save too: synchronous=NORMAL syncs a
// journal and its length at once, and a power cut may keep the length alone.
bool taken_back(Fault fault)
{
    return fault != Fault::failed;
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
                                                        jobs::Job &job, std::uint64_t legacy_saved,
                                                        Fault *why)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::write");
    if (why)
        *why = Fault::failed;
    if (role_ != Role::writer || writing_ || jobs::on_ui_thread())
        return nullptr;
    std::unique_ptr<Writer> writer(new Writer(*this, list, saved, legacy_saved, job));
    const bool begun = writer->begin();
    if (why)
        *why = writer->fault();
    return begun ? std::move(writer) : nullptr;
}

SourceStore::Writer::Writer(SourceStore &store, Kind kind, std::uint64_t saved,
                            std::uint64_t legacy_saved, jobs::Job &job)
    : store_(store), kind_(kind), saved_(saved), legacy_saved_(legacy_saved), job_(job)
{
    store_.writing_ = true;
}
SourceStore::Writer::~Writer()
{
    abandon();
}
bool SourceStore::Writer::usable()
{
    return !ended_ && fault_ == Fault::none && !jobs::on_ui_thread();
}

bool SourceStore::Writer::begin()
{
    auto &db = *store_.connection_;
    const Watched watched(db, job_, kWriterWaitsMs);
    if (watched.watch.cancelled() || !db.run("PRAGMA synchronous=NORMAL"))
    {
        fault_ = fault_of(db, watched.watch);
        return false;
    }
    // Never a number used before, by any list: a cut save may have left rows under it, and the
    // largest goes to the end of every table.
    Transaction change(db, job_);
    {
        Query list(db, s_list, list_name(kind_));
        old_gen_ = list.row() ? list.number(0) : 0;
    }
    gen_ = meta(db, "gen").value_or(0) + 1;
    pages_ = used_pages(db);
    sorting_ = std::make_unique<Sorting>(scratch_of(store_.file_->path));
    if (kind_ == Kind::live)
        sorting_->placed.emplace(sorting_->scratch, key_before, kRowMemory);
    version_ = db.pragma(kOthersWrites);
    if (set_meta(db, "gen", gen_) && set_meta(db, "clean", 0) &&
        Query(db, s_add_list, list_name(kind_), store_.source_fp_).done() && change.commit())
        return begun_ = true;
    fault_ = fault_of(db, watched.watch);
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
            put_number(out, static_cast<std::int64_t>(row.alts.size()));
            for (const auto &alt : row.alts)
            {
                put_text(out, alt.url);
                put_text(out, alt.group);
            }
        });
    if (!ok)
        fault_ = fault_of(db, watched.watch);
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
        fault_ = fault_of(db, watched.watch);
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
        fault_ = fault_of(db, watched.watch);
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
        fault_ = fault_of(db, watched.watch);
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
        auto first_seen = static_cast<std::int64_t>(saved_);
        if (old_gen_ != 0)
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
        add.bind_blob(in.text());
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
    if (ok)
    {
        Transaction change(db, job_);
        // All it wrote is there if nobody else wrote: a second writer's prune would delete it.
        const bool alone = db.pragma(kOthersWrites) == version_;
        if (!alone)
            diag::event("source store: another writer in the file, save abandoned");
        ok = alone &&
             Query(db, s_flip, list_name(kind_), gen_, saved_, store_.source_fp_, rank_,
                   legacy_saved_, kKeysVersion)
                 .done() &&
             set_meta(db, std::string("pages:") + list_name(kind_), used_pages(db) - pages_) &&
             set_meta(db, "clean", !store_.doubtful_) && change.commit();
    }
    if (!ok)
    {
        fault_ = fault_of(db, watched.watch);
        return false;
    }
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
    const bool ui = jobs::on_ui_thread(); // no disk work there: the next open cleans up
    std::optional<jobs::DiskScope> disk;
    if (!ui)
        disk.emplace(jobs::Disk::bulk, "SourceStore::abandon");
    end();
    if (!taken_back(fault_))
        store_.doubtful_ = true;
    if (begun_ && !ui && !store_.doubtful_) // before begin() was done, the file is as it was
        mark_clean(*store_.connection_);
}

bool SourceStore::prune(jobs::Job &job)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::prune");
    if (role_ != Role::writer || writing_ || jobs::on_ui_thread())
        return false;
    const bool ok = prune_rows(job);
    // With no error it was let go; what fault_of() makes of that needs its watch.
    if (!ok && connection_->error != SQLITE_OK && !taken_back(fault_of(*connection_, {})))
        doubtful_ = true;
    if (!doubtful_)
        mark_clean(*connection_);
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
        if (Query list(db, s_list, list_name(kind)); list.row())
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
            if (std::ranges::find(gens, gen) != std::end(gens))
            {
                passed = gen;
                continue;
            }
            if (cut())
                return false;
            Transaction change(db, job);
            if (!drop(gen) || !change.commit())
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

bool SourceStore::save_details(jobs::Job &job, std::span<const Details> rows)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "SourceStore::save_details");
    if (role_ != Role::writer || writing_ || rows.size() > kBatchRows || jobs::on_ui_thread())
        return false;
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
    if (role_ != Role::writer || writing_ || rows.size() > kBatchRows || jobs::on_ui_thread())
        return false;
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
    return Query(db, s_flip, name, gen, saved, source_fp_, rows.size(), 0, kKeysVersion).done() &&
           change.commit();
}
} // namespace ptv
