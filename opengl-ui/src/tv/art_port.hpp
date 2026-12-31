// ProsperoTV - What the art jobs ask of the disk: pictures, failures and winners by key.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tv/art_fetch.hpp"
#include "tv/art_url.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ptv
{
namespace jobs
{
class Job;
}

struct ArtBlob
{
    enum class Kind : std::uint8_t
    {
        compressed, // the bytes as served
        rgba,       // the decoded picture at its role's size
    };
    Kind kind = Kind::compressed;
    std::vector<std::uint8_t> bytes;
    int width = 0, height = 0; // rgba
    float cover = 0;
};
struct ArtFail
{
    FetchClass cls = FetchClass::not_found;
    std::uint64_t until = 0; // unix seconds
    unsigned count = 0;
    std::uint64_t source = 0;
};

// Art jobs only, never the UI thread; each call is given the job it runs in. The key is the
// address that served the bytes. 3n stores it on disk.
struct ArtDiskPort
{
    virtual std::optional<ArtBlob> get(std::string_view key, const jobs::Job &job) = 0;
    virtual void put(std::string_view key, const ArtBlob &blob, const jobs::Job &job) = 0;
    virtual std::optional<ArtFail> failed(std::string_view key, const jobs::Job &job) = 0;
    virtual void fail(std::string_view key, const ArtFail &fail, const jobs::Job &job) = 0;
    virtual std::optional<std::string> winner(std::string_view grp, ArtRole role,
                                              const jobs::Job &job) = 0;
    virtual void set_winner(std::string_view grp, ArtRole role, std::string_view url,
                            const jobs::Job &job) = 0;
    virtual ~ArtDiskPort() = default;
};

// Memory only: nothing is kept.
struct NullArtPort final : ArtDiskPort
{
    std::optional<ArtBlob> get(std::string_view, const jobs::Job &) override
    {
        return std::nullopt;
    }
    void put(std::string_view, const ArtBlob &, const jobs::Job &) override
    {
    }
    std::optional<ArtFail> failed(std::string_view, const jobs::Job &) override
    {
        return std::nullopt;
    }
    void fail(std::string_view, const ArtFail &, const jobs::Job &) override
    {
    }
    std::optional<std::string> winner(std::string_view, ArtRole, const jobs::Job &) override
    {
        return std::nullopt;
    }
    void set_winner(std::string_view, ArtRole, std::string_view, const jobs::Job &) override
    {
    }
};
} // namespace ptv
