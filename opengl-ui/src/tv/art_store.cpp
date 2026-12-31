// ProsperoTV - The art kept on disk: pictures, failures and winners in one per-profile file.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_store.hpp"
#include "tv/art_decode.hpp"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"

#include <sqlite3.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace ptv
{
namespace
{
constexpr int kApplicationId = 0x50545641;          // 'PTVA'
constexpr int kVersion = 2;                         // 1: the first draft's layout, replaced
constexpr int kAnyRole = 255;                       // compressed bytes serve every role
constexpr std::int64_t kLongestWait = 24 * 60 * 60; // the longest failure lifetime (3k)

// The numbers kept on disk: never renumbered.
static_assert(static_cast<int>(FetchClass::not_found) == 3 &&
              static_cast<int>(FetchClass::unsupported) == 4 &&
              static_cast<int>(FetchClass::too_large) == 5 &&
              static_cast<int>(FetchClass::decode_failed) == 7);
static_assert(static_cast<int>(ArtRole::poster) == 0 && static_cast<int>(ArtRole::still) == 1 &&
              static_cast<int>(ArtRole::still_header) == 2 &&
              static_cast<int>(ArtRole::backdrop) == 3 && static_cast<int>(ArtRole::logo) == 4);
static_assert(kApplicationId == 1347704385);

// Rows of 25 KB to 1 MiB: a rowid table, read with the blob API. role: kAnyRole for compressed
// bytes, else the role the pixels were made for. art_fail's rows are small.
constexpr const char kSchema[] =
    "PRAGMA auto_vacuum=INCREMENTAL;PRAGMA journal_mode=TRUNCATE;BEGIN;"
    "CREATE TABLE art(id INTEGER PRIMARY KEY,key TEXT NOT NULL,role INTEGER NOT NULL,"
    "kind INTEGER NOT NULL,size INTEGER NOT NULL,w INTEGER NOT NULL,h INTEGER NOT NULL,"
    "sw INTEGER NOT NULL,sh INTEGER NOT NULL,used INTEGER NOT NULL,bytes BLOB NOT NULL,"
    "UNIQUE(key,role));"
    "CREATE INDEX art_used ON art(used,size);"
    // No role: every persisted class is the address's own (its status, bytes or header caps),
    // never the box it was decoded for.
    "CREATE TABLE art_fail(key TEXT PRIMARY KEY,until INTEGER NOT NULL,count INTEGER NOT NULL,"
    "cls INTEGER NOT NULL,source INTEGER NOT NULL) WITHOUT ROWID;"
    "CREATE INDEX art_fail_until ON art_fail(until);"
    "CREATE INDEX art_fail_source ON art_fail(source);"
    "CREATE TABLE art_winner(grp TEXT NOT NULL,role INTEGER NOT NULL,url TEXT NOT NULL,"
    "chosen INTEGER NOT NULL,PRIMARY KEY(grp,role)) WITHOUT ROWID;"
    "PRAGMA application_id=1347704385;PRAGMA user_version=2;COMMIT;";

int exec(sqlite3 *db, const char *sql)
{
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}
// One integer row, or the error in `code`.
std::int64_t single(sqlite3 *db, const char *sql, int &code)
{
    sqlite3_stmt *row = nullptr;
    code = sqlite3_prepare_v2(db, sql, -1, &row, nullptr);
    std::int64_t value = 0;
    if (code == SQLITE_OK)
    {
        code = sqlite3_step(row);
        value = code == SQLITE_ROW ? sqlite3_column_int64(row, 0) : 0;
        code = code == SQLITE_ROW ? SQLITE_OK : code;
    }
    sqlite3_finalize(row);
    return value;
}
int primary(int code)
{
    return code & 0xff;
}
bool corrupt_code(int code)
{
    return primary(code) == SQLITE_CORRUPT || primary(code) == SQLITE_NOTADB;
}
std::int64_t now_s()
{
    return static_cast<std::int64_t>(platform::unix_time());
}
bool fits(ArtRole role, int width, int height, std::size_t size)
{
    const auto box = art_box(role);
    return width > 0 && height > 0 && width <= box.width && height <= box.height &&
           size == std::size_t(width) * std::size_t(height) * 4;
}
// Pixels as today's decode makes them from that source: a box changed by a later build is a
// miss, not a picture of the old size.
bool made_by_todays_box(ArtRole role, const ArtBlob &blob)
{
    const auto fit = fit_box(blob.source_width, blob.source_height, art_box(role));
    return fit.width == blob.width && fit.height == blob.height;
}
} // namespace

enum class ArtStore::Sql : std::uint8_t
{
    begin,
    commit,
    rollback,
    get,
    touch,
    old,
    insert,
    remove,
    oldest,
    freelist,
    fail_get,
    fail_remove,
    fail_exists,
    fail_put,
    fail_trim,
    fail_source,
    winner_get,
    winner_put,
    count,
};
namespace
{
constexpr const char *kSql[] = {
    "BEGIN IMMEDIATE",
    "COMMIT",
    "ROLLBACK",
    "SELECT id,kind,size,w,h,sw,sh,used FROM art WHERE key=?1 AND role IN(?2,255) "
    "ORDER BY role=255 LIMIT 1",
    "UPDATE art SET used=?1 WHERE id=?2",
    "SELECT id,size FROM art WHERE key=?1 AND role=?2",
    "INSERT OR REPLACE INTO art(key,role,kind,size,w,h,sw,sh,used,bytes) "
    "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)",
    "DELETE FROM art WHERE id=?1",
    "SELECT id,size FROM art ORDER BY used LIMIT 64",
    "PRAGMA freelist_count",
    "SELECT until,count,cls,source FROM art_fail WHERE key=?1",
    "DELETE FROM art_fail WHERE key=?1",
    "SELECT 1 FROM art_fail WHERE key=?1",
    "INSERT OR REPLACE INTO art_fail(key,until,count,cls,source) VALUES(?1,?2,?3,?4,?5)",
    "DELETE FROM art_fail WHERE key IN (SELECT key FROM art_fail ORDER BY until LIMIT ?1)",
    "DELETE FROM art_fail WHERE source=?1",
    "SELECT url FROM art_winner WHERE grp=?1 AND role=?2",
    "INSERT OR REPLACE INTO art_winner(grp,role,url,chosen) VALUES(?1,?2,?3,?4)",
};
} // namespace

// A cached statement, reset when done with.
class ArtStore::Query
{
  public:
    Query(sqlite3_stmt *statement, int code)
        : statement_(statement), code_(statement ? SQLITE_OK : code)
    {
    }
    ~Query()
    {
        if (statement_)
        {
            sqlite3_reset(statement_);
            sqlite3_clear_bindings(statement_);
        }
    }
    Query(const Query &) = delete;
    Query &operator=(const Query &) = delete;
    Query &text(int at, std::string_view value)
    {
        if (ok())
            code_ = sqlite3_bind_text(statement_, at, value.empty() ? "" : value.data(),
                                      static_cast<int>(value.size()), SQLITE_STATIC);
        return *this;
    }
    Query &integer(int at, std::int64_t value)
    {
        if (ok())
            code_ = sqlite3_bind_int64(statement_, at, value);
        return *this;
    }
    Query &blob(int at, const std::vector<std::uint8_t> &value)
    {
        if (ok())
            code_ = sqlite3_bind_blob(statement_, at, value.data(), static_cast<int>(value.size()),
                                      SQLITE_STATIC);
        return *this;
    }
    // SQLITE_ROW, SQLITE_DONE or the error.
    int step()
    {
        if (ok())
            code_ = sqlite3_step(statement_);
        return code_;
    }
    // A statement with no rows wanted: SQLITE_OK or the error.
    int run()
    {
        const int code = step();
        return code == SQLITE_DONE || code == SQLITE_ROW ? SQLITE_OK : code;
    }
    std::int64_t column(int at) const
    {
        return sqlite3_column_int64(statement_, at);
    }
    const char *column_text(int at) const
    {
        return reinterpret_cast<const char *>(sqlite3_column_text(statement_, at));
    }

  private:
    bool ok() const
    {
        return statement_ && (code_ == SQLITE_OK || code_ == SQLITE_ROW);
    }
    sqlite3_stmt *statement_;
    int code_;
};

ArtStore::ArtStore(std::string directory, Options options)
    : directory_(std::move(directory)), path_(directory_ + "/" + kFile), options_(options),
      cap_(options.cap_bytes)
{
}

ArtStore::~ArtStore()
{
    const std::lock_guard lock(mutex_);
    close_locked();
}

void ArtStore::close_locked()
{
    for (auto *statement : statements_)
        sqlite3_finalize(statement);
    statements_.clear();
    if (db_)
        sqlite3_close_v2(db_);
    db_ = nullptr;
    touched_.clear();
}

ArtStore::Query ArtStore::query(Sql sql)
{
    static_assert(std::size(kSql) == static_cast<std::size_t>(Sql::count));
    const auto at = static_cast<std::size_t>(sql);
    if (!db_)
        return {nullptr, SQLITE_MISUSE};
    if (statements_.empty())
        statements_.assign(static_cast<std::size_t>(Sql::count), nullptr);
    int code = SQLITE_OK;
    if (!statements_[at])
        code = sqlite3_prepare_v2(db_, kSql[at], -1, &statements_[at], nullptr);
    // A statement this build's schema should take: the file is not what it claims.
    if (code != SQLITE_OK && primary(code) == SQLITE_ERROR)
        code = SQLITE_CORRUPT;
    return {statements_[at], code == SQLITE_OK ? SQLITE_ERROR : code};
}

void ArtStore::memory_locked(const char *why)
{
    close_locked();
    if (state_.exchange(State::memory) != State::memory)
        diag::log("[art] the disk cache is off for this session: %s", why);
}

bool ArtStore::enter(std::unique_lock<std::mutex> &lock)
{
    if (jobs::on_ui_thread())
    {
        jobs::blocking(jobs::Block::disk_bulk, "art store on the UI thread");
        return false;
    }
    if (state_.load(std::memory_order_acquire) == State::memory)
        return false;
    lock = std::unique_lock(mutex_);
    if (state_.load(std::memory_order_acquire) == State::closed)
        open_locked();
    return state_.load(std::memory_order_acquire) == State::ready;
}

bool ArtStore::discard_locked()
{
    const std::string why = db_ ? sqlite3_errmsg(db_) : "no connection";
    close_locked();
    if (discarded_)
        return false;
    discarded_ = true;
    struct stat status
    {
    };
    const auto size = ::stat(path_.c_str(), &status) == 0 ? std::uint64_t(status.st_size) : 0;
    const bool gone = std::remove(path_.c_str()) == 0 || ::stat(path_.c_str(), &status) != 0;
    (void)std::remove((path_ + "-journal").c_str());
    diag::log("[art] the disk cache was damaged (%s): %llu bytes deleted", why.c_str(),
              static_cast<unsigned long long>(size));
    return gone;
}

void ArtStore::open_locked()
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store open");
    (void)std::remove((path_ + ".bad").c_str()); // left by an earlier build
    bool corrupt = false;
    if (!open_file_locked(corrupt) && !(corrupt && discard_locked() && open_file_locked(corrupt)))
    {
        memory_locked(corrupt ? "damaged" : "cannot be opened");
        return;
    }
    state_.store(State::ready, std::memory_order_release);
}

