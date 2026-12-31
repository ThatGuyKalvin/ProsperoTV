// ProsperoTV - The art kept on disk: hits, the cap, failures, damage and threads.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_store.hpp"
#include "tv/art_service.hpp"
#include "tv/backup.hpp"
#include "tv/settings.hpp"
#include "tv/workers.hpp"
#include "host_platform.hpp"
#include "ui_thread_check.hpp"

#include <gtest/gtest.h>
#include <png.h>
#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace
{
using ptv::ArtBlob;
using ptv::ArtFail;
using ptv::ArtPriority;
using ptv::ArtRole;
using ptv::FetchClass;
using Kind = ptv::ArtState::Kind;

constexpr std::uint64_t kNow = 1'000'000;

std::vector<std::uint8_t> png_picture(unsigned width, unsigned height, bool noise = false)
{
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4, 200);
    if (noise)
    {
        std::mt19937 random(7);
        for (auto &value : pixels)
            value = static_cast<std::uint8_t>(random());
        for (std::size_t i = 3; i < pixels.size(); i += 4)
            pixels[i] = 255;
    }
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = width;
    png.height = height;
    png.format = PNG_FORMAT_RGBA;
    png_alloc_size_t size = 0;
    EXPECT_NE(png_image_write_to_memory(&png, nullptr, &size, 0, pixels.data(), 0, nullptr), 0);
    std::vector<std::uint8_t> bytes(size);
    EXPECT_NE(png_image_write_to_memory(&png, bytes.data(), &size, 0, pixels.data(), 0, nullptr),
              0);
    bytes.resize(size);
    png_image_free(&png);
    return bytes;
}

// What an art job is to the store: a worker thread with a job.
struct Probe final : ptv::jobs::Job
{
    Probe() : Job(ptv::jobs::JobClass::art)
    {
    }
    void run() override
    {
    }
};
void in_job(const std::function<void(const ptv::jobs::Job &)> &work)
{
    std::thread thread(
        [&]
        {
            const Probe job;
            work(job);
        });
    thread.join();
}

ArtBlob compressed(std::size_t size, std::uint8_t fill = 1)
{
    return {ArtBlob::Kind::compressed, std::vector<std::uint8_t>(size, fill)};
}

