// ProsperoTV - A SQLite VFS for the tests: counts file access and can fail a write or sync.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <sqlite3.h>
#include <cstdint>
#include <functional>
#include <new>
#include <string>
#include <vector>

namespace io_vfs
{
struct Counts
{
    std::uint64_t writes = 0, written = 0, reads = 0, read = 0, syncs = 0;
};
inline Counts counts;
// The write or sync, counted from 1, from which every one fails; 0 for none.
inline std::uint64_t fail_from = 0;
inline bool fail_once = false; // that one only
// A full drive: what a file holds can be written over, but no file grows.
inline bool full = false;
// Every change that reached a file, while one is given: w)rite, s)ync, t)runcate to `at`, d)elete.
struct Event
{
    char kind;
    std::string file;
    sqlite3_int64 at = 0;
    std::string data = {};
};
inline std::vector<Event> *log = nullptr;
inline std::function<void()> before_write;
inline sqlite3_vfs *real_vfs = nullptr;

struct File
{
    sqlite3_file base;
    sqlite3_file *real;
    const char *name; // SQLite keeps it as long as the file is open
};
inline int note(int result, sqlite3_file *file, char kind, sqlite3_int64 at = 0,
                std::string data = {})
{
    if (const char *name = reinterpret_cast<File *>(file)->name; log && name && result == SQLITE_OK)
        log->push_back({kind, name, at, std::move(data)});
    return result;
}
inline sqlite3_file *real(sqlite3_file *file)
{
    return reinterpret_cast<File *>(file)->real;
}
inline bool failing()
{
    const auto now = counts.writes + counts.syncs;
    return fail_from != 0 && (fail_once ? now == fail_from : now >= fail_from);
}
inline int close(sqlite3_file *file)
{
    auto *inner = real(file);
    return inner->pMethods ? inner->pMethods->xClose(inner) : SQLITE_OK;
}
inline int read(sqlite3_file *file, void *data, int bytes, sqlite3_int64 at)
{
    ++counts.reads;
    counts.read += static_cast<std::uint64_t>(bytes);
    return real(file)->pMethods->xRead(real(file), data, bytes, at);
}
inline int write(sqlite3_file *file, const void *data, int bytes, sqlite3_int64 at)
{
    if (before_write)
        before_write();
    ++counts.writes;
    counts.written += static_cast<std::uint64_t>(bytes);
    sqlite3_int64 size = 0;
    if (full && real(file)->pMethods->xFileSize(real(file), &size) == SQLITE_OK &&
        at + bytes > size)
        return SQLITE_FULL;
    if (failing())
        return SQLITE_FULL;
    return note(real(file)->pMethods->xWrite(real(file), data, bytes, at), file, 'w', at,
                log ? std::string(static_cast<const char *>(data), static_cast<std::size_t>(bytes))
                    : std::string());
}
inline int truncate(sqlite3_file *file, sqlite3_int64 size)
{
    return note(real(file)->pMethods->xTruncate(real(file), size), file, 't', size);
}
inline int sync(sqlite3_file *file, int flags)
{
    ++counts.syncs;
    return failing() ? SQLITE_IOERR_FSYNC
                     : note(real(file)->pMethods->xSync(real(file), flags), file, 's');
}
inline int file_size(sqlite3_file *file, sqlite3_int64 *size)
{
    return real(file)->pMethods->xFileSize(real(file), size);
}
inline int lock(sqlite3_file *file, int level)
{
    return real(file)->pMethods->xLock(real(file), level);
}
inline int unlock(sqlite3_file *file, int level)
{
    return real(file)->pMethods->xUnlock(real(file), level);
}
inline int check_lock(sqlite3_file *file, int *held)
{
    return real(file)->pMethods->xCheckReservedLock(real(file), held);
}
inline int control(sqlite3_file *file, int operation, void *argument)
{
    return real(file)->pMethods->xFileControl(real(file), operation, argument);
}
inline int sector(sqlite3_file *file)
{
    return real(file)->pMethods->xSectorSize(real(file));
}
inline int traits(sqlite3_file *file)
{
    return real(file)->pMethods->xDeviceCharacteristics(real(file));
}
// Version 1: no shared memory or mapped reads, so every access is counted.
inline const sqlite3_io_methods methods = {
    1,       close,  read,   write,   truncate, sync,    file_size, lock,    unlock, check_lock,
    control, sector, traits, nullptr, nullptr,  nullptr, nullptr,   nullptr, nullptr};

inline int open(sqlite3_vfs *, const char *name, sqlite3_file *file, int flags, int *out)
{
    auto *mine = new (file) File{};
    mine->real = reinterpret_cast<sqlite3_file *>(mine + 1);
    mine->real->pMethods = nullptr;
    mine->name = name;
    const int result = real_vfs->xOpen(real_vfs, name, mine->real, flags, out);
    mine->base.pMethods = mine->real->pMethods ? &methods : nullptr;
    return result;
}

inline int remove(sqlite3_vfs *, const char *name, int sync_folder)
{
    const int result = real_vfs->xDelete(real_vfs, name, sync_folder);
    if (log && result == SQLITE_OK)
        log->push_back({'d', name});
    return result;
}

// In place as SQLite's default for as long as it lives.
class Scope
{
  public:
    Scope()
    {
        real_vfs = sqlite3_vfs_find(nullptr);
        vfs_ = *real_vfs;
        vfs_.zName = "io-counting";
        vfs_.szOsFile = static_cast<int>(sizeof(File)) + real_vfs->szOsFile;
        vfs_.xOpen = open;
        vfs_.xDelete = remove;
        sqlite3_vfs_register(&vfs_, 1);
        counts = {};
        fail_from = 0;
        fail_once = false;
        full = false;
        log = nullptr;
        before_write = nullptr;
    }
    ~Scope()
    {
        sqlite3_vfs_unregister(&vfs_);
        sqlite3_vfs_register(real_vfs, 1);
        fail_from = 0;
        fail_once = false;
        full = false;
        log = nullptr;
        before_write = nullptr;
    }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

  private:
    sqlite3_vfs vfs_{};
};
} // namespace io_vfs