bool ArtStore::open_file_locked(bool &corrupt)
{
    close_locked();
    corrupt = false;
    int code = sqlite3_open_v2(path_.c_str(), &db_,
                               SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                               options_.vfs);
    if (code != SQLITE_OK)
        return false;
    sqlite3_extended_result_codes(db_, 1);
    (void)exec(db_, "PRAGMA trusted_schema=OFF");
    if (options_.max_pages != 0)
    {
        const auto pages = "PRAGMA max_page_count=" + std::to_string(options_.max_pages);
        (void)exec(db_, pages.c_str());
    }
    const auto application = single(db_, "PRAGMA application_id", code);
    const auto version = code == SQLITE_OK ? single(db_, "PRAGMA user_version", code) : 0;
    const auto tables =
        code == SQLITE_OK ? single(db_, "SELECT count(*) FROM sqlite_schema", code) : 0;
    if (code == SQLITE_OK && tables == 0)
        code = exec(db_, kSchema);
    else if (code == SQLITE_OK && (application != kApplicationId || version != kVersion))
    {
        corrupt = true; // not this build's: replaced like a damaged one
        return false;
    }
    if (code == SQLITE_OK)
        code = exec(db_, "PRAGMA journal_mode=TRUNCATE;PRAGMA synchronous=NORMAL;"
                         "PRAGMA cache_size=-1024");
    if (code == SQLITE_OK)
        page_size_ = static_cast<std::uint64_t>(single(db_, "PRAGMA page_size", code));
    if (code == SQLITE_OK)
    {
        // `used` set by a clock that was ahead: now, so it can age out.
        const auto now = std::to_string(now_s());
        const auto fix = "UPDATE art SET used=" + now + " WHERE used>" + now;
        if (const int fixed = exec(db_, fix.c_str()); corrupt_code(fixed))
            code = fixed;
    }
    if (code == SQLITE_OK)
        total_ =
            static_cast<std::uint64_t>(single(db_, "SELECT coalesce(sum(size),0) FROM art", code));
    if (code == SQLITE_OK)
        fail_rows_ = static_cast<std::uint64_t>(single(db_, "SELECT count(*) FROM art_fail", code));
    if (code != SQLITE_OK)
    {
        // SQLITE_ERROR: a statement this schema should take did not prepare.
        corrupt = corrupt_code(code) || primary(code) == SQLITE_ERROR;
        return false;
    }
    return true;
}