std::int64_t query(const std::string &path, const std::string &sql)
{
    sqlite3 *db = nullptr;
    std::int64_t value = -1;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK)
    {
        sqlite3_stmt *row = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &row, nullptr) == SQLITE_OK &&
            sqlite3_step(row) == SQLITE_ROW)
            value = sqlite3_column_int64(row, 0);
        sqlite3_finalize(row);
    }
    sqlite3_close(db);
    return value;
}
void execute(const std::string &path, const char *sql)
{
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    EXPECT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(db);
}
std::string read(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// Until `done`, for at most 10 s (as the other suites poll their workers).
bool poll_until(const std::function<bool()> &done)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < until)
    {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// A file system that fails reads or writes on demand: "art-faults", over the default one.
struct Faults
{
    std::atomic<int> read{SQLITE_OK}, write{SQLITE_OK};
    std::atomic<unsigned> truncated{0};
    std::atomic<bool> truncate_main{false}; // a vacuum's: the database file, by 4 MiB or more
};
Faults g_faults;
sqlite3_vfs *g_real = nullptr;
struct FaultFile
{
    sqlite3_file base;
    bool main;
    sqlite3_file *real() const
    {
        return reinterpret_cast<sqlite3_file *>(const_cast<FaultFile *>(this) + 1);
    }
};
sqlite3_file *real(sqlite3_file *file)
{
    return reinterpret_cast<FaultFile *>(file)->real();
}
int fault_close(sqlite3_file *file)
{
    return real(file)->pMethods->xClose(real(file));
}
int fault_read(sqlite3_file *file, void *data, int amount, sqlite3_int64 offset)
{
    if (const int code = g_faults.read.load(); code != SQLITE_OK)
        return code;
    return real(file)->pMethods->xRead(real(file), data, amount, offset);
}
int fault_write(sqlite3_file *file, const void *data, int amount, sqlite3_int64 offset)
{
    if (const int code = g_faults.write.load(); code != SQLITE_OK)
        return code;
    return real(file)->pMethods->xWrite(real(file), data, amount, offset);
}
int fault_truncate(sqlite3_file *file, sqlite3_int64 size)
{
    // A vacuum's cut, not a rolled-back put's (at most 1 MiB).
    sqlite3_int64 now = 0;
    if (reinterpret_cast<FaultFile *>(file)->main && g_faults.truncate_main.load() &&
        real(file)->pMethods->xFileSize(real(file), &now) == SQLITE_OK &&
        now - size >= 4 * 1024 * 1024)
    {
        ++g_faults.truncated;
        return SQLITE_IOERR_TRUNCATE;
    }
    return real(file)->pMethods->xTruncate(real(file), size);
}
int fault_sync(sqlite3_file *file, int flags)
{
    return real(file)->pMethods->xSync(real(file), flags);
}
int fault_size(sqlite3_file *file, sqlite3_int64 *size)
{
    return real(file)->pMethods->xFileSize(real(file), size);
}
int fault_lock(sqlite3_file *file, int level)
{
    return real(file)->pMethods->xLock(real(file), level);
}
int fault_unlock(sqlite3_file *file, int level)
{
    return real(file)->pMethods->xUnlock(real(file), level);
}
int fault_reserved(sqlite3_file *file, int *out)
{
    return real(file)->pMethods->xCheckReservedLock(real(file), out);
}
int fault_control(sqlite3_file *file, int op, void *argument)
{
    return real(file)->pMethods->xFileControl(real(file), op, argument);
}
int fault_sector(sqlite3_file *file)
{
    return real(file)->pMethods->xSectorSize(real(file));
}
int fault_device(sqlite3_file *file)
{
    return real(file)->pMethods->xDeviceCharacteristics(real(file));
}
const sqlite3_io_methods kFaultMethods = {1,
                                          fault_close,
                                          fault_read,
                                          fault_write,
                                          fault_truncate,
                                          fault_sync,
                                          fault_size,
                                          fault_lock,
                                          fault_unlock,
                                          fault_reserved,
                                          fault_control,
                                          fault_sector,
                                          fault_device,
                                          nullptr,
                                          nullptr,
                                          nullptr,
                                          nullptr,
                                          nullptr,
                                          nullptr};
int fault_open(sqlite3_vfs *, const char *name, sqlite3_file *file, int flags, int *out)
{
    auto *fault = reinterpret_cast<FaultFile *>(file);
    fault->base.pMethods = nullptr;
    fault->main = (flags & SQLITE_OPEN_MAIN_DB) != 0;
    const int code = g_real->xOpen(g_real, name, fault->real(), flags, out);
    if (code == SQLITE_OK && fault->real()->pMethods)
        fault->base.pMethods = &kFaultMethods;
    return code;
}
const char *fault_vfs()
{
    static sqlite3_vfs vfs = []
    {
        g_real = sqlite3_vfs_find(nullptr);
        sqlite3_vfs copy = *g_real;
        copy.iVersion = std::min(copy.iVersion, 2);
        copy.szOsFile = static_cast<int>(sizeof(FaultFile)) + g_real->szOsFile;
        copy.zName = "art-faults";
        copy.xOpen = fault_open;
        return copy;
    }();
    static const bool registered = sqlite3_vfs_register(&vfs, 0) == SQLITE_OK;
    return registered ? vfs.zName : nullptr;
}

// The test's thread is the UI thread: the store refuses it, so the store is reached from jobs.
class ArtStore : public UiThreadChecked
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-art-store-XXXXXX";
        dir_ = mkdtemp(pattern);
        host::set_network(true, "", 0);
        host::set_unix_time(kNow);
        jobs_ = std::make_unique<ptv::jobs::Scheduler>(nullptr);
    }
    void TearDown() override
    {
        host::release_workers();
        for (const auto hold : holds_)
            host::release(hold);
        EXPECT_TRUE(idle());
        {
            const ptv::jobs::AllowBlocking teardown("ArtStore test");
            jobs_.reset();
        }
        g_faults.read = SQLITE_OK;
        g_faults.write = SQLITE_OK;
        g_faults.truncate_main = false;
        g_faults.truncated = 0;
        host::set_monotonic_us(0);
        host::reset();
        std::filesystem::remove_all(dir_);
    }
    std::string path() const
    {
        return dir_ + "/" + ptv::ArtStore::kFile;
    }
    std::string serve(const std::string &name, unsigned width = 8, unsigned height = 8,
                      bool noise = false)
    {
        return serve_at("https://art.example.test/" + name + ".png", name, width, height, noise);
    }
    std::string serve_at(const std::string &url, const std::string &name, unsigned width = 8,
                         unsigned height = 8, bool noise = false)
    {
        const auto bytes = png_picture(width, height, noise);
        const auto file = dir_ + "/" + name;
        std::ofstream(file, std::ios::binary)
            .write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        host::set_network_response(url, file);
        return url;
    }
    void resume(ptv::ArtService &art)
    {
        art.resume([this](const ptv::ImagePixels &) { return ++texture_; }, [](std::uint32_t) {},
                   jobs_.get());
    }
    bool idle() const
    {
        return poll_until([&] { return jobs_->alive() == 0; });
    }
    static bool frames(ptv::ArtService &art, const std::vector<ptv::ArtWant> &wants,
                       const std::function<bool()> &done)
    {
        return poll_until(
            [&]
            {
                art.want_each(wants);
                return done();
            });
    }
    static bool shown(const ptv::ArtService &art, const ptv::ArtWant &want)
    {
        return art.find(want.url, want.role).id != 0;
    }
    static long requests_of(const std::string &url)
    {
        const auto urls = host::art_connections().urls;
        return std::count(urls.begin(), urls.end(), url);
    }
    // One session: a service over a store of this folder, through each phase's wants until it
    // is done; then both go.
    struct Phase
    {
        std::vector<ptv::ArtWant> wants;
        std::function<bool(const ptv::ArtService &)> done;
    };
    bool session(const std::vector<Phase> &phases)
    {
        bool ok = true;
        {
            ptv::ArtService art;
            art.set_port(std::make_shared<ptv::ArtStore>(dir_));
            resume(art);
            for (const auto &phase : phases)
                ok = ok && frames(art, phase.wants, [&] { return phase.done(art); });
            art.suspend();
        }
        return idle() && ok;
    }
    bool session(const std::vector<ptv::ArtWant> &wants,
                 const std::function<bool(const ptv::ArtService &)> &done)
    {
        return session(std::vector<Phase>{{wants, done}});
    }

    std::unique_ptr<ptv::jobs::Scheduler> jobs_;
    std::string dir_;
    std::vector<unsigned> holds_;
    std::uint32_t texture_ = 0;
};

