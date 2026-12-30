// ProsperoTV - PNG/JPEG decoding and a small cache for the pictures in view.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/images.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"

#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <jpeglib.h>
#include <png.h>

namespace ptv
{
namespace
{
constexpr std::size_t kMaxBytes = 2u * 1024u * 1024u;
constexpr std::size_t kCacheSize = 64;
bool dimensions(unsigned width, unsigned height)
{
    return width > 0 && height > 0 && width <= 1024 && height <= 1024;
}
struct JpegError
{
    jpeg_error_mgr base;
    std::jmp_buf jump;
};
void jpeg_error(j_common_ptr decoder)
{
    auto *error = reinterpret_cast<JpegError *>(decoder->err);
    std::longjmp(error->jump, 1);
}
void jpeg_quiet(j_common_ptr)
{
}
bool decode_jpeg(std::span<const std::uint8_t> bytes, ImagePixels *out)
{
    // Objects that own memory live outside the setjmp frame. libjpeg errors
    // must not skip a C++ destructor or terminate the application.
    // Decoder fields change after setjmp; heap storage keeps them defined
    // when libjpeg jumps back after an error.
    struct State
    {
        jpeg_decompress_struct decoder{};
        JpegError error{};
    };
    auto state = std::make_unique<State>();
    auto &decoder = state->decoder;
    auto &error = state->error;
    decoder.err = jpeg_std_error(&error.base);
    error.base.error_exit = jpeg_error;
    error.base.output_message = jpeg_quiet;
    if (setjmp(error.jump))
    {
        jpeg_destroy_decompress(&decoder);
        return false;
    }
    jpeg_create_decompress(&decoder);
    jpeg_mem_src(&decoder, bytes.data(), static_cast<unsigned long>(bytes.size()));
    if (jpeg_read_header(&decoder, TRUE) != JPEG_HEADER_OK ||
        !dimensions(decoder.image_width, decoder.image_height))
    {
        jpeg_destroy_decompress(&decoder);
        return false;
    }
    decoder.out_color_space = JCS_RGB;
    jpeg_start_decompress(&decoder);
    out->width = static_cast<int>(decoder.output_width);
    out->height = static_cast<int>(decoder.output_height);
    out->rgba.resize(static_cast<std::size_t>(out->width) * out->height * 4);
    unsigned char row[1024 * 3];
    while (decoder.output_scanline < decoder.output_height)
    {
        const auto y = decoder.output_scanline;
        JSAMPROW rows[] = {row};
        if (jpeg_read_scanlines(&decoder, rows, 1) != 1)
        {
            jpeg_destroy_decompress(&decoder);
            return false;
        }
        for (int x = 0; x < out->width; ++x)
        {
            auto *pixel = out->rgba.data() + (static_cast<std::size_t>(y) * out->width + x) * 4;
            std::memcpy(pixel, row + x * 3, 3);
            pixel[3] = 255;
        }
    }
    const bool ok = jpeg_finish_decompress(&decoder) != 0 && error.base.num_warnings == 0;
    jpeg_destroy_decompress(&decoder);
    return ok;
}
} // namespace

bool decode_image(std::span<const std::uint8_t> bytes, ImagePixels *image)
{
    if (image == nullptr || bytes.size() < 8 || bytes.size() > kMaxBytes)
        return false;
    ImagePixels decoded;
    if (png_sig_cmp(bytes.data(), 0, 8) == 0)
    {
        png_image png{};
        png.version = PNG_IMAGE_VERSION;
        if (!png_image_begin_read_from_memory(&png, bytes.data(), bytes.size()))
        {
            png_image_free(&png);
            return false;
        }
        if (!dimensions(png.width, png.height))
        {
            png_image_free(&png);
            return false;
        }
        png.format = PNG_FORMAT_RGBA;
        decoded.width = static_cast<int>(png.width);
        decoded.height = static_cast<int>(png.height);
        decoded.rgba.resize(PNG_IMAGE_SIZE(png));
        const bool ok = png_image_finish_read(&png, nullptr, decoded.rgba.data(), 0, nullptr) != 0;
        png_image_free(&png);
        if (!ok)
            return false;
    }
    else if (bytes[0] != 0xff || bytes[1] != 0xd8 || !decode_jpeg(bytes, &decoded))
        return false;

    const int longest = std::max(decoded.width, decoded.height);
    if (longest <= 256)
    {
        *image = std::move(decoded);
        return true;
    }
    ImagePixels scaled;
    scaled.width = std::max(1, decoded.width * 256 / longest);
    scaled.height = std::max(1, decoded.height * 256 / longest);
    scaled.rgba.resize(static_cast<std::size_t>(scaled.width) * scaled.height * 4);
    // Area average in premultiplied alpha keeps transparent logo edges clean.
    for (int y = 0; y < scaled.height; ++y)
        for (int x = 0; x < scaled.width; ++x)
        {
            unsigned color[3]{}, alpha = 0, count = 0;
            for (int sy = y * decoded.height / scaled.height;
                 sy < (y + 1) * decoded.height / scaled.height; ++sy)
                for (int sx = x * decoded.width / scaled.width;
                     sx < (x + 1) * decoded.width / scaled.width; ++sx)
                {
                    const auto *p = decoded.rgba.data() + (sy * decoded.width + sx) * 4;
                    for (int c = 0; c < 3; ++c)
                        color[c] += p[c] * p[3];
                    alpha += p[3];
                    ++count;
                }
            auto *p = scaled.rgba.data() + (y * scaled.width + x) * 4;
            for (int c = 0; c < 3; ++c)
                p[c] = alpha == 0 ? 0 : static_cast<std::uint8_t>(color[c] / alpha);
            p[3] = static_cast<std::uint8_t>(alpha / count);
        }
    *image = std::move(scaled);
    return true;
}

struct ImageCache::Job final : jobs::Job
{
    Job(std::string url, std::string fetch_url, bool skip_rewrite,
        std::shared_ptr<ArtFetcher> fetcher, std::uint64_t generation)
        : jobs::Job(jobs::JobClass::image), url(std::move(url)), fetch_url(std::move(fetch_url)),
          skip_rewrite(skip_rewrite), fetcher(std::move(fetcher)), generation(generation)
    {
    }
    const std::string url, fetch_url; // asked for; fetched first
    const bool skip_rewrite;
    const std::shared_ptr<ArtFetcher> fetcher;
    const std::uint64_t generation;
    // Read once ended.
    std::vector<ArtAttempt> attempts;
    FetchClass decoded = FetchClass::cancelled;
    ImagePixels pixels;
    void run() override
    {
        std::vector<std::uint8_t> bytes;
        // decode_image takes at most 2 MiB, so no more is downloaded until the scaled decode.
        attempts = fetch_art(*fetcher, url, fetch_url, skip_rewrite, &bytes, kMaxBytes, &request());
        if (attempts.back().fetch.cls != FetchClass::ok || cancelled())
            return;
        decoded = decode_image(bytes, &pixels) ? FetchClass::ok : FetchClass::decode_failed;
    }
    void release_results() override
    {
        attempts = {};
        pixels = {};
    }
};

ImageCache::ImageCache() = default;
ImageCache::~ImageCache()
{
    clear();
    if (job_)
        jobs().dispose(std::exchange(job_, {}), true);
    if (own_)
    {
        const jobs::AllowBlocking teardown("~ImageCache");
        own_.reset();
    }
}
jobs::Scheduler &ImageCache::jobs()
{
    if (jobs_)
        return *jobs_;
    if (!own_)
        own_ = std::make_unique<jobs::Scheduler>(nullptr);
    return *own_;
}
void ImageCache::configure(Upload upload, Release release, jobs::Scheduler *jobs)
{
    clear();
    upload_ = std::move(upload);
    release_ = std::move(release);
    if (jobs != nullptr)
        jobs_ = jobs;
}
// The fetch is let go: it ends on its own thread, and nothing it made is uploaded. Until it has
// ended it stays in job_, so the next fetch waits for it.
void ImageCache::clear()
{
    ++generation_;
    if (job_)
    {
        jobs().cancel(job_);
        if (job_->ended())
            jobs().dispose(std::exchange(job_, {}), true);
    }
    for (const auto &[url, entry] : entries_)
        if (entry.texture.id != 0 && release_)
            release_(entry.texture.id);
    entries_.clear();
}
ImageTexture ImageCache::find(std::string_view url) const
{
    const auto found = entries_.find(std::string(url));
    return found == entries_.end() ? ImageTexture{} : found->second.texture;
}
void ImageCache::finish(Job &job, std::uint64_t now)
{
    if (job.attempts.empty())
        return;
    for (const auto &attempt : job.attempts)
        failures_.record(attempt.url, attempt.fetch, now);
    const auto &last = job.attempts.back();
    if (last.fetch.cls != FetchClass::ok)
        return;
    if (job.decoded != FetchClass::ok || job.pixels.rgba.empty())
    {
        // With no Content-Length a cut-short body looks the same: once, that is transient.
        const auto *before = failures_.find(last.url);
        const bool again = before && before->cls == FetchClass::transient;
        failures_.record(
            last.url, last.fetch.sized || again ? FetchClass::decode_failed : FetchClass::transient,
            now);
        return;
    }
    failures_.forget(last.url);
    if (!entries_.contains(job.url) && entries_.size() >= kCacheSize)
    {
        // Only a picture out of view makes room; with none, this one waits for its next turn.
        const auto oldest =
            std::min_element(entries_.begin(), entries_.end(), [](const auto &a, const auto &b)
                             { return a.second.used < b.second.used; });
        if (oldest->second.used == tick_)
            return;
        release_(oldest->second.texture.id);
        entries_.erase(oldest);
    }
    auto &entry = entries_[job.url];
    entry.texture = {upload_(job.pixels), job.pixels.width, job.pixels.height};
    entry.used = tick_;
}
void ImageCache::update(const std::vector<ArtWant> &wants)
{
    if (!upload_ || !release_)
        return;
    const auto now = platform::unix_time();
    if (job_ && job_->ended())
    {
        auto job = std::exchange(job_, {});
        if (job->generation == generation_ && !job->let_go()) // cut by close(): not tried
            finish(*job, now);
        jobs().dispose(std::move(job), true);
    }
    ++tick_;
    for (const auto &want : wants)
        if (const auto found = entries_.find(want.url); found != entries_.end())
            found->second.used = tick_;
    if (job_)
    {
        if (job_->generation == generation_ &&
            std::none_of(wants.begin(), wants.end(),
                         [&](const ArtWant &want) { return want.url == job_->url; }))
        {
            ++generation_;
            jobs().cancel(job_);
        }
        return;
    }
    if (!jobs().admits(jobs::JobClass::image))
        return; // closed or held (storage): tried again once open
    if (now < held_until_)
        return;
    for (const auto &want : wants)
    {
        const auto &url = want.url;
        if (url.empty() || url.size() > iptv::http::kMaxUrlBytes ||
            !iptv::http::IsSupportedPlaylistUrl(url.c_str()))
            continue;
        const auto found = entries_.find(url);
        if (found != entries_.end() && found->second.texture.id != 0)
            continue;
        // A rewrite known to be missing goes straight to the original's own entry.
        auto fetch_url = art_fetch_url(url, want.role);
        bool skip_rewrite = false;
        if (fetch_url != url)
        {
            const auto rewrite = failures_.blocked(fetch_url, now);
            if (rewrite && *rewrite != FetchClass::not_found)
                continue;
            skip_rewrite = rewrite.has_value();
        }
        if ((skip_rewrite || fetch_url == url) && failures_.blocked(url, now))
            continue;
        // Full with every picture in view: nothing could make room for this one.
        if (found == entries_.end() && entries_.size() >= kCacheSize &&
            std::all_of(entries_.begin(), entries_.end(),
                        [&](const auto &entry) { return entry.second.used == tick_; }))
            return;
        auto job =
            std::make_shared<Job>(url, std::move(fetch_url), skip_rewrite, fetcher_, generation_);
        auto &scheduler = jobs();
        scheduler.submit(job);
        scheduler.admit_now(job);
        if (!job->running() && !job->ended())
        {
            scheduler.cancel(job); // not let in: nothing starts for a second
            held_until_ = now + 1;
        }
        if (job->ended() && !job->ran())
            scheduler.dispose(std::move(job), true);
        else
            job_ = std::move(job);
        return;
    }
}
} // namespace ptv
