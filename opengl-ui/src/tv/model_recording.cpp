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
    // Asked again before the scan answered: taken back, as a saved one is below.
    const auto waiting = std::find_if(usb_schedules_.begin(), usb_schedules_.end(),
                                      [&](const ProgrammeJob &asked)
                                      {
                                          return asked.source == selected_source_id_ &&
                                                 asked.channel == catalog_[index].id &&
                                                 asked.start == p.start;
                                      });
    if (record && waiting != usb_schedules_.end())
    {
        usb_schedules_.erase(waiting);
        announce(Level::ready, NoticeCode::programme_job_removed, {}, 3);
        return true;
    }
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
        // Saved once a scan has found the drives.
        usb_schedules_.push_back(std::move(job));
        usb_wait_ = scan_usb();
        return true;
    }
    return save_programme(job);
}
bool Model::save_programme(ProgrammeJob &job)
{
    const bool record = job.recording;
    if (record)
    {
        if (usb_drives_.empty())
        {
            announce(Level::error, NoticeCode::no_usb_drive, {}, 5);
            return false;
        }
        job.drive = usb_drives_.front();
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
    if (const auto *p = guide().now(channel, now))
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
namespace
{
constexpr unsigned kLookupRereads = 2; // of a list that could not be read just now
}
// Another source's saved list, read for one channel: the recording due on it.
struct Model::LookupJob final : jobs::Job
{
    LookupJob() : Job(jobs::JobClass::programme_lookup)
    {
    }
    std::int64_t programme = 0;
    std::string file, channel;
    CacheGate *gate = nullptr;
    // The answer, read once ended; not finished: cut short.
    bool finished = false, found = false;
    iptv::StoreStatus status = iptv::StoreStatus::not_found;
    std::uint64_t source = 0;
    std::string url, user_agent, referrer, portal_command;
    void run() override
    {
        if (!checkpoint(jobs::point::read_open))
            return;
        const auto stopping = [this] { return cancelled() || interrupted(); };
        iptv::Catalog list;
        {
            const CacheTurn held(gate, file, stopping); // never between a save's renames
            if (!held)
                return;
            iptv::StoreLimits limits;
            limits.control = &store();
            limits.remove_backup = true;
            status = iptv::LoadCatalog(file, &list, limits);
        }
        finished = status == iptv::StoreStatus::ok || !stopping();
        if (status != iptv::StoreStatus::ok)
            return;
        source = list.source_id;
        const auto index = list.Find(channel);
        found = index != iptv::Catalog::npos;
        if (!found)
            return;
        const auto view = list[index];
        url = view.url;
        user_agent = view.http_user_agent;
        referrer = view.http_referrer;
        portal_command = view.portal_command;
    }
};
void Model::poll_programme_jobs()
{
    const auto now = platform::unix_time();
    take_usb_scan(); // the OSD polls this alone
    // A lookup that ended is acted on at once.
    if (lookup_ && lookup_->ended())
        next_job_check_ = 0;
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
    // The drives as found by a scan asked for at most kUsbEarly seconds before the programme.
    const auto drives_known = [&](const ProgrammeJob &job)
    {
        return !usb_scan_ && !usb_timed_out_ && usb_scanned_root_ == usb_root_ &&
               usb_scanned_unix_ + kUsbEarly >= static_cast<std::uint64_t>(job.start);
    };
    // A drive that did not answer is asked again until kUsbLate after the start.
    const auto given_up = [&](const ProgrammeJob &job)
    {
        return !usb_scan_ && usb_timed_out_ && usb_scanned_root_ == usb_root_ &&
               usb_scanned_unix_ >= static_cast<std::uint64_t>(job.start + kUsbLate);
    };
    for (const auto &job : programme_jobs_.list())
    {
        if (job.state == 0 && job.recording && !storage_wait_ &&
            job.start > static_cast<std::int64_t>(now) &&
            job.start <= static_cast<std::int64_t>(now + kUsbEarly) && !drives_known(job))
            usb_wait_ = scan_usb(); // ready when it is due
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
        // The channel, from the catalog in memory or, on a job, another source's saved list.
        std::uint64_t list_source = 0;
        bool found = false;
        std::string url, user_agent, referrer, portal_command;
        const bool drives = drives_known(job) || given_up(job);
        // Without a list in memory, one on its way or not read, the file says what channels it has.
        if (job.source != selected_source_id_ || !catalog_loaded_)
        {
            if (!lookup_ && !drives)
            {
                usb_wait_ = scan_usb(); // first: that list is not read again each second meanwhile
                continue;
            }
            if (!lookup_)
            {
                // Read for the screen just now: taken from there. An open without a job is not
                // waited for: none begins in playback.
                if (opening_ && opening_->source == job.source && opening_->job &&
                    !opening_->job->queued())
                    continue;
                if (storage_wait_)
                    continue; // no file is read while a backup or restore waits
                lookup_ = std::make_shared<LookupJob>();
                lookup_->programme = job.id;
                lookup_->file = SourcePaths::of(cache_dir_, job.source,
                                                static_cast<iptv::SourceKind>(source->kind))
                                    .catalog;
                lookup_->channel = job.channel;
                lookup_->gate = &cache_gate_;
                jobs_.run_now(lookup_, {lookup_->file}); // in playback too
            }
            if (lookup_->programme != job.id || !lookup_->ended())
                continue; // asked again once it has read
            auto lookup = std::exchange(lookup_, {});
            const bool finished = lookup->ran() && lookup->finished;
            const auto status = lookup->status;
            list_source = lookup->source;
            found = lookup->found;
            url = std::move(lookup->url);
            user_agent = std::move(lookup->user_agent);
            referrer = std::move(lookup->referrer);
            portal_command = std::move(lookup->portal_command);
            put_away(std::move(lookup)); // freed off this thread
            if (!finished)
                continue; // not started or cut short: asked again
            if (unread(status) && ++lookup_unread_[job.id] <= kLookupRereads)
                continue; // a second later
            lookup_unread_.erase(job.id);
            // Missing or damaged: it had the file's turn, so no save was in between.
            if (status != iptv::StoreStatus::ok)
            {
                programme_jobs_.finish(job.id, 3, "The source cache is unavailable");
                continue;
            }
        }
        else
        {
            list_source = catalog_.source_id;
            const auto index = catalog_.Find(job.channel);
            found = index != iptv::Catalog::npos;
            if (found)
            {
                const auto channel = catalog_[index];
                url = channel.url;
                user_agent = channel.http_user_agent;
                referrer = channel.http_referrer;
                portal_command = channel.portal_command;
            }
        }
        // The stored identity: an address edit keeps the schedule valid.
        const auto expected_source = source->fingerprint;
        if (list_source != expected_source)
        {
            programme_jobs_.finish(job.id, 3,
                                   "The source changed since this programme was scheduled");
            continue;
        }
        if (!found)
        {
            programme_jobs_.finish(job.id, 3, "This source or channel was removed");
            continue;
        }
        if (!drives)
        {
            usb_wait_ = scan_usb();
            continue;
        }
        if (std::find(usb_drives_.begin(), usb_drives_.end(), job.drive) == usb_drives_.end())
        {
            programme_jobs_.finish(job.id, 3, "The selected USB drive is unavailable");
            notice(false, NoticeCode::recording_drive_missing);
            continue;
        }
        RecordingInput input;
        input.url = std::move(url);
        input.extra_headers = source->extra_headers;
        input.credential_origin = usb_playlist_path(source->url) ? std::string{} : source->url;
        input.user_agent = user_agent.empty() ? source->user_agent : std::move(user_agent);
        input.referrer = referrer.empty() ? source->referrer : std::move(referrer);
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
            input.portal_command = std::move(portal_command);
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
    if (!lookup_unread_.empty()) // of programmes that ended some other way
        std::erase_if(lookup_unread_,
                      [programmes = programme_jobs_.list()](const auto &tried)
                      {
                          return std::ranges::none_of(
                              programmes, [&](const auto &job)
                              { return job.id == tried.first && job.state == 0; });
                      });
    if (lookup_ && lookup_->ended()) // its programme is no longer due
        put_away(std::exchange(lookup_, {}));
}
} // namespace ptv
