// ProsperoTV - Guide downloads share the catalog's network worker time.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/usb_playlist.hpp"
#include "tv/platform.hpp"
#include "tv/local_tv.hpp"
#include "iptv_ime.h"

namespace ptv
{
bool Model::set_guide_timing(std::int64_t source, int guide_minutes, int catchup_minutes)
{
    const auto *saved = saved_source(source);
    if (!saved || saved->kind == 0 || !require_parent() || (guide_job_ && !guide_job_->queued()) ||
        refreshing() || guide_minutes < -720 || guide_minutes > 720 || catchup_minutes < -720 ||
        catchup_minutes > 720)
        return false;
    const auto previous = library_.guide_timing(source);
    if (source == selected_source_id_ && !guide_.set_time_shift(guide_minutes))
        return false;
    if (!library_.set_guide_timing(source, guide_minutes, catchup_minutes))
    {
        if (source == selected_source_id_)
            (void)guide_.set_time_shift(previous.first);
        return false;
    }
    stop_discovery();
    rebuild_visible();
    ++revision_;
    return true;
}
std::string Model::programme_url(const iptv::ChannelView &channel, const Programme &programme,
                                 std::int64_t now) const
{
    const auto timing = library_.guide_timing(selected_source_id_);
    return catchup_url(channel, programme, now, timing.second - timing.first);
}

std::string Model::guide_path() const
{
    return paths().guide;
}
std::uint64_t Model::guide_source_id() const
{
    std::string config = library_.guide_url(selected_source_id_);
    const auto mapping = library_.guide_mapping(selected_source_id_);
    for (const auto &[channel, guide_id] : mapping)
        config += "\n" + channel + "\n" + guide_id;
    return config.empty()
               ? catalog_.source_id
               : iptv::CustomSourceId(std::to_string(catalog_.source_id) + "\n" + config);
}

// A guide let go ends on its own; reap_guide() takes what it saved.
void Model::retire_guide()
{
    next_guide_check_ = 0;
    guide_retired_.push_back(std::exchange(guide_job_, {}));
}
// Takes a finished guide, drops a queued one, or lets the running one go.
void Model::stop_guide()
{
    if (!guide_job_)
        return;
    if (guide_job_->let_go()) // by Model::cancel_running, ended or not
    {
        retire_guide();
        return;
    }
    if (guide_job_->ended())
    {
        auto job = std::exchange(guide_job_, {});
        if (job->ran())
            apply_guide(*job);
        else if (job->prepared)
            guide_status_ = ModelStatus::guide_not_started;
        put_away(std::move(job));
        return;
    }
    if (guide_job_->queued())
    {
        put_away(std::exchange(guide_job_, {}));
        return;
    }
    jobs_.cancel(guide_job_);
    retire_guide();
}
bool Model::reap_guide()
{
    if (guide_job_ && guide_job_->let_go())
        retire_guide();
    if (guide_job_ && guide_job_->ended() && !guide_job_->ran()) // dropped, or no thread
    {
        if (guide_job_->prepared)
            guide_status_ = ModelStatus::guide_not_started;
        put_away(std::exchange(guide_job_, {}));
    }
    std::vector<std::shared_ptr<GuideJob>> ended;
    std::erase_if(guide_retired_,
                  [&](const auto &job)
                  {
                      if (!job->ended())
                          return false;
                      ended.push_back(job);
                      return true;
                  });
    for (auto &job : ended)
    {
        // Its guide was freed on its thread: one past stopping is read from its file, if that
        // is the guide chosen now.
        if (job->ok && job->saved && job->file == guide_path() && job->source == guide_source_id())
            guide_load_due_ = guide_status_due_ = true;
        put_away(std::move(job));
    }
    return guide_retired_.empty();
}
ModelStatus Model::guide_ready_status(bool saved) const
{
    return guide_.count() == 0 ? ModelStatus::guide_no_matches
           : guide_.truncated  ? ModelStatus::guide_truncated
           : saved             ? ModelStatus::guide_up_to_date
                               : ModelStatus::guide_not_saved;
}
// Only the guide of the source and guide settings chosen now; nothing else surfaces.
void Model::apply_guide(GuideJob &job)
{
    if (job.file != guide_path() || job.source != guide_source_id())
        return;
    guide_status_due_ = false;
    if (!job.ok)
        return;
    if (guide_.count() > 5000)
        jobs_.dispose(std::make_shared<const Guide>(std::move(guide_)));
    guide_ = std::move(job.guide);
    guide_load_due_ = false;
    (void)guide_.set_time_shift(library_.guide_timing(selected_source_id_).first);
    guide_status_ = guide_ready_status(job.saved);
    rebuild_visible();
}
// The saved guide, or later when a download is still writing the file.
void Model::load_guide()
{
    const auto file = guide_path();
    guide_load_due_ = !cache_gate_.try_acquire(file);
    if (guide_load_due_)
        return;
    const jobs::KnownStall known("load_guide");
    Guide read;
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "guide load");
        if (read.load(file, guide_source_id()))
        {
            if (guide_.count() != 0) // the old one is freed off this thread
                jobs_.dispose(std::make_shared<const Guide>(std::move(guide_)));
            guide_ = std::move(read);
            if (std::exchange(guide_status_due_, false))
            {
                const auto ready = guide_ready_status(true);
                const bool stale =
                    refresh_due(schedule_, guide_.saved_unix, platform::unix_time());
                guide_status_ = ready == ModelStatus::guide_up_to_date && stale
                                    ? ModelStatus::guide_saved
                                    : ready;
            }
        }
    }
    cache_gate_.release(file);
    (void)guide_.set_time_shift(library_.guide_timing(selected_source_id_).first);
}