ptv::ArtWant visible(const std::string &url, ArtRole role = ArtRole::logo)
{
    return {url, role, ArtPriority::visible};
}

TEST_F(ArtStore, HitWithNoNetwork)
{
    const auto url = serve("hit");
    const auto want = visible(url);
    ASSERT_TRUE(session({want}, [&](const ptv::ArtService &art) { return shown(art, want); }));
    EXPECT_EQ(requests_of(url), 1);
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            const auto blob = store.get(url, ArtRole::logo, job);
            ASSERT_TRUE(blob);
            EXPECT_EQ(blob->kind, ArtBlob::Kind::compressed);
            EXPECT_TRUE(store.get(url, ArtRole::poster, job)); // compressed bytes serve any role
        });
    host::set_network(false, "", 0);
    ASSERT_TRUE(session({want}, [&](const ptv::ArtService &art) { return shown(art, want); }));
    EXPECT_EQ(requests_of(url), 1);
}

TEST_F(ArtStore, CapEvictsLeastRecentlyUsed)
{
    ptv::ArtStore::Options options;
    options.cap_bytes = 3000;
    constexpr auto day = std::uint64_t(ptv::ArtStore::kUsedEvery);
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_, options);
            std::uint64_t at = kNow;
            for (const char *key : {"a", "b", "c"})
            {
                host::set_unix_time(at);
                store.put(key, ArtRole::logo, compressed(1000), job);
                at += 100;
            }
            // `used` moves at most once a day, and waits for the next write.
            host::set_unix_time(kNow + 300);
            EXPECT_TRUE(store.get("a", ArtRole::logo, job));
            host::set_unix_time(kNow + day + 300);
            EXPECT_TRUE(store.get("a", ArtRole::logo, job));
            EXPECT_EQ(query(path(), "SELECT used FROM art WHERE key='a'"), std::int64_t(kNow));
            store.put("d", ArtRole::logo, compressed(1000), job); // a is newer than b now
            EXPECT_EQ(query(path(), "SELECT used FROM art WHERE key='a'"),
                      std::int64_t(kNow + day + 300));
            EXPECT_FALSE(store.get("b", ArtRole::logo, job));
            for (const char *key : {"a", "c", "d"})
                EXPECT_TRUE(store.get(key, ArtRole::logo, job)) << key;
            EXPECT_EQ(query(path(), "SELECT sum(size) FROM art"), 3000);
        });
}

TEST_F(ArtStore, TouchedKeysWaitForAWriteOrABatch)
{
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            for (std::size_t i = 0; i < ptv::ArtStore::kTouchBatch; ++i)
                store.put("k" + std::to_string(i), ArtRole::logo, compressed(10), job);
            // A clock that was ahead: a `used` in the future is stale.
            execute(path(), "UPDATE art SET used=used+1000000 WHERE key='k0'");
            const auto later = kNow + 10;
            host::set_unix_time(later);
            EXPECT_TRUE(store.get("k0", ArtRole::logo, job));
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art WHERE used=" + std::to_string(later)),
                      0);
            host::set_unix_time(kNow + ptv::ArtStore::kUsedEvery + 1);
            for (std::size_t i = 1; i < ptv::ArtStore::kTouchBatch; ++i)
                EXPECT_TRUE(store.get("k" + std::to_string(i), ArtRole::logo, job));
            // The batch is full: written with no other write.
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art WHERE used=" +
                                        std::to_string(kNow + ptv::ArtStore::kUsedEvery + 1)),
                      std::int64_t(ptv::ArtStore::kTouchBatch - 1));
            EXPECT_EQ(query(path(), "SELECT used FROM art WHERE key='k0'"), std::int64_t(later));
        });
}

