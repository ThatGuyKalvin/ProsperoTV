// ProsperoTV - Puts a source's saved list on screen once a job has read it.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/diag.hpp"
#include "tv/live_list.hpp"
#include "tv/model.hpp"
#include "tv/platform.hpp"
#include "tv/source_open.hpp"
#include <algorithm>

namespace ptv
{
void Model::begin_open(std::int64_t source, Opening::For reason)
{
    // An update asked for and not begun stays asked for: with this list, or once its own source
    // is chosen again.
    const bool queued = refresh_job_ && refresh_job_->queued();
    bool update = opening_ && opening_->source == source && opening_->refresh;
    const bool no_memory =
        std::exchange(list_unread_, iptv::StoreStatus::ok) == iptv::StoreStatus::out_of_memory;
    drop_open();
    drop_queued_refresh();
    if (source == selected_source_id_)
    {
        update |= queued || std::exchange(update_left_, false);
        if (no_memory && is_set_up(active_source_))
            set_lists_aside(); // they may have taken it; back once the read has ended
        else
            take_lists_back();
    }
    else
    {
        clear_home_playback(); // asked for before this choice
        if (catalog_loaded_)
        {
            update_left_ |= queued;
            set_lists_aside();
        }
        else
        {
            show_source(source); // nothing on screen to keep
            show_list(nullptr);
        }
    }
    if (source == selected_source_id_ && !is_set_up(active_source_))
    {
        take_lists_back();
        if (catalog_loaded_)
            show_list(nullptr);
        read_results(); // the rows' times alone
        return;
    }
    if (!catalog_loaded_)
    {
        catalog_failed_ = false;
        catalog_error_ = {};
        set_status(ModelStatus::loading, Level::busy);
    }
    opening_ = Opening{source, reason, update, {}, 0, 0, false, false};
    submit_open();
}
void Model::submit_open()
{
    put_away(std::exchange(opening_->job, {}));
    opening_->again_us = 0;
    const auto row = opening_->source;
    const auto *source = saved_source(row);
    const bool shown = row == selected_source_id_;
    if (source == nullptr && !shown)
    {
        leave_open();
        return;
    }
    const auto files =
        shown ? paths()
              : SourcePaths::of(cache_dir_, row, static_cast<iptv::SourceKind>(source->kind));
    auto job = std::make_shared<OpenJob>(row);
    job->file = files.catalog;
    job->source_id = shown ? source_id(active_source_) : source->fingerprint;
    job->results = result_files(row, job->source_id, files.checks);
    job->names = library_.channel_names(job->source_id);
    job->lists = list_files();
    opening_->newer = job->file == saved_after_close_;
    opening_->job = job;
    jobs_.submit(job, {job->file});
    jobs_.admit_now(std::move(job)); // at once, so it is on screen a frame or two later
}
// Nothing is opened in its place: the source shown stays.
void Model::leave_open()
{
    drop_open();
    take_lists_back();
}
void Model::drop_open()
{
    if (!opening_)
        return;
    reread_dropped_ |= opening_->source == selected_source_id_;
    put_away(std::move(opening_->job));
    opening_.reset();
}
bool Model::newer_list_saved() const
{
    return !saved_after_close_.empty() && saved_after_close_ == paths().catalog;
}
namespace
{
// A second, two and four after a job that did not start (no thread) or could not read its file.
std::uint64_t after_unrun(unsigned tries)
{
    return platform::monotonic_us() + (1000000ull << (tries - 1));
}
} // namespace
void Model::take_open()
{
    if (opening_ && opening_->again_us != 0 && platform::monotonic_us() >= opening_->again_us)
        submit_open();
    if (!opening_ || !opening_->job || !opening_->job->ended())
        return;
    auto job = std::exchange(opening_->job, {});
    const bool shown = opening_->source == selected_source_id_;
    const bool ended = job->ran() && job->finished;
    // Not read for memory or the drive: that takes no list off the screen, nor asks for a download.
    const bool failed = ended && unread(job->status);
    const auto status = job->status;
    const bool read = ended && !failed;
    const bool hopeless = failed && status == iptv::StoreStatus::too_large; // it stays so
    if (!read && !hopeless && ++opening_->tries <= kRereads)
    {
        const bool cut_short = job->ran() && !failed;
        put_away(std::move(job));
        if (cut_short)
            submit_open();
        else
            opening_->again_us = after_unrun(opening_->tries);
        return;
    }
    const auto opened = *std::exchange(opening_, std::nullopt);
    if (!shown)
        show_source(opened.source);
    // Given up: the list in memory stays. Without one, a list whose read never came to an end is
    // downloaded, as one that was never saved.
    if (read || !shown || !catalog_loaded_)
        show_list(read ? job.get() : nullptr);
    if (read && opened.newer)
        saved_after_close_.clear();
    diag::event("saved channel list %s: source=%lld channels=%u", read ? "shown" : "not read",
                static_cast<long long>(opened.source), channel_count());
    put_away(std::move(job));
    if (failed && status == iptv::StoreStatus::out_of_memory &&
        !shown) // the list that was on screen took it: read again without
    {
        begin_open(opened.source, opened.reason);
        if (opening_)
            opening_->refresh |= opened.refresh;
        return;
    }
    take_lists_back(); // those set aside for memory
    if (has_failure_)
        failure_.can_retry = catalog_.Find(failure_.channel_id) != iptv::Catalog::npos;
    next_job_check_ = 0; // a recording due may have waited for the list
    if (failed && !catalog_loaded_ && !opened.refresh && opened.reason != Opening::For::kind)
        say_unread(status, opened.again);
    else
        finish_open(opened.reason, opened.refresh);
    if (const auto after = std::exchange(after_open_, std::nullopt);
        after && !follow_search_result(after->result, after->item))
        notify(Level::warning, NoticeCode::home_channel_unavailable);
}
// The row's record, credentials and on-demand lists: everything keyed on the source shown.
void Model::show_source(std::int64_t source)
{
    const auto *record = saved_source(source);
    if (record == nullptr)
        return;
    const bool changed = source != selected_source_id_;
    select_source_record(SavedSource(*record));
    if (changed)
        provider_category_.clear();
}
// The source's saved list takes the place of what is shown; null: it has none.
void Model::show_list(OpenJob *opened)
{
    const diag::Section timed("frame: saved channel list shown");
    cancel_source_check(ModelStatus::check_stopped_source); // it goes by the old list's places
    stop_guide();
    drop_unsaved_guide();
    guide_ = {};
    guide_status_ = ModelStatus::none; // until this source's saved guide is read
    drop_guide_load();
    guide_reread_us_ = guide_unrun_ = 0;
    guide_read_after_save_ = false;
    guide_status_due_ = true;
    guide_settings_due_ = false; // the new list's guide is read with its own
    next_guide_check_ = 0;
    reread_dropped_ = false;
    drop_results();
    list_unread_ = iptv::StoreStatus::ok;
    if (!catalog_.empty())
        jobs_.dispose(std::make_shared<const std::pair<iptv::Catalog, CatalogIndex>>(
            std::move(catalog_), std::move(index_)));
    catalog_loaded_ = opened != nullptr && opened->status == iptv::StoreStatus::ok;
    catalog_ = catalog_loaded_ ? std::move(opened->list.catalog) : iptv::Catalog{};
    index_ = catalog_loaded_ ? std::move(opened->index) : CatalogIndex{};
    saved_unix_ = catalog_loaded_ ? opened->list.saved_unix : 0;
    playlist_cache_needs_refresh_ =
        catalog_loaded_ && active_source_ == iptv::SourceKind::Custom && opened->list.version < 6;
    if (opened != nullptr)
    {
        list_unix_ = std::move(opened->times);
        std::erase_if(list_unix_,
                      [&](const auto &row) { return saved_source(row.first) == nullptr; });
    }
    checks_apply_due_ = catalog_loaded_ && checks_unwritten();
    health_[selected_source_id_] =
        catalog_loaded_ ? (last_failure() ? SourceHealth::stale : SourceHealth::cached)
        : active_source_ != iptv::SourceKind::BuiltIn ? SourceHealth::saved
                                                      : SourceHealth::empty;
    if (catalog_loaded_)
        load_guide();
    adopt_catalog(true, catalog_loaded_ ? opened->names : ChannelNames{});
    if (catalog_loaded_ && !opened->checks_read && !checks_apply_due_)
        read_results(); // written since
}
// Its file may be whole, so nothing is downloaded unasked: it is read again at the next open, when
// its source is chosen, or by retry_list().
void Model::say_unread(iptv::StoreStatus why, bool again)
{
    const bool drive = why == iptv::StoreStatus::io_error;
    // The size stays as it is, and a drive that fails that often may never read the file: the next
    // try downloads, as nothing else could.
    if (why == iptv::StoreStatus::out_of_memory || (drive && !again))
        list_unread_ = why;
    health_[selected_source_id_] = SourceHealth::error;
    set_status(ModelStatus::no_channels, Level::error);
    const auto *source = saved_source(selected_source_id_);
    catalog_failed_ = true;
    catalog_error_ = say(ModelStatus::list_unread_why, {source ? source->name : std::string()},
                         {say(why == iptv::StoreStatus::out_of_memory ? ModelStatus::unread_memory
                              : why == iptv::StoreStatus::too_large ? ModelStatus::problem_too_large
                                                                    : ModelStatus::unread_drive)});
    set_source_text(say(ModelStatus::list_unread), catalog_error_);
}
// What is said of the list now shown, and its update when one is due.
void Model::finish_open(Opening::For reason, bool refresh_asked)
{
    const bool due = refresh_needed();
    switch (reason)
    {
    case Opening::For::menu:
        if (catalog_loaded_)
        {
            // A refresh that did not work before the restart still shows, as the row's line does.
            const auto failure = due ? std::nullopt : last_failure();
            set_status(ModelStatus::saved_copy, failure ? Level::warning : Level::ready);
            set_source_text(say(ModelStatus::showing_saved_copy),
                            say(failure ? *failure
                                : due   ? ModelStatus::copy_stale
                                        : ModelStatus::copy_fresh));
        }
        else
        {
            set_status(ModelStatus::loading, Level::busy);
            set_source_text(say(ModelStatus::downloading_list), say(ModelStatus::first_download));
        }
        break;
    case Opening::For::choice:
    {
        // After a refresh that did not work, the panel says so, as the row's state line does.
        const auto failure = catalog_loaded_ ? last_failure() : std::nullopt;
        const auto *source = saved_source(selected_source_id_);
        set_source_text(say(ModelStatus::verbatim, {source ? source->name : std::string()}),
                        say(failure           ? *failure
                            : catalog_loaded_ ? ModelStatus::showing_saved_list
                                              : ModelStatus::downloading_first));
        if (!due)
            set_status(ModelStatus::saved_copy, failure ? Level::warning : Level::ready);
        break;
    }
    case Opening::For::kind:
        say_using_kind();
        refresh_asked = true;
        break;
    }
    if (due || refresh_asked)
        refresh();
    if (reason == Opening::For::choice)
        warn_account_expiry();
}

// ---- what was found out about the list shown ----

ResultFiles Model::result_files(std::int64_t row, std::uint64_t source, const std::string &checks)
{
    return {path("prosperotv-playback-history.sqlite3"), checks, source,
            check_identity(row, source), &cache_gate_};
}
void Model::drop_results()
{
    put_away(std::exchange(results_job_, {}));
    results_tries_ = 0;
    results_again_us_ = 0;
}
void Model::read_results()
{
    drop_results();
    submit_results();
}
void Model::submit_results()
{
    results_again_us_ = 0;
    auto job = std::make_shared<ResultsJob>(selected_source_id_);
    std::vector<std::string> files;
    if (catalog_loaded_)
    {
        job->files = result_files(selected_source_id_, catalog_.source_id, paths().checks);
        files.push_back(job->files.checks);
    }
    else
        job->lists = list_files();
    results_job_ = job;
    jobs_.submit(std::move(job), std::move(files)); // let in by the next poll, in its turn
}
void Model::take_results()
{
    if (results_again_us_ != 0 && platform::monotonic_us() >= results_again_us_)
        submit_results();
    if (!results_job_ || !results_job_->ended())
        return;
    auto job = std::exchange(results_job_, {});
    const bool read = job->ran() && job->finished;
    if (!read || job->history_unread)
    {
        const bool last = ++results_tries_ > kRereads;
        if (last)
            diag::log("[jobs] playback results not read");
        if (!last || !read)
        {
            const bool cut_short = job->ran() && !read;
            put_away(std::move(job));
            if (last)
                return;
            if (cut_short)
                submit_results();
            else
                results_again_us_ = after_unrun(results_tries_);
            return;
        }
        // The last time: what else was read is shown.
    }
    if (!job->lists.empty())
    {
        list_unix_ = std::move(job->times);
        std::erase_if(list_unix_,
                      [&](const auto &row) { return saved_source(row.first) == nullptr; });
        ++revision_;
    }
    if (catalog_loaded_ && !job->files.history.empty() && job->files.source == catalog_.source_id)
    {
        const auto changed = apply_playback_results(job->played, catalog_) +
                             CheckStore::apply(job->checked, catalog_);
        if (changed != 0)
        {
            mark_visibility();
            recount_groups();
            rebuild_visible();
        }
    }
    put_away(std::move(job));
}
} // namespace ptv
