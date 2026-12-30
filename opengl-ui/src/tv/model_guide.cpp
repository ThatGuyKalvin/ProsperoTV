// ProsperoTV - Guide downloads share the catalog's network worker time.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/usb_playlist.hpp"
#include "tv/platform.hpp"
#include "tv/local_tv.hpp"
#include "tv/diag.hpp"
#include "iptv_ime.h"
#include <cstdlib>

#ifndef TV_ASSERT_UI_THREAD
#define TV_ASSERT_UI_THREAD 0
#endif
// Checked in the test builds: guide_ is never written while a save-only job has the guide.
#define GUIDE_CHECK(condition)                                                                     \
    do                                                                                             \
    {                                                                                              \
        if (TV_ASSERT_UI_THREAD && !(condition))                                                   \
        {                                                                                          \
            diag::log("[guide] check failed: %s", #condition);                                     \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)

namespace ptv
{
// The saved guide, read once no download writes its file.
struct Model::GuideLoadJob final : jobs::Job
{
    GuideLoadJob() : Job(jobs::JobClass::guide_load)
    {
    }
    std::string file;
    std::uint64_t source = 0;
    CacheGate *gate = nullptr;
    // The answer, read once ended. Not finished: cut short (a close, an interrupt), asked again.
    Guide guide;
    bool loaded = false, finished = false;
    void run() override
    {
        const Resource turn(*this);
        const CacheTurn held(gate, file, [this] { return cancelled() || interrupted(); });
        if (!held || !checkpoint(jobs::point::read_open) || interrupted())
            return;
        loaded = guide.load(file, source, &store());
        if (!loaded)
            guide = {};
        finished = !interrupted() || loaded;
    }
    void release_results() override
    {
        guide = {};
    }
};

bool Model::set_guide_timing(std::int64_t source, int guide_minutes, int catchup_minutes)
{
    const auto *saved = saved_source(source);
    if (!saved || saved->kind == 0 || !require_parent() || (guide_job_ && !guide_job_->queued()) || guide_saving_ ||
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
            end_guide(*job, false);
        else if (!take_back_guide(*job) && job->prepared)
            guide_status_ = ModelStatus::guide_not_started;
        put_away(std::move(job));
        return;
    }
    if (guide_job_->queued())
    {
        (void)take_back_guide(*guide_job_);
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
        if (!take_back_guide(*guide_job_) && guide_job_->prepared)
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
        end_guide(*job, true);
        put_away(std::move(job));
    }
    return guide_retired_.empty();
}
// An ended job, let go or not, as the guide chosen now takes it.
void Model::end_guide(GuideJob &job, bool let_go)
{
    const bool chosen = job.file == guide_path() && job.source == guide_source_id();
    if (take_back_guide(job))
    {
        if (job.saved)
        {
            guide_unsaved_ = false;
            if (chosen && !guide_job_) // a download that runs says how the guide stands
                guide_status_ = guide_ready_status(true);
        }
        return;
    }
    // A saved guide let go was freed on its thread: it is read from its file. One that was not
    // saved is kept, and taken in.
    if (let_go && job.ok && job.saved)
    {
        if (chosen)
        {
            guide_status_due_ = true;
            load_guide();
        }
        return;
    }
    if (let_go && !job.keep)
        return;
    apply_guide(job);
    if (!job.ok && chosen)
    {
        guide_status_due_ = false;
        guide_status_ = guide().count() ? ModelStatus::guide_failed_saved : ModelStatus::guide_failed;
    }
}
bool Model::take_back_guide(GuideJob &job)
{
    if (!job.unsaved)
        return false;
    auto shared = std::exchange(job.unsaved, {});
    if (guide_saving_ && guide_saving_.get() == shared.get())
    {
        shared.reset();
        GUIDE_CHECK(guide_.count() == 0);
        if (guide_.count() != 0)
            jobs_.dispose(std::make_shared<const Guide>(std::move(guide_)));
        guide_ = std::move(*std::exchange(guide_saving_, {})); // its job has ended: ours alone
        if (std::exchange(guide_read_after_save_, false))
            load_guide();
    }
    else
        jobs_.dispose(std::move(shared)); // dropped meanwhile
    return true;
}
// Nothing of the guide in use is kept: a save-only job's copy goes with that job.
void Model::drop_unsaved_guide()
{
    if (guide_saving_)
        jobs_.dispose(std::exchange(guide_saving_, {}));
    guide_unsaved_ = false;
}
// The guide a save cut short (for the player) is written again, as it is: no download, and its
// time stays the download's, so the schedule is not put back.
void Model::save_guide_again()
{
    ++guide_save_tries_;
    guide_saving_ = std::make_shared<Guide>(std::move(guide_));
    guide_ = {};
    guide_job_ = std::make_shared<GuideJob>(this);
    guide_job_->unsaved = guide_saving_;
    jobs_.submit(guide_job_, {guide_path()});
    jobs_.admit_now(guide_job_);
}
ModelStatus Model::guide_ready_status(bool saved) const
{
    return guide().count() == 0 ? ModelStatus::guide_no_matches
           : guide().truncated  ? ModelStatus::guide_truncated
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
    GUIDE_CHECK(!guide_saving_);
    if (guide_.count() > 5000)
        jobs_.dispose(std::make_shared<const Guide>(std::move(guide_)));
    guide_ = std::move(job.guide);
    put_away(std::exchange(guide_load_, {})); // the file it reads is older
    guide_reread_us_ = 0;
    // Not saved: kept in memory; one cut short is written again once the menu is idle.
    guide_unsaved_ = !job.saved;
    guide_save_tries_ = job.save_failed ? kAutomaticTries : 0; // a full drive stays full
    (void)guide_.set_time_shift(library_.guide_timing(selected_source_id_).first);
    guide_status_ = guide_ready_status(job.saved);
    rebuild_visible();
}
void Model::drop_guide_load()
{
    put_away(std::exchange(guide_load_, {}));
}
// The saved guide, read on a job; taken in by take_guide_load().
void Model::load_guide()
{
    drop_guide_load();
    guide_reread_us_ = 0;
    guide_load_ = std::make_shared<GuideLoadJob>();
    guide_load_->file = guide_path();
    guide_load_->source = guide_source_id();
    guide_load_->gate = &cache_gate_;
    jobs_.submit(guide_load_, {guide_load_->file});
}
// Only the guide of the source and guide settings chosen now.
void Model::take_guide_load()
{
    if (!guide_load_ && guide_reread_us_ != 0 && platform::monotonic_us() >= guide_reread_us_)
        load_guide(); // asked again after one that did not start
    if (!guide_load_ || !guide_load_->ended())
        return;
    auto job = std::exchange(guide_load_, {});
    const bool current = job->file == guide_path() && job->source == guide_source_id();
    if (current && job->ran())
        guide_unrun_ = 0;
    if (current && job->ran() && !job->finished)
    {
        put_away(std::move(job));
        load_guide(); // cut short: read again, still due
        return;
    }
    if (current && !job->ran())
    {
        // Not started (no thread): asked again three times, a second, two and four later.
        put_away(std::move(job));
        if (++guide_unrun_ <= kGuideRereads)
        {
            guide_reread_us_ = platform::monotonic_us() + (1000000ull << (guide_unrun_ - 1));
            return;
        }
        guide_unrun_ = 0;
        guide_status_due_ = false;
        guide_status_ = ModelStatus::guide_unreadable;
        ++revision_;
        return;
    }
    if (current && job->loaded && guide_saving_)
    {
        // A save-only job has the guide (never so by design): read again once it has given it
        // back (take_back_guide).
        diag::log("[guide] check failed: a saved guide read while a save-only job has the guide");
        put_away(std::move(job));
        guide_read_after_save_ = true;
        return;
    }
    if (current)
    {
        if (job->loaded)
        {
            if (guide_.count() != 0) // the old one is freed off this thread
                jobs_.dispose(std::make_shared<const Guide>(std::move(guide_)));
            guide_ = std::move(job->guide);
            guide_unsaved_ = false;
            guide_read_frames_ = 2; // this frame and the next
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
        (void)guide_.set_time_shift(library_.guide_timing(selected_source_id_).first);
        rebuild_visible();
    }
    put_away(std::move(job));
}

void Model::poll_guide()
{
    const auto now = platform::unix_time();
    if (guide_settings_due_ && !refreshing())
    {
        guide_settings_due_ = false;
        reload_guide_configuration();
    }
    if (guide_job_ && guide_job_->ended() && guide_job_->ran() && !guide_job_->let_go())
    {
        auto job = std::exchange(guide_job_, {});
        end_guide(*job, false);
        put_away(std::move(job)); // its guide was moved out, or freed on its thread
    }
    if (now / 60 != guide_minute_)
    {
        guide_minute_ = now / 60;
        if (guide().count())
        {
            if (!query_.empty())
                rebuild_visible();
            else
                ++revision_; // Refresh Home and guide labels once per minute.
        }
    }
    const bool shown = guide_read_frames_ > 0 && --guide_read_frames_ > 0;
    const bool free = !shown && network_free() && !guide_job_ && guide_retired_.empty() &&
                      !guide_load_ && has_catalog();
    // refresh_guide's gate: never while a list or a search is wanted or read.
    if (free && guide_unsaved_ && guide_save_tries_ < kAutomaticTries && !refreshing() &&
        !probe_busy() && !home_waiting_ && !vod_.busy() && !vod_.requested() && !search_busy() &&
        !search_pending())
        save_guide_again();
    else if (free && now >= next_guide_check_)
    {
        next_guide_check_ = now + 3600;
        if (refresh_due(schedule_, guide().saved_unix, now))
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
    if (job.unsaved)
    {
        job.file = guide_path();
        job.source = guide_source_id();
        job.gate = &cache_gate_;
        return true;
    }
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
    if (unsaved)
    {
        leave_network();
        save(*unsaved);
        return;
    }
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
        // Whole: kept whether the save happens or not, and taken in even once let go.
        ok = keep = true;
        guide.source_id = source;
        save(guide);
        keep = !saved;
    }
    if (!ok)
        guide = {}; // nobody will look at it: freed here
}
// Written beside the old file, which is read meanwhile; held for the swap alone.
void Model::GuideJob::save(const Guide &written)
{
    const Resource turn(*this);
    const CacheTurn writing(gate, CacheGate::staging(file), [this] { return cancelled(); });
    if (!writing || !begin_save())
        return;
    (void)checkpoint(jobs::point::save_begin);
    std::optional<CacheTurn> held;
    const Guide::SaveSteps steps{[this] { (void)checkpoint(jobs::point::batch); },
                                 [&]
                                 {
                                     (void)checkpoint(jobs::point::save_swap);
                                     held.emplace(gate, file, [this] { return interrupted(); },
                                                  CacheGate::Use::write);
                                     return static_cast<bool>(*held);
                                 },
                                 [&] { held.reset(); }};
    saved = written.save(file, &store(), steps); // interrupted(): cancelled() ends with it
    save_failed = !saved && !iptv::StoreWatch{&store()}.cancelled();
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
    drop_unsaved_guide();
    guide_ = {};
    load_guide();
    next_guide_check_ = 0;
    rebuild_visible();
    refresh_guide();
}
bool Model::set_guide_url(std::int64_t source, std::string_view url)
{
    if (!require_parent() || !saved_source(source) || !library_.set_guide_url(source, url))
        return false;
    guide_settings_changed(source);
    return true;
}
// Read again at once, or after the refresh that has the network now.
void Model::guide_settings_changed(std::int64_t source)
{
    ++revision_;
    if (source != selected_source_id_)
        return;
    stop_guide();
    guide_settings_due_ = refreshing();
    if (!guide_settings_due_)
        reload_guide_configuration();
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
    return index != iptv::Catalog::npos && catalog_[index].media_kind == iptv::MediaKind::live &&
           position_of(channel) >= 0 && set_guide_mapping(channel_key(channel), guide_id);
}
bool Model::set_guide_mapping(const ChannelKey &channel, std::string_view guide_id)
{
    if (!require_parent() || !(key_shown(channel) || key_saved(channel)) ||
        !library_.set_guide_mapping(channel.row, channel.id, guide_id))
        return false;
    guide_settings_changed(channel.row);
    return true;
}
void Model::edit_guide_url(std::int64_t source)
{
    if (!require_parent() || !keyboard_ready_ || refreshing() || !saved_source(source))
        return;
    if (iptv_ime_busy())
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
    if (iptv_ime_busy())
        return; // what is typed there is for the channel it was asked on
    guide_edit_channel_ = channel_key(catalog_[channel].id);
    const auto current = guide_match(guide_edit_channel_.id);
    iptv_ime_request_prompt(current.c_str(), tr("XMLTV channel ID (empty matches automatically)"),
                            "channel.id", 256, &Model::on_guide_mapping, this);
}
void Model::on_guide_mapping(const char *text, void *self)
{
    if (!self || !text)
        return;
    auto &model = *static_cast<Model *>(self);
    if (!model.set_guide_mapping(model.guide_edit_channel_, text))
        model.notify(Level::error, NoticeCode::guide_match_not_saved);
}
} // namespace ptv