// Kind 1: pixels made for one role, read back with the facts, fill and backdrop a decode gives.
TEST_F(ArtStore, AnOversizeOriginalIsStoredAsRoleSizePixels)
{
    const auto url = serve("large", 600, 600, true);
    ASSERT_GT(std::filesystem::file_size(dir_ + "/large"), ptv::kArtCompressedMax);
    const auto want = visible(url, ArtRole::poster);
    ptv::ArtState fresh;
    ASSERT_TRUE(session({want},
                        [&](const ptv::ArtService &art)
                        {
                            fresh = art.state(url, ArtRole::poster);
                            return shown(art, want);
                        }));
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            const auto blob = store.get(url, ArtRole::poster, job);
            ASSERT_TRUE(blob);
            EXPECT_EQ(blob->kind, ArtBlob::Kind::rgba);
            EXPECT_EQ(blob->width, 300);
            EXPECT_EQ(blob->height, 300);
            EXPECT_EQ(blob->source_width, 600);
            EXPECT_EQ(blob->bytes.size(), std::size_t(blob->width) * blob->height * 4);
            // Made for the poster: never served to another role.
            EXPECT_FALSE(store.get(url, ArtRole::still_header, job));
            EXPECT_FALSE(store.get(url, ArtRole::logo, job));
        });
    // The next session shows it from those pixels, with the same facts.
    host::set_network(false, "", 0);
    ptv::ArtState again;
    ASSERT_TRUE(session({want},
                        [&](const ptv::ArtService &art)
                        {
                            again = art.state(url, ArtRole::poster);
                            return shown(art, want);
                        }));
    EXPECT_EQ(requests_of(url), 1);
    EXPECT_EQ(again.texture.width, fresh.texture.width);
    EXPECT_EQ(again.texture.height, fresh.texture.height);
    EXPECT_NE(fresh.fill.id, 0u);
    EXPECT_NE(again.fill.id, 0u);
    EXPECT_EQ(again.fill.width, fresh.fill.width);
    EXPECT_NE(again.backdrop.id, 0u);
    EXPECT_EQ(again.backdrop.width, fresh.backdrop.width);
    const auto &a = fresh.facts, &b = again.facts;
    EXPECT_EQ(b.source_width, a.source_width);
    EXPECT_EQ(b.source_height, a.source_height);
    EXPECT_EQ(b.cover, a.cover);
    EXPECT_EQ(b.ink_luminance, a.ink_luminance);
    EXPECT_EQ(b.plate, a.plate);
    EXPECT_EQ(b.dark_tone, a.dark_tone);
    EXPECT_EQ(b.low_res, a.low_res);
}

TEST_F(ArtStore, RoleSizePixelsAreBoundByTheirRolesBox)
{
    const auto pixels = [](int width, int height)
    {
        return ArtBlob{ArtBlob::Kind::rgba,
                       std::vector<std::uint8_t>(std::size_t(width) * height * 4, 9),
                       width,
                       height,
                       width * 2,
                       height * 2};
    };
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.put("header", ArtRole::still_header, pixels(480, 270), job);
            store.put("row", ArtRole::still, pixels(480, 270), job); // over 320 x 180
            store.put("poster", ArtRole::poster, pixels(301, 450), job);
            store.put("logo", ArtRole::logo, pixels(256, 256), job);
            EXPECT_TRUE(store.get("header", ArtRole::still_header, job));
            EXPECT_FALSE(store.get("header", ArtRole::still, job));
            EXPECT_FALSE(store.get("row", ArtRole::still, job));
            EXPECT_FALSE(store.get("poster", ArtRole::poster, job));
            const auto logo = store.get("logo", ArtRole::logo, job);
            ASSERT_TRUE(logo);
            EXPECT_EQ(logo->source_width, 512);
            // Not what today's box makes of that source (a box changed since): a miss, deleted.
            store.put("old box", ArtRole::poster, pixels(200, 300), job);
            execute(path(), "UPDATE art SET sw=600,sh=900 WHERE key='old box'");
            EXPECT_FALSE(store.get("old box", ArtRole::poster, job));
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art WHERE key='old box'"), 0);
            // Compressed bytes over the limit are refused too.
            store.put("big", ArtRole::logo, compressed(ptv::kArtCompressedMax + 1), job);
            EXPECT_FALSE(store.get("big", ArtRole::logo, job));
        });
}

// A full drive with old pictures to give back: the least recently used quarter goes, and the
// cap with it; writing goes on.
TEST_F(ArtStore, AFullDriveEvictsAndKeepsWriting)
{
    ptv::ArtStore::Options options;
    options.max_pages = 60;
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_, options);
            for (int i = 0; i < 20; ++i)
            {
                host::set_unix_time(kNow + std::uint64_t(i));
                const auto key = "p" + std::to_string(i);
                store.put(key, ArtRole::logo, compressed(30'000), job);
                EXPECT_TRUE(store.writes()) << i;
                EXPECT_TRUE(store.get(key, ArtRole::logo, job)) << i;
            }
            EXPECT_LT(store.cap_bytes(), ptv::ArtStore::Options{}.cap_bytes);
            EXPECT_FALSE(store.get("p0", ArtRole::logo, job));
            EXPECT_FALSE(store.memory_only());
        });
}