bool ArtStore::can_write_locked()
{
    if (paused_until_us_ != 0 && platform::monotonic_us() >= paused_until_us_)
    {
        paused_until_us_ = 0;
        writes_.store(true, std::memory_order_release);
    }
    return paused_until_us_ == 0 && db_ != nullptr;
}

void ArtStore::failed_locked(int code, bool writing)
{
    if (corrupt_code(code))
    {
        if (discard_locked())
            state_.store(State::closed, std::memory_order_release); // a new file next call
        else
            memory_locked("damaged again");
        return;
    }
    switch (primary(code))
    {
    case SQLITE_FULL:
    case SQLITE_IOERR:
    case SQLITE_CANTOPEN:
    case SQLITE_READONLY:
    case SQLITE_PERM:
        if (!writing)
            memory_locked(sqlite3_errstr(code));
        else
        {
            if (paused_until_us_ == 0)
                diag::log("[art] the disk cache stops writing for a while: %s",
                          sqlite3_errstr(code));
            paused_until_us_ = std::max<std::uint64_t>(1, platform::monotonic_us() + kWritePauseUs);
            writes_.store(false, std::memory_order_release);
        }
        return;
    default:
        return; // busy, interrupted or out of memory: this call only
    }
}

int ArtStore::flush_touched_locked()
{
    for (const auto &[id, at] : touched_)
        if (const int code = query(Sql::touch).integer(1, at).integer(2, id).run();
            code != SQLITE_OK)
            return code;
    touched_.clear();
    return SQLITE_OK;
}

