// ProsperoTV - When the Model's background jobs may start, and what stops them.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"

namespace ptv
{
namespace
{
// The network's order (Model::network_free): the channel list, an episode for Home, On Demand,
// search, the guide, the address checks; the rest after them.
std::uint32_t rank(jobs::JobClass job_class)
{
    using jobs::JobClass;
    switch (job_class)
    {
    case JobClass::channels:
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

jobs::Admit Model::admit(const jobs::Job &job, const jobs::View &view)
{
    using jobs::Admit;
    using jobs::JobClass;
    switch (job.job_class())
    {
    case JobClass::address_check:
        // poll_probe's gate before the scheduler: a queued check holds nothing back. One let go
        // is reported first (reap_probe), or next_probe() could hand out its address again.
        // TODO(1g): the recording term (recording(), in probe_wanted) gains
        // view.queued(JobClass::recording) once the recording is a job.
        return probe_wanted() || !probe_retired_.empty() || !network_free() || !lists_idle() ||
                       vod_refetching_ >= 0 || !library_.ready()
                   ? Admit::wait
                   : Admit::start;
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
    // poll_probe's stop: anything asked for stops the check.
    return job.job_class() == jobs::JobClass::address_check && probe_wanted();
}

std::uint32_t Model::order(const jobs::Job &job) const
{
    std::uint32_t position = 0xffffu;
    for (std::size_t i = 0; i < sources_.size(); ++i)
        if (sources_[i].id == job.source())
            position = static_cast<std::uint32_t>(i);
    return rank(job.job_class()) << 16 | position;
}
} // namespace ptv