// After the shrink the put goes first; the vacuum, in bounded steps, may fail without stopping
// writes, and goes on with the next write.
TEST_F(ArtStore, AVacuumFailureAfterAShrinkKeepsWriting)
{
    ptv::ArtStore::Options options;
    options.vfs = fault_vfs();
    ASSERT_NE(options.vfs, nullptr);
    options.max_pages = 10'000; // about 40 MB
    g_faults.truncate_main = true;
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_, options);
            int i = 0;
            for (; i < 60 && store.cap_bytes() == ptv::ArtStore::Options{}.cap_bytes; ++i)
            {
                host::set_unix_time(kNow + std::uint64_t(i));
                store.put("p" + std::to_string(i), ArtRole::logo,
                          compressed(ptv::kArtCompressedMax), job);
            }
            ASSERT_LT(store.cap_bytes(), ptv::ArtStore::Options{}.cap_bytes);
            EXPECT_GE(g_faults.truncated.load(), 1u); // the vacuum after the shrink failed
            EXPECT_TRUE(store.writes());
            EXPECT_FALSE(store.memory_only());
            EXPECT_TRUE(store.get("p" + std::to_string(i - 1), ArtRole::logo, job));
            g_faults.truncate_main = false;
            store.put("small", ArtRole::logo, compressed(10), job);
            EXPECT_TRUE(store.get("small", ArtRole::logo, job));
            EXPECT_TRUE(store.writes());
        });
}

// A full drive that eviction cannot cure (every write fails): writes stop for a few minutes,
// reads go on.
TEST_F(ArtStore, FullDriveStopsWritesKeepsReads)
{
    ptv::ArtStore::Options options;
    options.vfs = fault_vfs();
    ASSERT_NE(options.vfs, nullptr);
    host::set_monotonic_us(1'000'000);
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_, options);
            store.put("kept", ArtRole::logo, compressed(10'000), job);
            ASSERT_TRUE(store.get("kept", ArtRole::logo, job));
            g_faults.write = SQLITE_FULL;
            store.put("full", ArtRole::logo, compressed(10'000), job);
            EXPECT_FALSE(store.writes());
            EXPECT_FALSE(store.memory_only());
            g_faults.write = SQLITE_OK;
            store.put("paused", ArtRole::logo, compressed(10), job);
            EXPECT_FALSE(store.get("paused", ArtRole::logo, job));
            EXPECT_FALSE(store.get("full", ArtRole::logo, job));
            EXPECT_TRUE(store.get("kept", ArtRole::logo, job));
            // A few minutes later it tries again.
            host::set_monotonic_us(1'000'000 + ptv::ArtStore::kWritePauseUs);
            store.put("later", ArtRole::logo, compressed(10), job);
            EXPECT_TRUE(store.writes());
            EXPECT_TRUE(store.get("later", ArtRole::logo, job));
        });
}

TEST_F(ArtStore, AReadErrorMidSessionFallsBackToMemory)
{
    ptv::ArtStore::Options options;
    options.vfs = fault_vfs();
    ASSERT_NE(options.vfs, nullptr);
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_, options);
            store.put("a", ArtRole::logo, compressed(10'000), job);
            ASSERT_TRUE(store.get("a", ArtRole::logo, job));
            g_faults.read = SQLITE_IOERR_READ;
            EXPECT_FALSE(store.get("a", ArtRole::logo, job));
            g_faults.read = SQLITE_OK;
            EXPECT_TRUE(store.memory_only());
            EXPECT_FALSE(store.get("a", ArtRole::logo, job));
        });
    EXPECT_TRUE(std::filesystem::exists(path())); // not damaged: kept for the next session
}

TEST_F(ArtStore, UnreadableFileFallsBackToMemory)
{
    std::filesystem::create_directory(path());
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.put("a", ArtRole::logo, compressed(10), job);
            EXPECT_FALSE(store.get("a", ArtRole::logo, job));
            store.fail("b", {FetchClass::not_found, kNow + 100, 1, 0}, job);
            EXPECT_FALSE(store.failed("b", job));
            EXPECT_TRUE(store.memory_only());
        });
    EXPECT_TRUE(std::filesystem::is_directory(path()));
    // The service carries on without it.
    const auto url = serve("memory");
    const auto want = visible(url);
    EXPECT_TRUE(session({want}, [&](const ptv::ArtService &art) { return shown(art, want); }));
}

