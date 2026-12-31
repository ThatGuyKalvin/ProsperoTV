// ProsperoTV - The groups file: which films and series are versions of one title, across sources.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/group_store.hpp"

#include <sqlite3.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <utility>

namespace ptv
{
namespace
{
using groups::Member;
using groups::Read;

constexpr sqlite3_int64 kMagic = 0x50545647; // application_id, "PTVG"
constexpr int kLayout = 1;                   // user_version

// skey leads the key so that a page's lookup is one probe a title; gen beside it lets two
// generations of one title stand side by side until the flip.
constexpr const char kSchema[] =
    "CREATE TABLE IF NOT EXISTS member(skey TEXT NOT NULL, kind INTEGER, grp TEXT NOT NULL,"
    " head TEXT NOT NULL, gen INTEGER NOT NULL, PRIMARY KEY(skey, gen)) WITHOUT ROWID;"
    "CREATE INDEX IF NOT EXISTS member_grp ON member(gen, grp);"
    "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value) WITHOUT ROWID;";

enum Sql : unsigned
{
    s_begin,
    s_commit,
    s_rollback,
    s_meta,
    s_set_meta,
    s_member,
    s_group,
    s_put,
    s_head,
    s_below,
    s_above,
    s_delete,
    s_rows,
    s_count,
};
constexpr std::array<const char *, s_count> kSql = {
    "BEGIN IMMEDIATE",
    "COMMIT",
    "ROLLBACK",
    "SELECT value FROM meta WHERE key=?1",
    "INSERT OR REPLACE INTO meta(key, value) VALUES(?1, ?2)",
    "SELECT skey, kind, grp, head FROM member WHERE skey=?1 AND gen=?2",
    "SELECT skey, kind, grp, head FROM member WHERE gen=?1 AND grp=?2 ORDER BY skey",
    "INSERT OR REPLACE INTO member(skey, kind, grp, head, gen) VALUES(?1, ?2, ?3, ?4, ?5)",
    "UPDATE member SET head=?3 WHERE skey=?1 AND gen=?2",
    "SELECT gen FROM member WHERE gen<?1 ORDER BY gen LIMIT 1",
    "SELECT gen FROM member WHERE gen>?1 ORDER BY gen LIMIT 1",
    "DELETE FROM member WHERE gen=?1 AND skey IN"
    " (SELECT skey FROM member WHERE gen=?1 LIMIT 2000)",
    "SELECT count(*) FROM member",
};

Read read_of(int result)
{
    switch (result & 0xff)
    {
    case SQLITE_OK:
    case SQLITE_ROW:
    case SQLITE_DONE:
        return Read::ok;
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
        return Read::busy;
    case SQLITE_INTERRUPT:
        return Read::cancelled;
    default:
        return Read::failed;
    }
}
} // namespace

struct GroupStore::Db
{
    jobs::Job &job;
    iptv::StoreWatch watch;
    sqlite3 *db = nullptr;
    std::array<sqlite3_stmt *, s_count> statements{};
    int error = SQLITE_OK; // the first since it was cleared

