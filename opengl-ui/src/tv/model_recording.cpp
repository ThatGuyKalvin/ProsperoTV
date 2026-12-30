// ProsperoTV - Guide actions remain independent of the current source and playback.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"
#include "tv/usb_playlist.hpp"
#include "tv/platform.hpp"
#include "tv/backup.hpp"
#include "tv/local_tv.hpp"
#include "tv/diag.hpp"
#include "iptv_store.h"
#include <algorithm>
namespace ptv
{
bool Model::schedule_programme(unsigned index, const Programme &p, bool record)
{
    if (index >= channel_count() || !content_allowed(catalog_[index]) || pin_prompt())
        return false;
    if (!parental_.valid() || parental_.kids_only() ||
        (parental_.enabled() && !parental_.unlocked()))
    {
        announce(Level::warning, NoticeCode::schedule_locked, {}, 5);
        return false;
    }
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    if (p.end <= now || p.start > now + 14 * 86400 || p.end - p.start > 86400)
        return false;
    for (const auto &job : programme_jobs_.list())
        if (job.source == selected_source_id_ && job.channel == catalog_[index].id &&
            job.start == p.start && job.recording == record && job.state < 2)
        {
            cancel_programme_job(job.id);
            return true;
        }
    ProgrammeJob job;
    job.source = selected_source_id_;
    job.channel = catalog_[index].id;
    job.title = p.title;
    job.start = p.start;
    job.end = p.end;
    job.recording = record;
    if (record)
    {
        const auto drives = [this]
        {
            const jobs::KnownStall known("usb_drives schedule");
            return usb_drives(usb_root_);
        }();
        if (drives.empty())
        {
            announce(Level::error, NoticeCode::no_usb_drive, {}, 5);
            return false;
        }
        job.drive = drives.front();
    }
    if (!programme_jobs_.save(job))
    {
        announce(Level::error, NoticeCode::schedule_not_saved, {}, 5);
        return false;
    }
    announce(Level::ready, record ? NoticeCode::recording_scheduled : NoticeCode::reminder_set, {},
             5);
    next_job_check_ = 0;
    poll_programme_jobs();
    return true;
}
void Model::cancel_programme_job(std::int64_t id)
{
    if (recording_job_ == id && recorder_.active())
    {
        recorder_.cancel();
        programme_jobs_.finish(id, 4, "Stopping recording");
        announce(Level::ready, NoticeCode::recording_stopping, {}, 3);
        return;
    }
    if (programme_jobs_.remove(id))
        announce(Level::ready, NoticeCode::programme_job_removed, {}, 3);
}
void Model::toggle_recording(std::string_view channel)
{
    if (recorder_.active())
    {
        recorder_.cancel();
        next_job_check_ = 0;
        return;
    }
    const auto index = catalog_.Find(channel);
    if (index == iptv::Catalog::npos)
        return;
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    if (const auto *p = guide_.now(channel, now))
    {
        schedule_programme(static_cast<unsigned>(index), *p, true);
        return;
    }
    schedule_programme(static_cast<unsigned>(index),
                       {now, now + 2 * 3600, std::string(catalog_[index].name), {}, {}}, true);
}
bool Model::programme_on(std::int64_t id) const
{
    const auto now = static_cast<std::int64_t>(platform::unix_time());
    for (const auto &job : programme_jobs_.list())
        if (job.id == id)
            return job.end > now;
    return false;
}
void Model::poll_programme_jobs()
{
    const auto now = platform::unix_time();
    if (now < next_job_check_)
        return;
    next_job_check_ = now + 1;
    const auto notice = [&](bool ok, NoticeCode code, std::vector<std::string> args = {})
    {
        programme_notice_ = Notice{ok ? Level::ready : Level::error, code, args, {}, {}, 8};
        announce(programme_notice_->level, code, std::move(args), 8);
    };
    if (!parental_.valid() || parental_.kids_only() ||
        (parental_.enabled() && !parental_.unlocked()))
    {
        programme_notice_.reset();
        if (recorder_.active())
            recorder_.cancel();
    }
    if (restart_recording_ != 0 && recorder_.done() && recording_job_ == restart_recording_)
    {
        // Stopped for a backup or restore that was given up: it records on, below. One whose
        // programme has ended keeps what it recorded.
        restart_recording_ = 0;
        if (programme_on(recording_job_))
        {
            recorder_.finish();
            (void)programme_jobs_.restart(std::exchange(recording_job_, 0));
        }
    }
    if (recorder_.done())
    {
        recorder_.finish();
        const auto message = recorder_.result();
        const bool ok = recorder_.succeeded();
        programme_jobs_.finish(recording_job_, ok ? 2 : 3, message);
        recording_job_ = 0;
        notice(ok, ok ? NoticeCode::recording_saved : NoticeCode::recording_failed, {message});
    }
    for (const auto &job : programme_jobs_.list())
    {
        if (job.state != 0 || job.start > static_cast<std::int64_t>(now))
            continue;
        if (job.end <= static_cast<std::int64_t>(now))
        {
            programme_jobs_.finish(job.id, 3, "Missed while the app was closed");
            continue;
        }
        // Schedules must never bypass a PIN lock after restarting or switching profiles.
        if (!parental_.valid() || parental_.kids_only() ||
            (parental_.enabled() && !parental_.unlocked()))
        {
            programme_jobs_.finish(job.id, 3, "Parental controls locked this programme");
            continue;
        }
        const auto *source = saved_source(job.source);
        if (!source)
        {
            programme_jobs_.finish(job.id, 3, "This source was removed");
            continue;
        }
        // An Off source makes no network requests: a reminder says to turn it on, a recording
        // does not start.
        const bool off = !source_prefs(job.source).enabled;
        if (!job.recording)
        {
            if (programme_jobs_.finish(job.id, 2, "Reminder shown"))
            {
                if (off)
                    notice(true, NoticeCode::programme_starting_off, {job.title, source->name});
                else
                    notice(true, NoticeCode::programme_starting, {job.title});
            }
            continue;
        }
        if (off)
        {
            diag::event("recording %lld skipped: source %lld is off",
                        static_cast<long long>(job.id), static_cast<long long>(job.source));
            programme_jobs_.finish(job.id, 3, "The source is turned off");
            notice(false, NoticeCode::recording_skipped_off, {source->name});
            continue;
        }
        if (recorder_.active())
        {
            programme_jobs_.finish(job.id, 3, "Another recording is running");
            notice(false, NoticeCode::recording_conflict, {job.title});
            continue;
        }
        iptv::Catalog cache;
        const iptv::Catalog *channels = &catalog_;
        if (job.source != selected_source_id_)
        {
            const jobs::KnownStall known("other source catalog");
            const auto file =
                SourcePaths::of(cache_dir_, job.source, static_cast<iptv::SourceKind>(source->kind))
                    .catalog;
            const jobs::DiskScope disk(jobs::Disk::bulk, "LoadCatalog other source");
            if (iptv::LoadCatalog(file, &cache) != iptv::StoreStatus::ok)
            {
                programme_jobs_.finish(job.id, 3, "The source cache is unavailable");
                continue;
            }
            channels = &cache;
        }
        // The stored identity: an address edit keeps the schedule valid.
        const auto expected_source = source->fingerprint;
        if (channels->source_id != expected_source)
        {
            programme_jobs_.finish(job.id, 3,
                                   "The source changed since this programme was scheduled");
            continue;
        }
        const auto index = channels->Find(job.channel);
        if (index == iptv::Catalog::npos)
        {
            programme_jobs_.finish(job.id, 3, "This source or channel was removed");
            continue;
        }
        const auto drives = [this]
        {
            const jobs::KnownStall known("usb_drives recording");
            return usb_drives(usb_root_);
        }();
        if (std::find(drives.begin(), drives.end(), job.drive) == drives.end())
        {
            programme_jobs_.finish(job.id, 3, "The selected USB drive is unavailable");
            notice(false, NoticeCode::recording_drive_missing);
            continue;
        }
        const auto channel = (*channels)[index];
        RecordingInput input;
        input.url = channel.url;
        input.extra_headers = source->extra_headers;
        input.credential_origin = usb_playlist_path(source->url) ? std::string{} : source->url;
        input.user_agent = channel.http_user_agent.empty() ? source->user_agent
                                                           : std::string(channel.http_user_agent);
        input.referrer =
            channel.http_referrer.empty() ? source->referrer : std::string(channel.http_referrer);
        // Starts on the address in use; no hop while recording.
        if (source->kind == 2 && routes_.routed(source->id))
        {
            const auto aliases = routes_.aliases(source->id);
            const auto active = routes_.active(source->id);
            std::string moved;
            if (rebase_to(aliases, active, input.url, &moved))
                input.url = std::move(moved);
            if (!input.credential_origin.empty() &&
                rebase_to(aliases, active, input.credential_origin, &moved))
                input.credential_origin = std::move(moved);
        }
        if (source->kind == 5)
        {
            input.authorization = local_tv_authorization(*source);
            input.credential_origin = source->url;
        }
        if (source->kind == 3)
        {
            input.portal_url = source->url;
            input.portal_mac = source->mac;
            input.portal_command = channel.portal_command;
        }
        cancel_source_check(ModelStatus::check_stopped_recording);
        stop_probe();
        if (releasing())
        {
            next_job_check_ = 0; // begins once it has gone, a few frames from now
            return;
        }
        if (!programme_jobs_.finish(job.id, 1, "Recording"))
            continue;
        if (recorder_.start(std::move(input), job.drive, job.end, now, job.id))
        {
            recording_job_ = job.id;
            recording_source_ = job.source;
            notice(true, NoticeCode::recording_started, {job.title});
        }
        else
        {
            programme_jobs_.finish(job.id, 3, "Recording could not start");
            notice(false, NoticeCode::recording_not_started, {job.title});
        }
    }
}
} // namespace ptv
