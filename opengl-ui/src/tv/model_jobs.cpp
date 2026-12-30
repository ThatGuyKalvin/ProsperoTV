// ProsperoTV - When the Model's background jobs may start, and what stops them.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"

namespace ptv
{
namespace
{
// The network's order (Model::network_free): the channel list, an episode for Home, On Demand,
// search, the guide, the address checks; the rest after them. Both search libraries share a
// rank: films before shows is library_turn's. A library's details, reads and flushes take its
// rank (Model::order).
std::uint32_t rank(jobs::JobClass job_class)
{
    using jobs::JobClass;
    switch (job_class)
    {
    case JobClass::channels:
    case JobClass::source_open:
        return 0;
    case JobClass::home_episode:
        return 1;
    case JobClass::on_demand:
        return 2;
    case JobClass::search:
        return 3;
    case JobClass::guide:
        return 4;
    case JobClass::address_check:
        return 5;
    default:
        return 6;
    }
}
} // namespace

const VodLibrary *Model::library_of(const void *tag) const
{
    for (const auto *library : {&vod_, &home_series_, &search_movies_, &search_shows_})
        if (library == tag)
            return library;
    return nullptr;
}

// poll_libraries' turns: Home's episodes first, then On Demand, then a search or the refetch,
// films before shows; each behind what is asked for before it.
bool Model::library_turn(const VodLibrary &library) const
{
    if (&library == &home_series_)
        return home_waiting_; // polled only then (poll_home_playback)
    if (&library == &vod_)
        return !home_waiting_;
    const bool behind = home_waiting_ || vod_.requested();
    if (&library == &search_movies_)
        return !behind && (searching_ || vod_overview_ ||
                           vod_refetching_ == static_cast<int>(VodKind::movies));
    return !behind && !search_movies_.requested() &&
           (searching_ || vod_overview_ || vod_refetching_ == static_cast<int>(VodKind::series));
}

jobs::Admit Model::admit(const jobs::Job &job, const jobs::View &view)
{
    using jobs::Admit;
    using jobs::JobClass;
    switch (job.job_class())
    {
    case JobClass::home_episode:
    case JobClass::on_demand:
    case JobClass::search:
    case JobClass::details:
    {
        // poll_libraries' can_fetch: its turn and the network free of all but its own; and
        // can_download for a long list: no other library's is on its way. VodLibrary::poll's
        // free-worker gate too, as a free can begin between it and this.
        const auto *library = library_of(job.tag());
        if (library == nullptr)
            return Admit::start;
        const bool idle = job.job_class() == JobClass::details || !vod_needs_idle_lists(job) ||
                          lists_idle(library);
        return !view.freeing() && library_turn(*library) && network_free(library) && idle
                   ? Admit::start
                   : Admit::wait;
    }
    case JobClass::list_read:
    case JobClass::flush:
        // VodLibrary::poll's own rules, as it queued them: the free worker, one read at a
        // time, a flush only with its file free.
        return Admit::start;
    case JobClass::channels:
        // start_refresh's wait (reap_workers): every worker let go has left the network and its
        // memory, and one download at a time. A preview, a picture, the portal link or sharing
        // let go holds neither, so is not waited for.
        return view.running(JobClass::channels) + view.running(JobClass::source_open) == 0 &&
                       view.stopping_with(&jobs::ClassInfo::network_slot) +
                               view.stopping_with(&jobs::ClassInfo::big_results) ==
                           0 &&
                       !view.freeing_big() && !vod_.retiring() && !home_series_.retiring() &&
                       !search_movies_.retiring() && !search_shows_.retiring() &&
                       guide_retired_.empty() && probe_retired_.empty()
                   ? Admit::start
                   : Admit::wait;
    case JobClass::source_open:
        // It shares the refresh's place: one whole channel list is built at a time, those being
        // freed included. A download let go can linger on a silent server, a refresh's or an On
        // Demand list's: a source is not kept from the screen by it. A row's files are not read
        // while they are being deleted.
        return view.running(JobClass::channels) + view.running(JobClass::source_open) +
                               view.stopping(JobClass::source_open) +
                               view.stopping_off_network(JobClass::channels) ==
                           0 &&
                       !view.freeing_big() &&
                       view.holding(JobClass::remove_files, job.files().front()) == 0
                   ? Admit::start
                   : Admit::wait;
    case JobClass::guide:
        // poll()'s gate before poll_guide: a guide asked for waited for it.
        if (home_waiting_ || vod_.busy() || vod_.requested() || search_busy() || search_pending())
            return Admit::wait;
        // refresh_guide's refusals, as it began. probe_busy() as the pass sees it: the probe is
        // the one address check.
        if (refreshing() || view.running(JobClass::address_check) != 0 || !has_catalog())
            return Admit::drop;
        // guide_requested_: it began once the one let go had left the network.
        return network_free() && view.stopping(JobClass::guide) == 0 && guide_retired_.empty()
                   ? Admit::start
                   : Admit::wait;
    case JobClass::guide_load:
        // M1: the saved guide is read from its file once no list or search is wanted.
        return home_waiting_ || vod_.busy() || vod_.requested() || search_busy() || search_pending()
                   ? Admit::wait
                   : Admit::start;
    case JobClass::address_check:
        // poll_probe's gate before the scheduler: a queued check holds nothing back. One let go
        // is reported first (reap_probe), or next_probe() could hand out its address again.
        // recording() (in probe_wanted) is the Recorder's job queued or running.
        return probe_wanted() || !probe_retired_.empty() || !network_free() || !lists_idle() ||
                       vod_refetching_ >= 0 || !library_.ready()
                   ? Admit::wait
                   : Admit::start;
    case JobClass::recording:
        // poll_programme_jobs' releasing(): no address or source check is alive, so none holds
        // the one connection. A queued one waits for it.
        return view.running(JobClass::address_check) + view.stopping(JobClass::address_check) +
                           view.running(JobClass::source_check) +
                           view.stopping(JobClass::source_check) ==
                       0
                   ? Admit::start
                   : Admit::wait;
    case JobClass::remove_files:
        // Nothing alive has a file of the source, a refresh let go before its save included.
        return view.touching(job.files().front()) == 0 ? Admit::start : Admit::wait;
    case JobClass::source_check:
        // poll_source_check's releasing(), and one decoder at a time: a probe or preview, let go
        // or not, has ended first.
        return view.stopping(JobClass::address_check) == 0 &&
                       view.running(JobClass::source_check) +
                               view.stopping(JobClass::source_check) +
                               view.running(JobClass::preview) + view.stopping(JobClass::preview) ==
                           0
                   ? Admit::start
                   : Admit::wait;
    case JobClass::discovery:
        // poll_discovery's reap: one let go is waited for; this one is queued, never counted.
        return view.running(JobClass::discovery) + view.stopping(JobClass::discovery) == 0
                   ? Admit::start
                   : Admit::wait;
    default:
        return Admit::start;
    }
}

bool Model::cancel_running(const jobs::Job &job, const jobs::View &view)
{
    (void)view;
    switch (job.job_class())
    {
    case jobs::JobClass::address_check:
        // poll_probe's stop: anything asked for stops the check.
        return probe_wanted();
    case jobs::JobClass::guide:
        // poll()'s stop_guide: a list or a search is wanted, and no channel list is coming.
        // !refreshing() is kept as poll() has it, but cannot be false here: refresh() stops the
        // guide first, and admission drops one asked for while refreshing.
        return (home_waiting_ || vod_.requested() || search_pending()) && !refreshing();
    default:
        return false;
    }
}

std::uint32_t Model::order(const jobs::Job &job) const
{
    std::uint32_t position = 0xffffu;
    for (std::size_t i = 0; i < sources_.size(); ++i)
        if (sources_[i].id == job.source())
            position = static_cast<std::uint32_t>(i);
    const auto *library = library_of(job.tag());
    return rank(library ? library->job_class() : job.job_class()) << 16 | position;
}
} // namespace ptv