TEST_F(ArtStore, FailTableIsCappedAtTwentyThousand)
{
    static_assert(ptv::ArtStore::Options{}.fail_cap == 20'000 &&
                  ptv::ArtStore::Options{}.fail_trim == 1'000);
    // The rows go in at once; the store sees them as it opens.
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            EXPECT_FALSE(store.failed("open", job));
        });
    {
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open(path().c_str(), &db), SQLITE_OK);
        sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr);
        sqlite3_stmt *insert = nullptr;
        sqlite3_prepare_v2(db, "INSERT INTO art_fail VALUES(?,?,1,3,0)", -1, &insert, nullptr);
        for (int i = 0; i < 19'999; ++i)
        {
            const auto key = "k" + std::to_string(i);
            sqlite3_bind_text(insert, 1, key.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(insert, 2, std::int64_t(kNow) + 1000 + i);
            ASSERT_EQ(sqlite3_step(insert), SQLITE_DONE);
            sqlite3_reset(insert);
        }
        sqlite3_finalize(insert);
        ASSERT_EQ(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(db);
    }
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            const ArtFail late{FetchClass::not_found, kNow + 80'000, 1, 0};
            store.fail("twenty-thousandth", late, job);
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail"), 20'000);
            store.fail("one-more", late, job);
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail"), 19'001);
            // The earliest to expire went.
            EXPECT_FALSE(store.failed("k0", job));
            EXPECT_FALSE(store.failed("k999", job));
            EXPECT_TRUE(store.failed("k1000", job));
            EXPECT_TRUE(store.failed("one-more", job));
        });
}

TEST_F(ArtStore, OnlyPersistedClassesAreWritten)
{
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.fail("transient", {FetchClass::transient, kNow + 60, 1, 0}, job);
            store.fail("refused", {FetchClass::refused, kNow + 600, 1, 0}, job);
            EXPECT_FALSE(store.failed("transient", job));
            EXPECT_FALSE(store.failed("refused", job));
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail"), 0);
            std::vector<ptv::ArtFailure> four;
            for (const auto cls :
                 {FetchClass::not_found, FetchClass::unsupported, FetchClass::too_large,
                  FetchClass::decode_failed, FetchClass::transient})
                four.push_back({std::to_string(static_cast<int>(cls)), {cls, kNow + 60, 1, 0}});
            store.fail_many(four, job); // in one write
            EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail"), 4);
        });
    // Through the service: a 403 stays in memory, a 404 reaches the disk.
    std::filesystem::remove(path());
    const auto refused = "https://refused.example.test/a.png";
    const auto missing = "https://art.example.test/missing.png";
    host::set_host_status("https://refused.example.test", 403);
    const auto shown_url = serve("shown");
    const auto both_missing = [&](const ptv::ArtService &art)
    {
        return art.state(refused, ArtRole::logo).kind == Kind::missing &&
               art.state(missing, ArtRole::logo).kind == Kind::missing;
    };
    // What a job learnt goes to the disk with the next job.
    ASSERT_TRUE(session({{{visible(refused), visible(missing)}, both_missing},
                         {{visible(shown_url)}, [&](const ptv::ArtService &art) {
                              return shown(art, visible(shown_url));
                          }}}));
    EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail WHERE key LIKE '%refused%'"), 0);
    EXPECT_EQ(query(path(), "SELECT cls FROM art_fail WHERE key LIKE '%missing%'"),
              static_cast<int>(FetchClass::not_found));
}

TEST_F(ArtStore, NegativeEntriesSurviveRestartAndExpire)
{
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.fail("gone", {FetchClass::not_found, kNow + 100, 2, 9}, job);
            store.fail("ahead", {FetchClass::not_found, kNow + 100, 1, 0}, job);
        });
    // Written by a clock two days ahead.
    execute(path(),
            ("UPDATE art_fail SET until=" + std::to_string(kNow + 2 * 86400) + " WHERE key='ahead'")
                .c_str());
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            const auto fail = store.failed("gone", job);
            ASSERT_TRUE(fail);
            EXPECT_EQ(fail->cls, FetchClass::not_found);
            EXPECT_EQ(fail->until, kNow + 100);
            EXPECT_EQ(fail->count, 2u);
            EXPECT_EQ(fail->source, 9u);
            EXPECT_FALSE(store.failed("ahead", job));
            host::set_unix_time(kNow + 100);
            EXPECT_FALSE(store.failed("gone", job));
        });
    EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail"), 0); // deleted as they were read

    // A missing picture is not asked for again in the next session.
    const auto missing = "https://art.example.test/missing.png";
    const auto other = serve("other");
    const auto is_missing = [&](const ptv::ArtService &art)
    { return art.state(missing, ArtRole::logo).kind == Kind::missing; };
    ASSERT_TRUE(session(
        {{{visible(missing)}, is_missing}, {{visible(other)}, [&](const ptv::ArtService &art) {
                                                return shown(art, visible(other));
                                            }}}));
    EXPECT_EQ(requests_of(missing), 1);
    ASSERT_TRUE(session({visible(missing)}, is_missing));
    EXPECT_EQ(requests_of(missing), 1);
}

