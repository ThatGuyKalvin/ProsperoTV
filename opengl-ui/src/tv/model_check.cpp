// ProsperoTV - Explicit source checks, scheduled only while menu resources are free.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"
#include "tv/platform.hpp"
#include <algorithm>
#include <iterator>
#include <span>
namespace ptv
{
std::uint64_t Model::source_check_identity() const
{
    auto identity = catalog_.source_id;
    if (const auto *source = saved_source(selected_source_id_))
        for (const auto &value : {source->user_agent, source->referrer, source->extra_headers})
        {
            for (const unsigned char c : value)
            {
                identity ^= c;
                identity *= 1099511628211ull;
            }
            identity ^= 255;
            identity *= 1099511628211ull;
        }
    return identity ? identity : 1;
}
// Written by a check_flush job with a connection of its own: every batch queued when it began,
// the store opened once for each file (and its rows counted once), committed with
// synchronous=FULL. One job at a time, in order; each runs on through a close.
struct Model::CheckFlushJob final : jobs::Job
{
    CheckFlushJob(std::vector<CheckBatch> batches, CacheGate *gate)
        : Job(jobs::JobClass::check_flush), batches(std::move(batches)), gate(gate)
    {
    }
    std::vector<CheckBatch> batches;
    CacheGate *gate;
    // The answer, read once ended: one for each batch.
    std::vector<bool> ok;
    std::vector<std::string> files() const
    {
        std::vector<std::string> paths;
        for (const auto &batch : batches)
            if (std::find(paths.begin(), paths.end(), batch.path) == paths.end())
                paths.push_back(batch.path);
        return paths;
    }
    void run() override
    {
        const Resource turn(*this);
        (void)checkpoint(jobs::point::save_begin); // never let go: it finishes
        std::size_t from = 0;
        while (from < batches.size())
        {
            auto to = from + 1;
            while (to < batches.size() && batches[to].path == batches[from].path &&
                   batches[to].source == batches[from].source)
                ++to;
            const CacheTurn held(
                gate, batches[from].path, [] { return false; }, CacheGate::Use::write);
            (void)checkpoint(jobs::point::batch); // inside the write turn
            const auto written = write({batches.begin() + static_cast<std::ptrdiff_t>(from),
                                        batches.begin() + static_cast<std::ptrdiff_t>(to)});
            ok.insert(ok.end(), written.begin(), written.end());
            from = to;
        }
    }
    // Batches of one file and source, on one connection.
    static std::vector<bool> write(std::span<const CheckBatch> group)
    {
        std::vector<bool> ok(group.size(), false);
        CheckStore store;
        if (group.empty() || !store.open(group.front().path, group.front().source))
            return ok;
        for (std::size_t i = 0; i < group.size(); ++i)
        {
            bool saved = true;
            for (const auto &row : group[i].rows)
                if (saved)
                    saved = store.save(row.channel, row.fingerprint, row.result, row.now);
            ok[i] = store.flush() && saved; // what was saved before a refusal is kept, as before
        }
        return ok;
    }
};
void Model::queue_check_rows(bool opening)
{
    if (!opening && check_rows_.empty())
        return;
    check_batches_.push_back(
        {check_session_, opening, check_path_, check_source_, std::exchange(check_rows_, {})});
}
void Model::pump_check_flushes()
{
    if (check_flush_ && check_flush_->ended())
    {
        auto job = std::exchange(check_flush_, {});
        for (std::size_t i = 0; i < job->batches.size(); ++i)
        {
            const auto &batch = job->batches[i];
            const bool ok = job->ran() && i < job->ok.size() && job->ok[i];
            const bool current = batch.session == check_session_;
            if (current && batch.opening)
                check_opening_ = false;
            if (!ok && current && check_active_)
            {
                if (batch.opening)
                    announce(Level::error, NoticeCode::check_not_saved, {}, 4);
                cancel_source_check(ModelStatus::check_not_saved);
            }
            else if (!ok && current && check_message_ != ModelStatus::check_not_saved)
            {
                check_message_ = ModelStatus::check_not_saved; // the closing batch
                ++revision_;
            }
        }
        put_away(std::move(job));
        if (checks_apply_due_) // waited for the file: the read its caller would have done
        {
            const jobs::KnownStall known(checks_apply_site_);
            load_source_checks(checks_apply_site_);
            if (!checks_apply_due_)
            {
                mark_visibility();
                recount_groups();
                rebuild_visible();
            }
        }
    }
    if (check_flush_ || check_batches_.empty())
        return;
    std::vector<CheckBatch> batches(std::make_move_iterator(check_batches_.begin()),
                                    std::make_move_iterator(check_batches_.end()));
    check_batches_.clear();
    check_flush_ = std::make_shared<CheckFlushJob>(std::move(batches), &cache_gate_);
    jobs_.run_now(check_flush_, check_flush_->files()); // past a storage hold too
}
void Model::write_check_batches()
{
    const jobs::AllowBlocking teardown("check batches");
    if (check_flush_ && check_flush_->ended() && !check_flush_->ran())
        for (auto it = check_flush_->batches.rbegin(); it != check_flush_->batches.rend(); ++it)
            check_batches_.push_front(std::move(*it));
    check_flush_.reset();
    queue_check_rows();
    for (const auto &batch : std::exchange(check_batches_, {}))
        (void)CheckFlushJob::write({&batch, 1});
}

void Model::cancel_source_check(ModelStatus reason)
{
    const bool was_active = check_active_;
    source_check_.stop(); // let go: it ends on its own thread
    queue_check_rows();   // written on a job; one that fails says so afterwards
    check_active_ = false;
    check_opening_ = false;
    check_channel_.clear();
    check_order_.clear();
    if (was_active)
    {
        check_message_ = reason;
        ++revision_;
    }
}
void Model::block_source_check(bool blocked)
{
    check_blocked_ = blocked;
    if (blocked)
        stop_probe(); // before a preview, multiview or share opens its own connection
    if (blocked && check_active_)
        cancel_source_check(ModelStatus::check_stopped_playback);
}
void Model::toggle_source_check()
{
    if (check_active_)
    {
        cancel_source_check();
        return;
    }
    if (!has_catalog() || refreshing() || pin_prompt() || home_waiting_ || recording() ||
        check_blocked_ || sleep_timer.sleeping())
    {
        announce(Level::warning, NoticeCode::check_unavailable, {}, 4);
        return;
    }
    stop_probe();
    check_source_ = source_check_identity();
    // The store is opened on a job first; the probes begin once it has.
    ++check_session_;
    check_path_ = paths().checks;
    check_rows_.clear();
    check_flushed_ = platform::unix_time();
    queue_check_rows(true);
    check_opening_ = true;
    check_order_.clear();
    for (unsigned i = 0; i < marks_.size(); ++i)
        if ((marks_[i] & 4u) == 0)
            check_order_.push_back(i);
    check_total_ = check_order_.size();
    check_cursor_ = check_passed_ = check_failed_ = check_skipped_ = 0;
    check_channel_.clear();
    check_message_ = ModelStatus::checking;
    check_next_ = 0;
    check_active_ = true;
    ++revision_;
}
void Model::load_source_checks(const char *site)
{
    if (!catalog_loaded_)
        return;
    // Under the caller's KnownStall: a source switch, a refresh taken in, back from playback.
    // While results are queued or a check_flush job writes them, applied once that has ended.
    const auto file = paths().checks;
    checks_apply_site_ = site;
    checks_apply_due_ = check_flush_ || !check_batches_.empty() || !cache_gate_.try_acquire(file);
    if (checks_apply_due_)
        return;
    {
        const jobs::DiskScope disk(jobs::Disk::bulk, "CheckStore::apply");
        CheckStore::apply(file, catalog_, source_check_identity());
    }
    cache_gate_.release(file);
}
void Model::poll_source_check()
{
    pump_check_flushes();
    if (!check_active_)
        return;
    if (check_source_ != source_check_identity() || refreshing() || pin_prompt() || recording() ||
        home_waiting_ || check_blocked_ || sleep_timer.sleeping())
    {
        cancel_source_check();
        return;
    }
    if (check_opening_)
        return;
    // Written at least every five seconds, as before.
    if (const auto now = platform::unix_time(); !check_rows_.empty() && now >= check_flushed_ + 5)
    {
        check_flushed_ = now;
        queue_check_rows();
    }
    const auto index = check_channel_.empty() ? iptv::Catalog::npos : catalog_.Find(check_channel_);
    const bool current = index < marks_.size() && (marks_[index] & 4u) == 0 &&
                         content_allowed(catalog_[index]) &&
                         check_fingerprint(catalog_[index]) == check_fingerprint_;
    if (source_check_.busy() && !current)
    {
        source_check_.stop();
        ++check_skipped_;
        check_channel_.clear();
        ++revision_;
    }
    ProbeResult result;
    if (source_check_.take(result))
    {
        if (result.outcome == ProbeOutcome::frame)
            ++check_passed_;
        else if (result.outcome == ProbeOutcome::missing)
            ++check_failed_;
        else
            ++check_skipped_;
        const auto now = platform::unix_time();
        // Only these are written (CheckStore::save); 32 or five seconds make a batch.
        if (current &&
            (result.outcome == ProbeOutcome::frame || result.outcome == ProbeOutcome::missing))
        {
            check_rows_.push_back({check_channel_, check_fingerprint_, result, now});
            if (check_rows_.size() >= 32 || now >= check_flushed_ + 5)
            {
                check_flushed_ = now;
                queue_check_rows();
            }
        }
        if (current &&
            (result.outcome == ProbeOutcome::frame || result.outcome == ProbeOutcome::missing) &&
            now > catalog_[index].playback_checked_unix)
        {
            catalog_.SetPlayback(index,
                                 result.outcome == ProbeOutcome::frame
                                     ? iptv::PlaybackStatus::playable
                                     : iptv::PlaybackStatus::failed,
                                 -result.http, now);
            if (hide_failed_ && result.outcome == ProbeOutcome::missing)
            {
                marks_[index] |= 4u;
                recount_groups();
                rebuild_visible();
            }
        }
        check_channel_.clear();
        check_next_ = platform::monotonic_us() + 1000000;
        ++revision_;
        if (result.outcome == ProbeOutcome::service)
        {
            cancel_source_check(ModelStatus::check_refused);
            return;
        }
    }
    if (source_check_.busy() || releasing() || platform::monotonic_us() < check_next_)
        return;
    while (check_cursor_ < check_order_.size())
    {
        const auto next = check_order_[check_cursor_++];
        if (next >= marks_.size() || (marks_[next] & 4u) != 0 || !content_allowed(catalog_[next]))
        {
            ++check_skipped_;
            ++revision_;
            continue;
        }
        const auto request = probe_request(catalog_[next].id);
        if (!request)
        {
            ++check_skipped_;
            ++revision_;
            continue;
        }
        check_channel_ = catalog_[next].id;
        check_fingerprint_ = check_fingerprint(catalog_[next]);
        if (!source_check_.start(*request))
        {
            cancel_source_check(ModelStatus::check_no_worker);
        }
        return;
    }
    cancel_source_check(ModelStatus::check_finished);
}
} // namespace ptv