    Db(jobs::Job &job, int busy_ms) : job(job), watch{&job.store(), busy_ms}
    {
    }
    ~Db()
    {
        close();
    }
    Db(const Db &) = delete;
    Db &operator=(const Db &) = delete;
    void close()
    {
        for (auto &statement : statements)
            sqlite3_finalize(std::exchange(statement, nullptr));
        sqlite3_close(std::exchange(db, nullptr));
    }
    bool open(const std::string &path, int flags)
    {
        if (sqlite3_open_v2(path.c_str(), &db, flags | SQLITE_OPEN_NOMUTEX, nullptr) != SQLITE_OK)
        {
            close();
            return false;
        }
        watch.attach(db);
        return true;
    }
    void note(int result)
    {
        if (error == SQLITE_OK && result != SQLITE_OK && result != SQLITE_ROW &&
            result != SQLITE_DONE)
            error = result;
    }
    bool stopped() const
    {
        return watch.cancelled();
    }
    Read state() const
    {
        return job.cancelled() && error != SQLITE_OK ? Read::cancelled : read_of(error);
    }
    bool run(const char *sql)
    {
        const int result = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
        note(result);
        return result == SQLITE_OK;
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
};

namespace
{
using Db = GroupStore::Db;

// A statement in use: bound in order, reset at the end. Bound texts must outlive it.
class Query
{
  public:
    template <class... Values> Query(Db &db, Sql sql, const Values &...values) : db_(db)
    {
        auto *&statement = db.statements[sql];
        if (statement == nullptr)
            db.note(sqlite3_prepare_v3(db.db, kSql[sql], -1, SQLITE_PREPARE_PERSISTENT,
                                       &statement, nullptr));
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
    bool row()
    {
        if (statement_ == nullptr || db_.error != SQLITE_OK)
            return false;
        const int result = sqlite3_step(statement_);
        db_.note(result);
        return result == SQLITE_ROW;
    }
    bool done()
    {
        while (row())
        {
        }
        return db_.error == SQLITE_OK;
    }
    std::int64_t number(int column) const
    {
        return sqlite3_column_int64(statement_, column);
    }
    std::string text(int column) const
    {
        const auto *text = sqlite3_column_text(statement_, column);
        return text ? std::string(reinterpret_cast<const char *>(text),
                                  static_cast<std::size_t>(sqlite3_column_bytes(statement_, column)))
                    : std::string();
    }
    Member member() const
    {
        return {text(0), static_cast<int>(number(1)), text(2), text(3)};
    }

  private:
    void bind(std::int64_t value)
    {
        if (statement_)
            db_.note(sqlite3_bind_int64(statement_, ++at_, value));
    }
    void bind(int value)
    {
        bind(static_cast<std::int64_t>(value));
    }
    void bind(std::string_view value)
    {
        if (statement_)
            db_.note(sqlite3_bind_text(statement_, ++at_, value.data(),
                                       static_cast<int>(value.size()), SQLITE_STATIC));
    }
    void bind(const std::string &value)
    {
        bind(std::string_view(value));
    }
    void bind(const char *value)
    {
        bind(std::string_view(value));
    }
    Db &db_;
    sqlite3_stmt *statement_ = nullptr;
    int at_ = 0;
};

bool step(Db &db, Sql sql)
{
    Query query(db, sql);
    return query.done();
}
std::string meta(Db &db, const char *key)
{
    Query query(db, s_meta, key);
    return query.row() ? query.text(0) : std::string();
}
bool set_meta(Db &db, const char *key, std::string_view value)
{
    Query query(db, s_set_meta, key, value);
    return query.done();
}
std::int64_t number_of(const std::string &text)
{
    std::int64_t value = 0;
    for (const char c : text)
    {
        if (c < '0' || c > '9')
            return 0;
        value = value * 10 + (c - '0');
    }
    return value;
}

// Ours, of this layout, and not left in the middle of a write: that one may be torn, as its
// chunks are not synced, so it is made again.
bool usable(Db &db)
{
    return db.pragma("PRAGMA application_id") == kMagic &&
           db.pragma("PRAGMA user_version") == kLayout && meta(db, "clean") == "1" &&
           db.error == SQLITE_OK;
}
// Chunks are written unsynced between two synced marks: the rows of a generation nobody reads
// need no sync of their own, and a sync a chunk costs most of the time a build takes.
// A mark is made even after a cancel, which the watch would end at once.
bool mark(Db &db, bool clean, std::string_view gen = {}, std::string_view sources = {})
{
    sqlite3_progress_handler(db.db, 0, nullptr, nullptr);
    sqlite3_busy_timeout(db.db, 2000);
    const bool ok = db.run("PRAGMA synchronous=FULL") && step(db, s_begin) &&
                    (gen.empty() || (set_meta(db, "gen", gen) && set_meta(db, "sources", sources))) &&
                    set_meta(db, "clean", clean ? "1" : "0") && step(db, s_commit);
    if (!ok)
        sqlite3_exec(db.db, "ROLLBACK", nullptr, nullptr, nullptr);
    if (ok && !clean)
        db.run("PRAGMA synchronous=OFF");
    db.watch.attach(db.db);
    return ok;
}
bool make(Db &db)
{
    return db.run("PRAGMA journal_mode=DELETE") && db.run("PRAGMA page_size=4096") &&
           db.run("BEGIN IMMEDIATE") && db.run(kSchema) &&
           db.run("PRAGMA application_id=0x50545647") && db.run("PRAGMA user_version=1") &&
           set_meta(db, "gen", "0") && set_meta(db, "clean", "1") && db.run("COMMIT");
}
void remove_file(const std::string &path)
{
    ::unlink(path.c_str());
    ::unlink((path + "-journal").c_str());
}
} // namespace

std::unique_ptr<GroupStore> GroupStore::open(const std::string &path, Role role, jobs::Job &job)
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "GroupStore::open");
    if (jobs::on_ui_thread() || path.empty())
        return nullptr;
    const bool writer = role == Role::writer;
    auto db = std::make_unique<Db>(job, writer ? 2000 : 0);
    if (!writer)
    {
        if (::access(path.c_str(), F_OK) != 0 || !db->open(path, SQLITE_OPEN_READONLY))
            return nullptr;
        if (db->pragma("PRAGMA application_id") != kMagic ||
            db->pragma("PRAGMA user_version") != kLayout)
            return nullptr;
        return std::unique_ptr<GroupStore>(new GroupStore(std::move(db), role));
    }
    if (!db->open(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE))
        return nullptr;
    const bool empty = db->pragma("PRAGMA application_id") == 0 &&
                       db->pragma("PRAGMA user_version") == 0 &&
                       db->pragma("SELECT count(*) FROM sqlite_master") == 0;
    if (!empty && !usable(*db))
    {
        if (read_of(db->error) == Read::busy || job.cancelled())
            return nullptr;
        db->close();
        db->error = SQLITE_OK;
        remove_file(path);
        if (!db->open(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE))
            return nullptr;
    }
    if (db->pragma("PRAGMA application_id") != kMagic && !make(*db))
        return nullptr;
    db->run("PRAGMA synchronous=FULL");
    if (db->error != SQLITE_OK)
        return nullptr;
    return std::unique_ptr<GroupStore>(new GroupStore(std::move(db), role));
}

GroupStore::GroupStore(std::unique_ptr<Db> db, Role role) : db_(std::move(db)), role_(role)
{
}
GroupStore::~GroupStore() = default;

groups::Info GroupStore::info() const
{
    groups::Info info;
    if (jobs::on_ui_thread())
        return info;
    db_->error = SQLITE_OK;
    info.gen = number_of(meta(*db_, "gen"));
    info.sources = meta(*db_, "sources");
    info.state = db_->state();
    return info;
}

groups::Rows<Member> GroupStore::members(std::int64_t gen,
                                         std::span<const std::string_view> skeys) const
{
    groups::Rows<Member> result;
    if (jobs::on_ui_thread())
        return result;
    db_->error = SQLITE_OK;
    // One read transaction, so every row is of one moment.
    const bool own = sqlite3_get_autocommit(db_->db) != 0;
    if (own)
        db_->run("BEGIN");
    for (const auto skey : skeys)
    {
        Query query(*db_, s_member, skey, gen);
        if (query.row())
            result.rows.push_back(query.member());
        if (db_->error != SQLITE_OK)
            break;
    }
    if (own)
        sqlite3_exec(db_->db, "COMMIT", nullptr, nullptr, nullptr);
    std::sort(result.rows.begin(), result.rows.end(),
              [](const Member &a, const Member &b) { return a.skey < b.skey; });
    result.state = db_->state();
    if (result.state != Read::ok)
        result.rows.clear();
    return result;
}

groups::Rows<Member> GroupStore::group(std::int64_t gen, std::string_view grp) const
{
    groups::Rows<Member> result;
    if (jobs::on_ui_thread())
        return result;
    db_->error = SQLITE_OK;
    {
        Query query(*db_, s_group, gen, grp);
        while (query.row())
            result.rows.push_back(query.member());
    }
    result.state = db_->state();
    if (result.state != Read::ok)
        result.rows.clear();
    return result;
}

std::int64_t GroupStore::rows() const
{
    db_->error = SQLITE_OK;
    Query query(*db_, s_rows);
    return query.row() ? query.number(0) : -1;
}

// Deletes the rows of one generation other than `keep`, one transaction of up to kChunkRows.
bool GroupStore::clear_other(std::int64_t keep, bool *left)
{
    if (db_->stopped())
        return false;
    *left = false;
    std::int64_t gen = 0;
    for (const auto sql : {s_below, s_above})
    {
        Query query(*db_, sql, keep);
        if (query.row())
        {
            gen = query.number(0);
            *left = true;
            break;
        }
    }
    if (db_->error != SQLITE_OK || !*left)
        return db_->error == SQLITE_OK;
    if (!step(*db_, s_begin))
        return false;
    Query query(*db_, s_delete, gen);
    if (!query.done() || !step(*db_, s_commit))
    {
        sqlite3_exec(db_->db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}

bool GroupStore::prune()
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "GroupStore::prune");
    if (role_ != Role::writer || building_ || jobs::on_ui_thread())
        return false;
    db_->error = SQLITE_OK;
    const auto keep = number_of(meta(*db_, "gen"));
    bool left = false;
    for (const auto sql : {s_below, s_above})
    {
        Query query(*db_, sql, keep);
        left = left || query.row();
    }
    if (db_->error != SQLITE_OK || !left)
        return db_->error == SQLITE_OK;
    if (!mark(*db_, false))
        return false;
    bool ok = true;
    while (ok && left)
        ok = clear_other(keep, &left);
    db_->error = SQLITE_OK;
    return mark(*db_, true) && ok;
}

std::unique_ptr<GroupStore::Build> GroupStore::build()
{
    const jobs::DiskScope disk(jobs::Disk::bulk, "GroupStore::build");
    if (role_ != Role::writer || building_ || jobs::on_ui_thread())
        return nullptr;
    db_->error = SQLITE_OK;
    const auto gen = number_of(meta(*db_, "gen"));
    if (db_->error != SQLITE_OK || !prune())
        return nullptr;
    if (!mark(*db_, false))
        return nullptr;
    building_ = true;
    return std::unique_ptr<Build>(new Build(*this, gen + 1));
}

GroupStore::Build::~Build()
{
    auto &db = *store_.db_;
    if (open_)
        sqlite3_exec(db.db, "ROLLBACK", nullptr, nullptr, nullptr);
    if (!ended_) // the chunks it committed are synced with the mark, and pruned later
    {
        db.error = SQLITE_OK;
        mark(db, true);
    }
    store_.building_ = false;
}

// A transaction to write one more row in, of at most kChunkRows.
bool GroupStore::Build::room()
{
    auto &db = *store_.db_;
    if (ended_ || db.error != SQLITE_OK)
        return false;
    if (open_ && in_chunk_ >= kChunkRows)
    {
        open_ = false;
        if (!step(db, s_commit))
            return false;
    }
    if (!open_)
    {
        if (db.stopped() || !step(db, s_begin))
            return false;
        open_ = true;
        in_chunk_ = 0;
    }
    ++in_chunk_;
    return true;
}

bool GroupStore::Build::put(const Member &member)
{
    if (!room())
        return false;
    Query query(*store_.db_, s_put, member.skey, member.kind, member.grp, member.head, gen_);
    if (!query.done())
        return false;
    ++written_;
    return true;
}

bool GroupStore::Build::find(std::string_view skey, std::optional<Member> *out)
{
    out->reset();
    if (ended_)
        return false;
    Query query(*store_.db_, s_member, skey, gen_);
    if (query.row())
        *out = query.member();
    return store_.db_->error == SQLITE_OK;
}

bool GroupStore::Build::group(std::string_view grp, std::vector<Member> *out)
{
    out->clear();
    if (ended_)
        return false;
    Query query(*store_.db_, s_group, gen_, grp);
    while (query.row())
        out->push_back(query.member());
    return store_.db_->error == SQLITE_OK;
}

bool GroupStore::Build::set_head(std::string_view skey, std::string_view head)
{
    if (!room())
        return false;
    Query query(*store_.db_, s_head, skey, gen_, head);
    return query.done();
}

bool GroupStore::Build::flip(std::string_view sources)
{
    auto &db = *store_.db_;
    if (ended_ || db.error != SQLITE_OK)
        return false;
    if (open_)
    {
        open_ = false;
        if (!step(db, s_commit))
            return false;
    }
    ended_ = mark(db, true, std::to_string(gen_), sources);
    return ended_;
}
} // namespace ptv