// 3k's 404 rule across sessions: the rewrite's not_found leads to the original's entry.
TEST_F(ArtStore, ARewriteKnownMissingReadsTheOriginalsEntry)
{
    const std::string original = "https://image.tmdb.org/t/p/original/p.png";
    const std::string rewritten = "https://image.tmdb.org/t/p/w342/p.png";
    serve_at(original, "original", 40, 60); // the rewrite is not served: a 404
    const auto other = serve("other");
    const auto poster = visible(original, ArtRole::poster);
    ASSERT_TRUE(session({{{poster}, [&](const ptv::ArtService &art) { return shown(art, poster); }},
                         {{visible(other)}, [&](const ptv::ArtService &art) {
                              return shown(art, visible(other));
                          }}}));
    EXPECT_EQ(requests_of(rewritten), 1);
    EXPECT_EQ(requests_of(original), 1);
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            const auto fail = store.failed(rewritten, job);
            ASSERT_TRUE(fail);
            EXPECT_EQ(fail->cls, FetchClass::not_found);
            EXPECT_TRUE(store.get(original, ArtRole::poster, job));
            EXPECT_FALSE(store.get(rewritten, ArtRole::poster, job));
        });
    host::set_network(false, "", 0);
    ASSERT_TRUE(session({poster}, [&](const ptv::ArtService &art) { return shown(art, poster); }));
    EXPECT_EQ(requests_of(rewritten), 1);
    EXPECT_EQ(requests_of(original), 1);
}

TEST_F(ArtStore, ClearedForASourceOnItsRefresh)
{
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.fail("seven", {FetchClass::not_found, kNow + 100, 1, 7}, job);
            store.fail("eight", {FetchClass::unsupported, kNow + 100, 1, 8}, job);
            store.fail("none", {FetchClass::unsupported, kNow + 100, 1, 0}, job);
            store.clear_source(7, job);
            store.clear_source(0, job); // no source is never "all"
            EXPECT_FALSE(store.failed("seven", job));
            EXPECT_TRUE(store.failed("eight", job));
            EXPECT_TRUE(store.failed("none", job));
        });
}

// No check at open: the first jobs of a session read the file as they find it.
TEST_F(ArtStore, OpeningRunsNoCheck)
{
    in_job([&](const ptv::jobs::Job &job)
           { ptv::ArtStore(dir_).put("x", ArtRole::logo, compressed(10), job); });
    std::ofstream(path() + ".bad") << "left by an earlier build";
    execute(path(), "UPDATE art SET used=used+1000000"); // a clock that was ahead
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            EXPECT_TRUE(store.get("x", ArtRole::logo, job));
        });
    EXPECT_FALSE(std::filesystem::exists(path() + ".bad"));
    EXPECT_EQ(query(path(), "SELECT used FROM art"), std::int64_t(kNow));
    EXPECT_EQ(query(path(), "SELECT count(*) FROM sqlite_schema WHERE name='meta'"), 0);
    EXPECT_EQ(query(path(), "PRAGMA application_id"), 0x50545641);
    EXPECT_EQ(query(path(), "PRAGMA user_version"), 2);
    EXPECT_EQ(query(path(), "PRAGMA auto_vacuum"), 2); // incremental
}

// The first draft's files (version 1), and any whose schema this build cannot use.
TEST_F(ArtStore, AnotherSchemaIsReplaced)
{
    execute(path(), "CREATE TABLE art(key TEXT PRIMARY KEY,bytes BLOB) WITHOUT ROWID;"
                    "PRAGMA application_id=1347704385;PRAGMA user_version=1");
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.put("a", ArtRole::logo, compressed(10), job);
            EXPECT_TRUE(store.get("a", ArtRole::logo, job));
        });
    EXPECT_EQ(query(path(), "PRAGMA user_version"), 2);
    // Claims this build's version, but a statement will not prepare: damage, made again.
    std::filesystem::remove(path());
    execute(path(), "CREATE TABLE art(key TEXT PRIMARY KEY,bytes BLOB) WITHOUT ROWID;"
                    "PRAGMA application_id=1347704385;PRAGMA user_version=2");
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            EXPECT_FALSE(store.get("a", ArtRole::logo, job));
            EXPECT_FALSE(store.memory_only());
            store.put("b", ArtRole::logo, compressed(10), job);
            EXPECT_TRUE(store.get("b", ArtRole::logo, job));
        });
    EXPECT_EQ(query(path(), "SELECT count(*) FROM art WHERE role=255"), 1);
}

