// ProsperoTV - What the art jobs ask of the disk: pictures, failures and winners by key.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/art_fetch.hpp"
#include "tv/art_url.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{
namespace jobs
{
class Job;
}

// The most compressed bytes kept for a picture; past it, its pixels at the role's box (at most
// 300 x 450 x 4 = 527 KiB), which are then the smaller copy. A read holds the blob and, for
// compressed bytes, a decode: within what the job reserves for a download (kArtJpegCap).
inline constexpr std::size_t kArtCompressedMax = 1024u * 1024u;

struct ArtBlob
{
    enum class Kind : std::uint8_t
    {
        compressed, // the bytes as served: any role
        rgba,       // the picture decoded to one role's box: that role only
    };
    Kind kind = Kind::compressed;
    std::vector<std::uint8_t> bytes;
    int width = 0, height = 0;               // rgba
    int source_width = 0, source_height = 0; // rgba: as encoded, for the facts
};
struct ArtFail
{
    FetchClass cls = FetchClass::not_found;
    std::uint64_t until = 0; // unix seconds
    unsigned count = 0;
    std::uint64_t source = 0; // the source's fingerprint; 0 for none, never "all"
};
struct ArtFailure
{
    std::string key;
    ArtFail fail;
};

// Art jobs only, never the UI thread; each call is given the job it runs in. The key is the
// address that served the bytes. ArtStore keeps it on disk.
struct ArtDiskPort
{
    // Compressed bytes under `key`, or its pixels made for `role`.
    virtual std::optional<ArtBlob> get(std::string_view key, ArtRole role,
                                       const jobs::Job &job) = 0;
    virtual void put(std::string_view key, ArtRole role, const ArtBlob &blob,
                     const jobs::Job &job) = 0;
    virtual std::optional<ArtFail> failed(std::string_view key, const jobs::Job &job) = 0;
    // Together, in one write.
    virtual void fail_many(std::span<const ArtFailure> fails, const jobs::Job &job) = 0;
    virtual std::optional<std::string> winner(std::string_view grp, ArtRole role,
                                              const jobs::Job &job) = 0;
    virtual void set_winner(std::string_view grp, ArtRole role, std::string_view url,
                            const jobs::Job &job) = 0;
    // A source's refresh: its failures are tried again. 0 clears nothing.
    virtual void clear_source(std::uint64_t source, const jobs::Job &job) = 0;
    virtual ~ArtDiskPort() = default;
};

// Memory only: nothing is kept.
struct NullArtPort final : ArtDiskPort
{
    std::optional<ArtBlob> get(std::string_view, ArtRole, const jobs::Job &) override
    {
        return std::nullopt;
    }
    void put(std::string_view, ArtRole, const ArtBlob &, const jobs::Job &) override
    {
    }
    std::optional<ArtFail> failed(std::string_view, const jobs::Job &) override
    {
        return std::nullopt;
    }
    void fail_many(std::span<const ArtFailure>, const jobs::Job &) override
    {
    }
    std::optional<std::string> winner(std::string_view, ArtRole, const jobs::Job &) override
    {
        return std::nullopt;
    }
    void set_winner(std::string_view, ArtRole, std::string_view, const jobs::Job &) override
    {
    }
    void clear_source(std::uint64_t, const jobs::Job &) override
    {
    }
};
} // namespace ptv
