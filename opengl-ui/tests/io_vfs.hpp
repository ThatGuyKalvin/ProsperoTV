// ProsperoTV - A SQLite VFS for the tests: counts file access and can fail a write or sync.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <sqlite3.h>
#include <cstdint>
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
inline sqlite3_vfs *real_vfs = nullptr;
// Every file SQLite opened, journals included.
inline std::vector<std::string> opened;

struct File
{
    sqlite3_file base;
    sqlite3_file *real;
};
inline sqlite3_file *real(sqlite3_file *file)
{
    return reinterpret_cast<File *>(file)->real;
}
inline bool failing()
{
    return fail_from != 0 && counts.writes + counts.syncs >= fail_from;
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
    ++counts.writes;
    counts.written += static_cast<std::uint64_t>(bytes);
    return failing() ? SQLITE_FULL : real(file)->pMethods->xWrite(real(file), data, bytes, at);
}
inline int truncate(sqlite3_file *file, sqlite3_int64 size)
{
    return real(file)->pMethods->xTruncate(real(file), size);
}
inline int sync(sqlite3_file *file, int flags)
{
    ++counts.syncs;
    return failing() ? SQLITE_IOERR_FSYNC : real(file)->pMethods->xSync(real(file), flags);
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
    if (name)
        opened.emplace_back(name);
    const int result = real_vfs->xOpen(real_vfs, name, mine->real, flags, out);
    mine->base.pMethods = mine->real->pMethods ? &methods : nullptr;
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
        sqlite3_vfs_register(&vfs_, 1);
        counts = {};
        fail_from = 0;
        opened.clear();
    }
    ~Scope()
    {
        sqlite3_vfs_unregister(&vfs_);
        sqlite3_vfs_register(real_vfs, 1);
        fail_from = 0;
    }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

  private:
    sqlite3_vfs vfs_{};
};
} // namespace io_vfs