int ArtStore::transaction_locked(const std::function<int()> &work)
{
    int code = query(Sql::begin).run();
    if (code != SQLITE_OK)
        return code;
    code = work();
    if (code == SQLITE_OK)
        code = query(Sql::commit).run();
    if (code != SQLITE_OK)
        (void)query(Sql::rollback).run(); // none left after some errors
    return code;
}

std::optional<ArtBlob> ArtStore::get(std::string_view key, ArtRole role, const jobs::Job &)
{
    std::unique_lock<std::mutex> lock;
    if (!enter(lock))
        return std::nullopt;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store get");
    ArtBlob blob;
    std::int64_t id = 0, size = 0, used = 0, kind = 0;
    int code;
    {
        auto row = query(Sql::get);
        code = row.text(1, key).integer(2, static_cast<int>(role)).step();
        if (code == SQLITE_ROW)
        {
            id = row.column(0);
            kind = row.column(1);
            size = row.column(2);
            blob.width = static_cast<int>(row.column(3));
            blob.height = static_cast<int>(row.column(4));
            blob.source_width = static_cast<int>(row.column(5));
            blob.source_height = static_cast<int>(row.column(6));
            used = row.column(7);
        }
    } // reset before anything may close the connection
    if (code != SQLITE_ROW)
    {
        if (code != SQLITE_DONE)
            failed_locked(code, false);
        return std::nullopt;
    }
    const bool valid =
        size > 0 && ((kind == 0 && std::uint64_t(size) <= kArtCompressedMax) ||
                     (kind == 1 && fits(role, blob.width, blob.height, std::size_t(size)) &&
                      made_by_todays_box(role, blob)));
    if (!valid)
    {
        if (can_write_locked() && query(Sql::remove).integer(1, id).run() == SQLITE_OK)
        {
            total_ -= std::min<std::uint64_t>(total_, static_cast<std::uint64_t>(size));
            std::erase_if(touched_, [id](const auto &touched) { return touched.first == id; });
        }
        return std::nullopt;
    }
    // Straight into the vector: one copy.
    sqlite3_blob *handle = nullptr;
    code = sqlite3_blob_open(db_, "main", "art", "bytes", id, 0, &handle);
    if (code == SQLITE_OK && sqlite3_blob_bytes(handle) == size)
    {
        blob.bytes.resize(std::size_t(size));
        code = sqlite3_blob_read(handle, blob.bytes.data(), static_cast<int>(size), 0);
    }
    else if (code == SQLITE_OK)
        code = SQLITE_CORRUPT;
    sqlite3_blob_close(handle);
    if (code != SQLITE_OK)
    {
        failed_locked(code, false);
        return std::nullopt;
    }
    blob.kind = kind == 0 ? ArtBlob::Kind::compressed : ArtBlob::Kind::rgba;
    // Used a day ago, or by a clock that was wrong: touched with the next write.
    const auto now = now_s();
    if ((now >= used + kUsedEvery || used > now) && touched_.size() < kTouchBatch &&
        std::none_of(touched_.begin(), touched_.end(),
                     [&](const auto &touched) { return touched.first == id; }))
        touched_.emplace_back(id, now);
    if (touched_.size() >= kTouchBatch && can_write_locked())
        if (code = transaction_locked([&] { return flush_touched_locked(); }); code != SQLITE_OK)
            failed_locked(code, true);
    return blob;
}