void Model::poll_guide()
{
    const auto now = platform::unix_time();
    if (guide_job_ && guide_job_->ended() && guide_job_->ran() && !guide_job_->let_go())
    {
        auto job = std::exchange(guide_job_, {});
        apply_guide(*job);
        if (!job->ok && job->file == guide_path() && job->source == guide_source_id())
        {
            guide_status_due_ = false;
            guide_status_ =
                guide_.count() ? ModelStatus::guide_failed_saved : ModelStatus::guide_failed;
        }
        put_away(std::move(job)); // its guide was moved out, or freed on its thread
    }
    if (now / 60 != guide_minute_)
    {
        guide_minute_ = now / 60;
        if (guide_.count())
        {
            if (!query_.empty())
                rebuild_visible();
            else
                ++revision_; // Refresh Home and guide labels once per minute.
        }
    }
    if (network_free() && !guide_job_ && guide_retired_.empty() && !guide_load_due_ &&
        has_catalog() && now >= next_guide_check_)
    {
        next_guide_check_ = now + 3600;
        if (refresh_due(schedule_, guide_.saved_unix, now))
            refresh_guide();
    }
}

// Queued; Model::admit starts it once the one let go has left the network.
void Model::refresh_guide()
{
    if (home_waiting_ || refreshing() || probe_busy() || vod_.busy() || vod_.requested() ||
        search_busy() || search_pending() || guide_job_ || !has_catalog())
        return;
    guide_job_ = std::make_shared<GuideJob>(this);
    jobs_.submit(guide_job_, {guide_path()});
    jobs_.admit_now(guide_job_); // at once when the network is free, as before
}
// As it is admitted: what it needs, copied. False when there is nothing to fetch.
bool Model::prepare_guide(GuideJob &job)
{
    job.urls = catalog_.guide_urls;
    if (active_source_ == iptv::SourceKind::Xtream)
    {
        std::string url;
        if (iptv::BuildXtreamGuideUrl(xtream_, &url))
            job.urls = {std::move(url)};
    }
    const auto override_url = library_.guide_url(selected_source_id_);
    if (!override_url.empty())
        job.urls = {override_url};
    next_guide_check_ = platform::unix_time() + 3600;
    if (job.urls.empty())
    {
        guide_status_ = ModelStatus::guide_none;
        return false;
    }
    job.mapping = library_.guide_mapping(selected_source_id_);
    job.channels = GuideChannels(catalog_);
    job.file = guide_path();
    job.row = active_source_ == iptv::SourceKind::Xtream ? selected_source_id_ : 0;
    if (const auto *source = saved_source(selected_source_id_))
        job.http = *source;
    job.source = guide_source_id();
    if (active_source_ == iptv::SourceKind::Tvheadend)
    {
        job.authorization = local_tv_authorization(local_source_);
        job.origin = local_source_.url;
    }
    job.routes = &routes_;
    job.gate = &cache_gate_;
    job.prepared = true;
    guide_status_ = ModelStatus::guide_downloading;
    return true;
}
void Model::GuideJob::run()
{
    guide.source_id = channels.source_id;
    guide.saved_unix = platform::unix_time();
    const auto &control = request();
    bool all = false;
    if (!cancelled() && platform::network_init() == iptv::http::Status::ok)
    {
        const Resource network(*this);
        all = true;
        for (const auto &url : urls)
        {
            std::string canonical;
            if (!iptv::CanonicalizeStreamUrl(url, &canonical))
            {
                all = false;
                break;
            }
            XmltvReader reader(channels, static_cast<std::int64_t>(platform::unix_time()), guide,
                               mapping);
            const iptv::http::ListSink sink{
                [](void *reader, const char *data, std::size_t bytes)
                { return static_cast<XmltvReader *>(reader)->feed({data, bytes}); }, &reader};
            iptv::http::RequestHeaders headers{http.user_agent.c_str(), http.referrer.c_str()};
            headers.extra_headers = http.extra_headers.c_str();
            headers.authorization = authorization.c_str();
            headers.credential_origin =
                origin.empty() ? (usb_playlist_path(http.url) ? nullptr : http.url.c_str())
                               : origin.c_str();
            const auto scoped =
                iptv::http::HeadersForUrl(canonical.c_str(), canonical.c_str(), headers);
            const auto response = fetch_list_via_hosts(routes, row, canonical, sink,
                                                       512u * 1024u * 1024u, &control, &scoped);
            if (response.status != iptv::http::Status::ok || !reader.finish() || cancelled())
            {
                all = false;
                break;
            }
        }
        platform::network_shutdown();
    }
    leave_network();
    if (all)
    {
        const Resource turn(*this);
        const CacheTurn held(gate, file, [this] { return cancelled(); });
        if (held && begin_save())
        {
            (void)checkpoint(jobs::point::save_begin);
            guide.source_id = source;
            saved = guide.save(file, &store()); // interrupted(): cancelled() ends with the save
            ok = true;
        }
    }
    if (!ok)
        guide = {}; // nobody will look at it: freed here
}