TEST_F(ArtStore, ACorruptFileIsReplacedOnce)
{
    const std::string garbage(8192, 'g');
    std::ofstream(path(), std::ios::binary) << garbage;
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.put("a", ArtRole::logo, compressed(10), job);
            EXPECT_TRUE(store.get("a", ArtRole::logo, job));
            EXPECT_FALSE(std::filesystem::exists(path() + ".bad"));
            // Damaged again in the same session: memory-only.
            std::ofstream(path(), std::ios::binary | std::ios::trunc) << garbage;
            EXPECT_FALSE(store.get("a", ArtRole::logo, job));
            EXPECT_TRUE(store.memory_only());
        });
}

TEST_F(ArtStore, CorruptionMidSessionStartsAFreshFile)
{
    in_job(
        [&](const ptv::jobs::Job &job)
        {
            ptv::ArtStore store(dir_);
            store.put("a", ArtRole::logo, compressed(10), job);
            ASSERT_TRUE(store.get("a", ArtRole::logo, job));
            std::ofstream(path(), std::ios::binary | std::ios::trunc) << std::string(8192, 'h');
            EXPECT_FALSE(store.get("a", ArtRole::logo, job)); // found, and the file deleted
            EXPECT_FALSE(store.memory_only());
            store.put("b", ArtRole::logo, compressed(10), job);
            EXPECT_TRUE(store.get("b", ArtRole::logo, job));
            EXPECT_FALSE(store.get("a", ArtRole::logo, job));
            EXPECT_EQ(query(path(), "PRAGMA application_id"), 0x50545641);
            EXPECT_FALSE(std::filesystem::exists(path() + ".bad"));
        });
}

TEST_F(ArtStore, OneConnectionConcurrentJobs)
{
    auto store = std::make_shared<ptv::ArtStore>(dir_);
    std::vector<std::thread> threads;
    std::atomic<int> missing{0};
    for (int t = 0; t < 3; ++t)
        threads.emplace_back(
            [&, t]
            {
                const Probe job;
                for (int i = 0; i < 30; ++i)
                {
                    const auto key = std::to_string(t) + "-" + std::to_string(i);
                    store->put(key, ArtRole::logo, compressed(500 + i), job);
                    store->fail("f" + key, {FetchClass::not_found, kNow + 100, 1, 0}, job);
                    if (!store->get(key, ArtRole::logo, job) || !store->failed("f" + key, job))
                        ++missing;
                    store->set_winner(key, ArtRole::poster, key, job);
                }
            });
    for (auto &thread : threads)
        thread.join();
    EXPECT_EQ(missing.load(), 0);
    EXPECT_TRUE(store->writes());
    EXPECT_FALSE(store->memory_only());
    EXPECT_EQ(query(path(), "SELECT count(*) FROM art"), 90);
    EXPECT_EQ(query(path(), "SELECT count(*) FROM art_fail"), 90);
    in_job([&](const ptv::jobs::Job &job)
           { EXPECT_EQ(store->winner("2-29", ArtRole::poster, job), "2-29"); });
}

TEST_F(ArtStore, NeverOnTheUiThread)
{
    const Probe job;
    ptv::ArtStore store(dir_);
    EXPECT_FALSE(store.get("a", ArtRole::logo, job));
    store.put("a", ArtRole::logo, compressed(10), job);
    const auto violations = ptv::jobs::take_violations();
    ASSERT_FALSE(violations.empty());
    EXPECT_EQ(violations.front().what, ptv::jobs::Block::disk_bulk);
    EXPECT_FALSE(std::filesystem::exists(path()));
    // The service reaches it from its jobs only.
    const auto url = serve("jobs");
    ASSERT_TRUE(session({visible(url)},
                        [&](const ptv::ArtService &art) { return shown(art, visible(url)); }));
    EXPECT_TRUE(std::filesystem::exists(path()));
    EXPECT_TRUE(ptv::jobs::take_violations().empty());
}

TEST_F(ArtStore, NotInTheBackup)
{
    const auto config = dir_ + "/config", restored = dir_ + "/restored";
    std::filesystem::create_directory(config);
    std::filesystem::create_directory(restored);
    ASSERT_TRUE(ptv::save_settings(config, {}));
    in_job([&](const ptv::jobs::Job &job)
           { ptv::ArtStore(config).put("art", ArtRole::logo, compressed(100), job); });
    const auto art = read(config + "/" + ptv::ArtStore::kFile);
    ASSERT_FALSE(art.empty());
    const auto archive = dir_ + "/backup.sqlite3";
    std::string error;
    ASSERT_TRUE(ptv::backup_settings(config, archive, error)) << error;
    ASSERT_TRUE(ptv::restore_settings(restored, archive, error)) << error;
    EXPECT_FALSE(std::filesystem::exists(restored + "/" + ptv::ArtStore::kFile));
    // A restore leaves the cache as it was.
    ASSERT_TRUE(ptv::restore_settings(config, archive, error)) << error;
    EXPECT_EQ(read(config + "/" + ptv::ArtStore::kFile), art);
}
} // namespace