int ArtStore::evict_locked(std::uint64_t &running, std::uint64_t target, std::int64_t keep,
                           bool &evicted)
{
    while (running > target)
    {
        std::vector<std::pair<std::int64_t, std::uint64_t>> batch;
        {
            auto rows = query(Sql::oldest);
            int code;
            while ((code = rows.step()) == SQLITE_ROW)
                batch.emplace_back(rows.column(0), static_cast<std::uint64_t>(rows.column(1)));
            if (code != SQLITE_DONE)
                return code;
        }
        bool any = false;
        for (const auto &[id, size] : batch)
        {
            if (running <= target)
                break;
            if (id == keep)
                continue;
            if (const int code = query(Sql::remove).integer(1, id).run(); code != SQLITE_OK)
                return code;
            std::erase_if(touched_, [id](const auto &touched) { return touched.first == id; });
            running -= std::min(running, size);
            any = evicted = true;
        }
        if (!any)
        {
            running = 0; // nothing else left: the count was off
            break;
        }
    }
    return SQLITE_OK;
}

int ArtStore::put_locked(std::string_view key, ArtRole role, const ArtBlob &blob)
{
    const bool compressed = blob.kind == ArtBlob::Kind::compressed;
    const int stored_role = compressed ? kAnyRole : static_cast<int>(role);
    const auto size = static_cast<std::uint64_t>(blob.bytes.size());
    std::uint64_t running = total_;
    bool had_fail = false, evicted = false;
    const int code = transaction_locked(
        [&]
        {
            int step = flush_touched_locked();
            if (step != SQLITE_OK)
                return step;
            std::int64_t old_id = 0;
            {
                auto old = query(Sql::old);
                step = old.text(1, key).integer(2, stored_role).step();
                if (step == SQLITE_ROW)
                {
                    old_id = old.column(0);
                    running -= std::min(running, static_cast<std::uint64_t>(old.column(1)));
                }
                else if (step != SQLITE_DONE)
                    return step;
            }
            // Room first, so the new row takes the pages given back.
            const std::uint64_t cap = cap_.load(std::memory_order_relaxed);
            step = evict_locked(running, cap > size ? cap - size : 0, old_id, evicted);
            if (step != SQLITE_OK)
                return step;
            step = query(Sql::insert)
                       .text(1, key)
                       .integer(2, stored_role)
                       .integer(3, compressed ? 0 : 1)
                       .integer(4, static_cast<std::int64_t>(size))
                       .integer(5, compressed ? 0 : blob.width)
                       .integer(6, compressed ? 0 : blob.height)
                       .integer(7, compressed ? 0 : blob.source_width)
                       .integer(8, compressed ? 0 : blob.source_height)
                       .integer(9, now_s())
                       .blob(10, blob.bytes)
                       .run();
            if (step != SQLITE_OK)
                return step;
            step = query(Sql::fail_remove).text(1, key).run();
            had_fail = step == SQLITE_OK && sqlite3_changes(db_) != 0;
            return step;
        });
    if (code != SQLITE_OK)
        return code;
    total_ = running + size;
    if (had_fail && fail_rows_ != 0)
        --fail_rows_;
    return SQLITE_OK;
}