bool Model::play_programme(unsigned index, const Programme &programme)
{
    if (!playback_allowed() || index >= channel_count() || pin_prompt() ||
        !content_allowed(catalog_[index]))
        return false;
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    if (programme.start <= now && programme.end > now)
        return play(index);
    const auto channel = catalog_[index];
    const auto url = programme_url(channel, programme, now);
    if (url.empty())
    {
        notify(Level::warning,
               programme.start > now ? NoticeCode::programme_not_started : NoticeCode::no_catch_up);
        return false;
    }
    play_request_ = {};
    sleep_timer.wake();
    play_request_.channel_id = channel.id;
    play_request_.channel_name = std::string(channel.name) + " - " + programme.title;
    play_request_.source_id = channel.source_id;
    play_request_.urls = {url};
    play_request_.user_agent = channel.http_user_agent;
    play_request_.referrer = channel.http_referrer;
    apply_source_http(play_request_);
    if (active_source_ == iptv::SourceKind::Tvheadend)
    {
        play_request_.authorization = local_tv_authorization(local_source_);
        play_request_.credential_origin = local_source_.url;
    }
    play_request_.record_channel_result = false;
    play_requested_ = true;
    return true;
}
} // namespace ptv

namespace ptv
{
void Model::reload_guide_configuration()
{
    guide_ = {};
    load_guide();
    next_guide_check_ = 0;
    rebuild_visible();
    refresh_guide();
}
bool Model::set_guide_url(std::int64_t source, std::string_view url)
{
    if (!require_parent() || !saved_source(source) || refreshing())
        return false;
    if (source == selected_source_id_)
        stop_guide();
    if (!library_.set_guide_url(source, url))
        return false;
    if (source == selected_source_id_)
        reload_guide_configuration();
    ++revision_;
    return true;
}
std::string Model::guide_match(std::string_view channel) const
{
    const auto mapping = library_.guide_mapping(selected_source_id_);
    const auto found = mapping.find(std::string(channel));
    return found == mapping.end() ? std::string() : found->second;
}
bool Model::set_guide_mapping(std::string_view channel, std::string_view guide_id)
{
    const auto index = catalog_.Find(channel);
    if (!require_parent() || refreshing() || index == iptv::Catalog::npos ||
        catalog_[index].media_kind != iptv::MediaKind::live || position_of(channel) < 0)
        return false;
    stop_guide();
    if (!library_.set_guide_mapping(selected_source_id_, channel, guide_id))
        return false;
    reload_guide_configuration();
    ++revision_;
    return true;
}
void Model::edit_guide_url(std::int64_t source)
{
    if (!require_parent() || !keyboard_ready_ || refreshing() || !saved_source(source))
        return;
    guide_edit_source_ = source;
    const auto current = library_.guide_url(source);
    iptv_ime_request_prompt(current.c_str(), tr("XMLTV URL (empty uses provider guide)"),
                            "https://example.com/guide.xml", IPTV_IME_BUFFER_CHARACTERS,
                            &Model::on_guide_url, this);
}
void Model::on_guide_url(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    if (!model.set_guide_url(model.guide_edit_source_, text))
        model.notify(Level::error, NoticeCode::guide_url_not_saved);
}
void Model::edit_guide_mapping(unsigned channel)
{
    if (!require_parent() || !keyboard_ready_ || channel >= channel_count() ||
        position_of(catalog_[channel].id) < 0)
        return;
    guide_edit_source_ = selected_source_id_;
    guide_edit_channel_ = catalog_[channel].id;
    const auto current = guide_match(guide_edit_channel_);
    iptv_ime_request_prompt(current.c_str(), tr("XMLTV channel ID (empty matches automatically)"),
                            "channel.id", 256, &Model::on_guide_mapping, this);
}
void Model::on_guide_mapping(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    if (model.guide_edit_source_ != model.selected_source_id_ ||
        !model.set_guide_mapping(model.guide_edit_channel_, text))
        model.notify(Level::error, NoticeCode::guide_match_not_saved);
}
} // namespace ptv