// A full drive: the least recently used quarter goes, and the cap with it for this session.
bool ArtStore::shrink_locked()
{
    if (!db_ || total_ == 0)
        return false;
    const auto target = total_ / 4 * 3;
    std::uint64_t running = total_;
    bool evicted = false;
    const int code = transaction_locked([&] { return evict_locked(running, target, 0, evicted); });
    if (code != SQLITE_OK || !evicted)
    {
        if (corrupt_code(code))
            failed_locked(code, true);
        return false;
    }
    total_ = running;
    cap_ = std::min(cap_.load(), std::max<std::uint64_t>(target, 1));
    diag::log("[art] the drive is full: the disk cache keeps %llu bytes from now on",
              static_cast<unsigned long long>(cap_.load()));
    return true;
}

void ArtStore::vacuum_locked()
{
    int code = SQLITE_OK;
    std::uint64_t free_pages = 0;
    {
        auto count = query(Sql::freelist);
        code = count.step();
        free_pages = code == SQLITE_ROW ? static_cast<std::uint64_t>(count.column(0)) : 0;
    }
    if (code != SQLITE_ROW || free_pages * page_size_ <= kVacuumBytes)
        return;
    // Bounded, so its journal stays small; a failure only waits for the next write.
    const auto step = "PRAGMA incremental_vacuum(" + std::to_string(kVacuumPages) + ")";
    code = exec(db_, step.c_str());
    if (corrupt_code(code))
        failed_locked(code, true);
}

void ArtStore::put(std::string_view key, ArtRole role, const ArtBlob &blob, const jobs::Job &)
{
    const auto size = blob.bytes.size();
    if (key.empty() || size == 0 ||
        (blob.kind == ArtBlob::Kind::compressed && size > kArtCompressedMax) ||
        (blob.kind == ArtBlob::Kind::rgba && !fits(role, blob.width, blob.height, size)))
        return;
    std::unique_lock<std::mutex> lock;
    if (!enter(lock) || !can_write_locked())
        return;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store put");
    int code = put_locked(key, role, blob);
    if (primary(code) == SQLITE_FULL && shrink_locked())
        code = put_locked(key, role, blob); // the put first, then the vacuum
    if (code != SQLITE_OK)
        failed_locked(code, true);
    else
        vacuum_locked();
}

std::optional<ArtFail> ArtStore::failed(std::string_view key, const jobs::Job &)
{
    std::unique_lock<std::mutex> lock;
    if (!enter(lock))
        return std::nullopt;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store failed");
    ArtFail fail;
    std::int64_t until = 0, cls = 0;
    int code;
    {
        auto row = query(Sql::fail_get);
        code = row.text(1, key).step();
        if (code == SQLITE_ROW)
        {
            until = row.column(0);
            fail.count = static_cast<unsigned>(row.column(1));
            cls = row.column(2);
            fail.source = static_cast<std::uint64_t>(row.column(3));
        }
    }
    if (code != SQLITE_ROW)
    {
        if (code != SQLITE_DONE)
            failed_locked(code, false);
        return std::nullopt;
    }
    fail.cls = cls >= 0 && cls <= static_cast<std::int64_t>(FetchClass::decode_failed)
                   ? static_cast<FetchClass>(cls)
                   : FetchClass::ok;
    fail.until = static_cast<std::uint64_t>(std::max<std::int64_t>(until, 0));
    // Expired, or set by a clock that was ahead: deleted as it is read.
    const auto now = now_s();
    if (NegativeCache::persists(fail.cls) && until > now && until <= now + kLongestWait)
        return fail;
    if (can_write_locked())
    {
        code = query(Sql::fail_remove).text(1, key).run();
        if (code != SQLITE_OK)
            failed_locked(code, true);
        else if (sqlite3_changes(db_) != 0 && fail_rows_ != 0)
            --fail_rows_;
    }
    return std::nullopt;
}

void ArtStore::fail_many(std::span<const ArtFailure> fails, const jobs::Job &)
{
    // transient and refused live in memory only.
    if (std::none_of(fails.begin(), fails.end(), [](const ArtFailure &one)
                     { return !one.key.empty() && NegativeCache::persists(one.fail.cls); }))
        return;
    std::unique_lock<std::mutex> lock;
    if (!enter(lock) || !can_write_locked())
        return;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store fail");
    std::uint64_t rows = fail_rows_;
    const int code = transaction_locked(
        [&]
        {
            int step = flush_touched_locked();
            for (const auto &[key, fail] : fails)
            {
                if (step != SQLITE_OK)
                    return step;
                if (key.empty() || !NegativeCache::persists(fail.cls))
                    continue;
                {
                    auto old = query(Sql::fail_exists);
                    step = old.text(1, key).step();
                    if (step != SQLITE_ROW && step != SQLITE_DONE)
                        return step;
                    rows += step == SQLITE_DONE ? 1 : 0;
                }
                step = query(Sql::fail_put)
                           .text(1, key)
                           .integer(2, static_cast<std::int64_t>(fail.until))
                           .integer(3, fail.count)
                           .integer(4, static_cast<int>(fail.cls))
                           .integer(5, static_cast<std::int64_t>(fail.source))
                           .run();
            }
            while (step == SQLITE_OK && rows > options_.fail_cap)
            {
                step = query(Sql::fail_trim).integer(1, options_.fail_trim).run();
                const auto trimmed = static_cast<std::uint64_t>(sqlite3_changes(db_));
                if (trimmed == 0)
                    break;
                rows -= std::min(rows, trimmed);
            }
            return step;
        });
    if (code != SQLITE_OK)
    {
        failed_locked(code, true);
        return;
    }
    fail_rows_ = rows;
}

void ArtStore::clear_source(std::uint64_t source, const jobs::Job &)
{
    if (source == 0)
        return; // no source: never "all"
    std::unique_lock<std::mutex> lock;
    if (!enter(lock) || !can_write_locked())
        return;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store clear source");
    const int code = query(Sql::fail_source).integer(1, static_cast<std::int64_t>(source)).run();
    if (code != SQLITE_OK)
    {
        failed_locked(code, true);
        return;
    }
    fail_rows_ -= std::min(fail_rows_, static_cast<std::uint64_t>(sqlite3_changes(db_)));
}

std::optional<std::string> ArtStore::winner(std::string_view grp, ArtRole role, const jobs::Job &)
{
    std::unique_lock<std::mutex> lock;
    if (!enter(lock))
        return std::nullopt;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store winner");
    std::optional<std::string> url;
    int code;
    {
        auto row = query(Sql::winner_get);
        code = row.text(1, grp).integer(2, static_cast<int>(role)).step();
        if (code == SQLITE_ROW)
        {
            const auto *text = row.column_text(0);
            url = std::string(text ? text : "");
        }
    }
    if (code != SQLITE_ROW && code != SQLITE_DONE)
        failed_locked(code, false);
    return url;
}

void ArtStore::set_winner(std::string_view grp, ArtRole role, std::string_view url,
                          const jobs::Job &)
{
    std::unique_lock<std::mutex> lock;
    if (!enter(lock) || !can_write_locked())
        return;
    const jobs::DiskScope disk(jobs::Disk::bulk, "art store set winner");
    const int code = query(Sql::winner_put)
                         .text(1, grp)
                         .integer(2, static_cast<int>(role))
                         .text(3, url)
                         .integer(4, now_s())
                         .run();
    if (code != SQLITE_OK)
        failed_locked(code, true);
}
} // namespace ptv
