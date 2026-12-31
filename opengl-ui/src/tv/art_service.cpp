// ProsperoTV - The pictures in view: art jobs on the scheduler, textures within a budget.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/art_service.hpp"
#include "tv/diag.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"

#include <algorithm>
#include <utility>

namespace ptv
{
namespace
{
std::string key_of(std::string_view grp, ArtRole role)
{
    std::string key(grp);
    key += '\x1f';
    key += static_cast<char>('0' + static_cast<int>(role));
    return key;
}
static_assert(ArtService::kJobs == jobs::kArtJobs && ArtService::kLiveJobs == jobs::kArtLiveJobs);

// 0 focused, 1 visible, 2 prefetch; lower first.
int rank_of(ArtPriority priority)
{
    return static_cast<int>(priority);
}
std::size_t bytes_of(const DecodedArt &art)
{
    return art.pixels.rgba.size() + art.fill.rgba.size() + art.backdrop.rgba.size();
}
} // namespace

// What a job tries for one candidate. skip_rewrite: the rewrite is known to be missing.
struct ArtService::Plan
{
    std::string url, fetch_url;
    bool skip_rewrite = false;
};

// One candidate's attempts in order; decodes[i]: attempt i's, cancelled when not decoded.
struct ArtOutcome
{
    std::vector<ArtAttempt> attempts;
    std::vector<FetchClass> decodes;
};

// Shared by a job and the service; the job writes it before it ends, the service reads it
// after. What it holds is counted in `in_flight`.
struct ArtService::Slot
{
    // Reserves kJobReserveBytes until the job ends; then what it made.
    Slot(std::uint64_t generation, std::shared_ptr<std::atomic<std::size_t>> in_flight,
         std::shared_ptr<std::atomic<std::size_t>> reserved)
        : generation(generation), in_flight(std::move(in_flight)), reserved(std::move(reserved))
    {
        hold(kJobReserveBytes);
    }
    ~Slot()
    {
        hold(0);
    }
    Slot(const Slot &) = delete;
    Slot &operator=(const Slot &) = delete;
    void hold(std::size_t bytes)
    {
        for (auto *counter : {in_flight.get(), reserved.get()})
            if (bytes > held)
                counter->fetch_add(bytes - held, std::memory_order_relaxed);
            else
                counter->fetch_sub(held - bytes, std::memory_order_relaxed);
        held = bytes;
    }
    const std::uint64_t generation;
    std::vector<ArtOutcome> outcomes; // one a candidate tried
    std::vector<ArtFailure> known;    // failures read from the disk
    DecodedArt art;
    bool ok = false;

  private:
    std::shared_ptr<std::atomic<std::size_t>> in_flight, reserved; // the service's, the scheduler's
    std::size_t held = 0;
};

struct ArtService::Job final : jobs::Job
{
    Job(ArtRole role, std::vector<Plan> plans, std::shared_ptr<Slot> slot,
        std::shared_ptr<ArtFetcher> fetcher, std::shared_ptr<ArtDiskPort> port, Fails fails)
        : jobs::Job(jobs::JobClass::art), role(role), plans(std::move(plans)),
          slot(std::move(slot)), fetcher(std::move(fetcher)), port(std::move(port)),
          fails(std::move(fails))
    {
    }
    const ArtRole role;
    const std::vector<Plan> plans;
    const std::shared_ptr<Slot> slot;
    const std::shared_ptr<ArtFetcher> fetcher;
    const std::shared_ptr<ArtDiskPort> port;
    Fails fails; // earlier jobs' failures, for the disk; given back if this one never runs

    bool decode(std::vector<std::uint8_t> &bytes, ArtOutcome &out, bool keep)
    {
        out.decodes.resize(out.attempts.size(), FetchClass::cancelled);
        if (out.attempts.back().fetch.cls != FetchClass::ok || !checkpoint("decode"))
            return false;
        DecodedArt art;
        // DecodeControl's caps must be the same for every role, or art_fail needs the role (and
        // a schema version bump).
        out.decodes.back() =
            decode_art(bytes, role, &art, nullptr, {[this] { return cancelled(); }});
        const bool ok = out.decodes.back() == FetchClass::ok;
        if (ok && keep && bytes.size() <= kArtCompressedMax)
            port->put(out.attempts.back().url, role, {ArtBlob::Kind::compressed, std::move(bytes)},
                      *this);
        else if (ok && keep)
        {
            // A large original: its pixels at the role's box, lent and taken back.
            ArtBlob blob{ArtBlob::Kind::rgba, std::move(art.pixels.rgba), art.pixels.width,
                         art.pixels.height,   art.facts.source_width,     art.facts.source_height};
            port->put(out.attempts.back().url, role, blob, *this);
            art.pixels.rgba = std::move(blob.bytes);
        }
        bytes = {};
        if (ok)
            slot->art = std::move(art);
        return ok;
    }
    bool from_port(const std::string &key, ArtOutcome &out)
    {
        auto blob = port->get(key, role, *this);
        if (!blob)
            return false;
        out.attempts = {{key, {FetchClass::ok, 200, true, true}}};
        if (blob->kind == ArtBlob::Kind::compressed)
            return decode(blob->bytes, out, false);
        // Pixels made for this role: the facts, fill and backdrop as a decode makes them.
        DecodedArt art;
        if (!checkpoint("decode") ||
            !derive_art({blob->width, blob->height, std::move(blob->bytes)}, role,
                        blob->source_width, blob->source_height, &art))
            return false;
        out.decodes = {FetchClass::ok};
        slot->art = std::move(art);
        return true;
    }
    // A failure the disk still holds for `key`.
    bool known_failed(const std::string &key, std::optional<FetchClass> *cls)
    {
        auto failed = port->failed(key, *this);
        if (!failed)
            return false;
        *cls = failed->cls;
        slot->known.push_back({key, *failed});
        return true;
    }
    bool attempt(const Plan &plan, ArtOutcome &out)
    {
        bool skip_rewrite = plan.skip_rewrite;
        std::optional<FetchClass> known;
        if (!skip_rewrite && plan.fetch_url != plan.url)
        {
            if (from_port(plan.fetch_url, out))
                return true;
            // A rewrite known to be missing: the original's own entry (3k's 404 rule).
            if (known_failed(plan.fetch_url, &known) && *known != FetchClass::not_found)
                return false;
            skip_rewrite = known.has_value();
        }
        if (skip_rewrite || plan.fetch_url == plan.url)
        {
            if (from_port(plan.url, out))
                return true;
            if (known_failed(plan.url, &known))
                return false;
        }
        if (!checkpoint("network.transfer"))
            return false;
        std::vector<std::uint8_t> bytes;
        out = {};
        out.attempts = fetch_art(*fetcher, plan.url, plan.fetch_url, skip_rewrite, &bytes,
                                 kArtJpegCap, &request());
        if (decode(bytes, out, true))
            return true;
        // Too large, or not decoding: the header still tries the row's size once.
        const auto &last = out.attempts.back();
        const auto decoded = out.decodes.back();
        const bool big = last.fetch.cls == FetchClass::too_large ||
                         decoded == FetchClass::too_large || decoded == FetchClass::decode_failed;
        const auto smaller = big ? art_smaller_url(last.url, role) : std::string();
        if (smaller.empty() || cancelled() ||
            std::any_of(out.attempts.begin(), out.attempts.end(),
                        [&](const ArtAttempt &tried) { return tried.url == smaller; }) ||
            !checkpoint("network.smaller"))
            return false;
        out.attempts.push_back(
            {smaller, fetch_image(*fetcher, smaller.c_str(), &bytes, kArtJpegCap, &request())});
        return decode(bytes, out, true);
    }
    void run() override
    {
        for (const auto &plan : plans)
        {
            if (cancelled())
                break;
            slot->outcomes.emplace_back();
            if (attempt(plan, slot->outcomes.back()))
            {
                slot->ok = true;
                break;
            }
        }
        slot->hold(slot->ok ? bytes_of(slot->art) : 0);
        // Earlier jobs' failures, in one write: the picture is ready when this ends.
        if (!fails.empty())
            port->fail_many(fails, *this);
        fails = {};
    }
    void release_results() override
    {
        slot->outcomes = {};
        slot->known = {};
        slot->art = {};
        slot->ok = false;
        slot->hold(0);
    }
};

ArtService::ArtService(std::size_t budget, std::size_t in_flight)
    : budget_(budget), in_flight_cap_(in_flight)
{
}
ArtService::~ArtService()
{
    clear();
    if (own_)
    {
        const jobs::AllowBlocking teardown("~ArtService");
        own_.reset();
    }
}
jobs::Scheduler &ArtService::jobs()
{
    if (jobs_)
        return *jobs_;
    if (!own_)
        own_ = std::make_unique<jobs::Scheduler>(nullptr);
    return *own_;
}
void ArtService::set_port(std::shared_ptr<ArtDiskPort> port)
{
    port_ = port ? std::move(port) : std::make_shared<NullArtPort>();
}
void ArtService::resume(Upload upload, Release release, jobs::Scheduler *jobs)
{
    if (upload_)
        suspend();
    upload_ = std::move(upload);
    release_ = std::move(release);
    jobs_ = jobs;
    fetcher_->set_suspended(false);
}
void ArtService::let_go_all()
{
    ++generation_;
    for (auto &flight : flights_)
    {
        jobs().cancel(flight.job);
        jobs().dispose(std::move(flight.job), true);
    }
    flights_.clear();
    ready_.clear();
}
void ArtService::suspend()
{
    let_go_all();
    for (auto it = entries_.begin(); it != entries_.end();)
    {
        auto &entry = it->second;
        release(entry);
        if (entry.rank > rank_of(ArtPriority::visible))
            drop_kept(entry); // only the pictures in view are kept
        it = entry.kept_bytes == 0 ? entries_.erase(it) : std::next(it);
    }
    wanted_.clear();
    order_.clear();
    missing_.clear();
    seen_.clear();
    const auto closing = platform::monotonic_us();
    fetcher_->set_suspended(true); // closes the idle connections, and those still lent later
    if (const auto took = (platform::monotonic_us() - closing) / 1000; took > 8)
        diag::log("[slow] art connections closed in %u ms", static_cast<unsigned>(took));
    upload_ = {};
    release_ = {};
    jobs_ = nullptr;
}
void ArtService::clear()
{
    if (!flights_.empty())
        let_go_all();
    ready_.clear();
    for (auto &[key, entry] : entries_)
        release(entry);
    entries_.clear();
    missing_.clear();
    seen_.clear();
    texture_bytes_ = kept_bytes_ = 0;
}
void ArtService::release(Entry &entry)
{
    for (auto *texture : {&entry.texture, &entry.fill, &entry.backdrop})
        if (texture->id != 0)
        {
            if (release_)
                release_(texture->id);
            *texture = {};
        }
    texture_bytes_ -= entry.bytes;
    entry.bytes = 0;
}
void ArtService::drop_kept(Entry &entry)
{
    kept_bytes_ -= entry.kept_bytes;
    entry.kept_bytes = 0;
    entry.kept = {};
}
std::size_t ArtService::bytes() const
{
    std::size_t total = texture_bytes_ + kept_bytes_ + in_flight_->load(std::memory_order_relaxed);
    for (const auto &ready : ready_)
        total += bytes_of(ready.art);
    return total;
}

ArtState ArtService::state(std::string_view grp, ArtRole role) const
{
    const auto key = key_of(grp, role);
    if (const auto found = entries_.find(key);
        found != entries_.end() && found->second.texture.id != 0)
        return {ArtState::Kind::ok,     found->second.texture,   found->second.fill,
                found->second.backdrop, found->second.facts,     found->second.candidate,
                found->second.fade_from_us};
    ArtState state;
    state.kind = missing_.contains(key) ? ArtState::Kind::missing : ArtState::Kind::waiting;
    return state;
}

void ArtService::want_each(const std::vector<ArtWant> &wants)
{
    std::vector<ArtCandidate> candidates;
    candidates.reserve(2 * wants.size());
    std::vector<std::size_t> first;
    first.reserve(wants.size() + 1);
    for (const auto &want : wants)
    {
        first.push_back(candidates.size());
        for (const auto *url : {&want.url, &want.fallback})
            if (!url->empty())
                candidates.push_back({*url});
    }
    first.push_back(candidates.size());
    std::vector<ArtRequest> requests;
    requests.reserve(wants.size());
    for (std::size_t i = 0; i < wants.size(); ++i)
        requests.push_back({wants[i].group(),
                            wants[i].role,
                            {candidates.data() + first[i], first[i + 1] - first[i]},
                            wants[i].priority});
    want(requests);
}

void ArtService::want(std::span<const ArtRequest> requests)
{
    if (!upload_ || !release_)
        return;
    const auto now = platform::unix_time();
    ++tick_;
    wanted_.clear();
    order_.clear();
    for (const auto &request : requests)
    {
        if (request.candidates.empty())
            continue;
        auto key = key_of(request.grp, request.role);
        const auto [at, added] = wanted_.try_emplace(
            key, Wanted{request.role,
                        request.priority,
                        {request.candidates.begin(), request.candidates.end()}});
        if (added)
            order_.push_back(std::move(key));
        else
            at->second.priority = std::min(at->second.priority, request.priority);
    }
    std::stable_sort(order_.begin(), order_.end(), [&](const auto &a, const auto &b)
                     { return wanted_.at(a).priority < wanted_.at(b).priority; });
    for (auto it = entries_.begin(); it != entries_.end();)
    {
        auto &entry = it->second;
        const auto found = wanted_.find(it->first);
        entry.rank = found != wanted_.end() ? rank_of(found->second.priority) : kUnwanted;
        if (found != wanted_.end())
            entry.used = tick_;
        else
            drop_kept(entry); // left the wanted set
        if (entry.texture.id == 0 && entry.kept_bytes == 0)
        {
            release(entry);
            it = entries_.erase(it);
        }
        else
            ++it;
    }
    std::erase_if(missing_, [&](const std::string &key) { return !wanted_.contains(key); });
    std::erase_if(seen_, [&](const auto &item) { return !wanted_.contains(item.first); });
    for (const auto &[key, wanted] : wanted_)
        if (rank_of(wanted.priority) <= rank_of(ArtPriority::visible))
        {
            const auto entry = entries_.find(key);
            if (entry == entries_.end() || entry->second.texture.id == 0)
                seen_.try_emplace(key, tick_);
        }
    collect(now);
    upload();
    start(now);
}

void ArtService::collect(std::uint64_t now)
{
    for (auto it = flights_.begin(); it != flights_.end();)
    {
        auto &job = it->job;
        if (job->ended())
        {
            // Let go: cut by close(), not tried.
            if (!job->let_go() && job->slot->generation == generation_)
                finish(it->key, *job, now);
        }
        else if (!job->let_go()) // else cut by close()
        {
            if (wanted_.contains(it->key))
            {
                ++it;
                continue;
            }
            jobs().cancel(job); // out of the wanted set
        }
        jobs().dispose(std::move(job), true);
        it = flights_.erase(it);
    }
    std::erase_if(ready_, [&](const Ready &ready) { return !wanted_.contains(ready.key); });
}

void ArtService::finish(const std::string &key, const Job &job, std::uint64_t now)
{
    Slot &slot = *job.slot;
    for (const auto &[url, fail] : slot.known)
        failures_.remember(url, fail.cls, fail.until, fail.count, fail.source);
    // A failure kept on disk goes with the next job.
    const auto persist = [&](const std::string &url)
    {
        const auto *entry = failures_.find(url);
        if (!entry || !NegativeCache::persists(entry->cls))
            return;
        if (pending_fails_.size() >= kPendingFails)
            pending_fails_.erase(pending_fails_.begin());
        pending_fails_.push_back({url, {entry->cls, entry->until, entry->failures, entry->source}});
    };
    for (const auto &outcome : slot.outcomes)
        for (std::size_t i = 0; i < outcome.attempts.size(); ++i)
        {
            const auto &attempt = outcome.attempts[i];
            const auto decoded =
                i < outcome.decodes.size() ? outcome.decodes[i] : FetchClass::cancelled;
            if (attempt.fetch.cls != FetchClass::ok)
                failures_.record(attempt.url, attempt.fetch, now);
            else if (decoded == FetchClass::cancelled || decoded == FetchClass::ok)
                continue; // shown, or let go before its decode: nothing is known
            else if (decoded == FetchClass::too_large)
                failures_.record(attempt.url, FetchClass::too_large, now);
            else
            {
                // With no Content-Length a cut-short body looks the same: once, transient.
                const auto *before = failures_.find(attempt.url);
                const bool again = before && before->cls == FetchClass::transient;
                failures_.record(attempt.url,
                                 attempt.fetch.sized || again ? FetchClass::decode_failed
                                                              : FetchClass::transient,
                                 now);
            }
            persist(attempt.url);
        }
    if (!slot.ok || slot.art.pixels.rgba.empty())
        return;
    // One outcome per plan tried, the last one the picture's.
    if (slot.outcomes.empty() || slot.outcomes.size() > job.plans.size())
    {
        diag::log("art: %zu outcomes for %zu plans", slot.outcomes.size(), job.plans.size());
        return;
    }
    failures_.forget(slot.outcomes.back().attempts.back().url);
    // Which candidate it is: the plan that served it, among those asked for.
    unsigned candidate = 0;
    if (const auto wanted = wanted_.find(key); wanted != wanted_.end())
    {
        const auto &url = job.plans[slot.outcomes.size() - 1].url;
        const auto &all = wanted->second.candidates;
        const auto at = std::find_if(all.begin(), all.end(),
                                     [&](const ArtCandidate &c) { return c.url == url; });
        if (at != all.end())
            candidate = static_cast<unsigned>(at - all.begin());
    }
    ready_.push_back({key, std::move(slot.art), candidate});
    slot.art = {};
    slot.hold(0);
}

bool ArtService::make_way(int rank)
{
    auto lowest = flights_.end();
    int worst = rank;
    for (auto it = flights_.begin(); it != flights_.end(); ++it)
    {
        const auto wanted = wanted_.find(it->key);
        const int its = wanted != wanted_.end() ? rank_of(wanted->second.priority) : kUnwanted;
        if (!it->job->ended() && !it->job->let_go() && its > worst)
        {
            worst = its;
            lowest = it;
        }
    }
    if (lowest == flights_.end())
        return false;
    jobs().cancel(lowest->job);
    jobs().dispose(std::move(lowest->job), true);
    flights_.erase(lowest);
    return true;
}

std::string episode_group(std::string_view id, std::string_view own, std::string_view fallback)
{
    if (own.empty() || fallback.empty())
        return std::string(own.empty() ? fallback : own);
    std::string group = "episode:";
    group.append(id).append("\n").append(own).append("\n").append(fallback);
    return group;
}

ArtWant group_want(std::string_view group, ArtRole role, ArtPriority priority)
{
    constexpr std::string_view kEpisode = "episode:";
    if (group.starts_with(kEpisode))
    {
        const auto own = group.find('\n');
        const auto fallback = own == std::string_view::npos ? own : group.find('\n', own + 1);
        if (fallback != std::string_view::npos)
        {
            ArtWant want(std::string(group.substr(own + 1, fallback - own - 1)), role, priority);
            want.grp = std::string(group);
            want.fallback = std::string(group.substr(fallback + 1));
            return want;
        }
    }
    return ArtWant(std::string(group), role, priority);
}

// Full, with nothing ranked below `rank` to push out: a job now would only wait.
bool ArtService::room_possible(int rank) const
{
    return texture_bytes_ + kept_bytes_ < budget_ ||
           std::any_of(entries_.begin(), entries_.end(),
                       [&](const auto &entry) { return entry.second.rank > rank; });
}
bool ArtService::room(std::size_t need, int rank, const std::string &except, bool apply)
{
    const auto over = [&] { return texture_bytes_ + kept_bytes_ + need > budget_; };
    if (!apply)
    {
        std::size_t free =
            budget_ > texture_bytes_ + kept_bytes_ ? budget_ - texture_bytes_ - kept_bytes_ : 0;
        for (const auto &[key, entry] : entries_)
            if (entry.rank > rank && key != except)
                free += entry.bytes + entry.kept_bytes;
        return free >= need;
    }
    while (over())
    {
        // Kept pixels first: the lowest rank, then the oldest copy.
        auto copy = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->second.rank > rank && it->first != except && it->second.kept_bytes != 0 &&
                (copy == entries_.end() || it->second.rank > copy->second.rank ||
                 (it->second.rank == copy->second.rank &&
                  it->second.kept_at < copy->second.kept_at)))
                copy = it;
        if (copy != entries_.end())
        {
            drop_kept(copy->second);
            if (copy->second.texture.id == 0)
            {
                release(copy->second);
                entries_.erase(copy);
            }
            continue;
        }
        // Then textures: the lowest rank, then the least recently wanted.
        auto oldest = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (it->second.rank > rank && it->first != except &&
                (oldest == entries_.end() || it->second.rank > oldest->second.rank ||
                 (it->second.rank == oldest->second.rank && it->second.used < oldest->second.used)))
                oldest = it;
        if (oldest == entries_.end())
            return false;
        release(oldest->second);
        entries_.erase(oldest);
    }
    return true;
}
bool ArtService::keep_room(std::size_t size, int rank, const std::string &except, bool apply)
{
    if (size > kKeepBytes)
        return false;
    // Older pixels of the same rank, but a prefetch never pushes out another's: the nearest
    // rows arrive first. Never pixels still to go back up (texture 0).
    const auto droppable = [&](const std::pair<const std::string, Entry> &item)
    {
        const auto &entry = item.second;
        return item.first != except && entry.kept_bytes != 0 && entry.texture.id != 0 &&
               (entry.rank > rank || (entry.rank == rank && rank < rank_of(ArtPriority::prefetch)));
    };
    if (!apply)
    {
        std::size_t free = kKeepBytes > kept_bytes_ ? kKeepBytes - kept_bytes_ : 0;
        for (const auto &item : entries_)
            if (droppable(item))
                free += item.second.kept_bytes;
        return free >= size;
    }
    while (kept_bytes_ + size > kKeepBytes)
    {
        auto oldest = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
            if (droppable(*it) &&
                (oldest == entries_.end() || it->second.rank > oldest->second.rank ||
                 (it->second.rank == oldest->second.rank &&
                  it->second.kept_at < oldest->second.kept_at)))
                oldest = it;
        if (oldest == entries_.end())
            return false;
        drop_kept(oldest->second); // its texture stays
    }
    return true;
}

void ArtService::upload()
{
    const auto now_us = platform::monotonic_us();
    unsigned count = 0;
    std::size_t sent = 0;
    for (const auto &key : order_)
    {
        const auto ready = std::find_if(ready_.begin(), ready_.end(),
                                        [&](const Ready &item) { return item.key == key; });
        auto kept = entries_.find(key);
        if (kept != entries_.end() &&
            (kept->second.texture.id != 0 || kept->second.kept_bytes == 0 ||
             now_us < kept->second.retry_us))
            kept = entries_.end();
        if (ready == ready_.end() && kept == entries_.end())
            continue;
        // A picture kept across playback, or one that failed to upload, has its pixels here.
        const bool restore = ready == ready_.end();
        DecodedArt &art = restore ? kept->second.kept : ready->art;
        const auto size = bytes_of(art);
        const auto most = restore ? kRestoresPerFrame : kUploadsPerFrame;
        const auto most_bytes = restore ? kRestoreBytesPerFrame : kUploadBytesPerFrame;
        if (count >= most || (count > 0 && sent + size > most_bytes))
            continue;
        const int rank = rank_of(wanted_.at(key).priority);
        bool copy = restore;
        if (!restore)
        {
            // A copy for after playback if there is room for both; else the texture alone.
            copy = keep_room(size, rank, key, false) && room(2 * size, rank, key, false);
            if (copy)
                copy = keep_room(size, rank, key, true) && room(2 * size, rank, key, true);
            if (!copy && !room(size, rank, key, true))
                continue; // nothing below it to push out: it waits
        }
        else if (!room(size, rank, key, true))
            continue;
        auto &entry = entries_[key];
        release(entry); // what a failed upload left
        entry.rank = rank;
        entry.used = tick_;
        ++count;
        sent += size;
        DecodedArt fresh;
        if (!restore)
        {
            fresh = std::move(ready->art);
            entry.candidate = ready->candidate;
            ready_.erase(ready);
        }
        const DecodedArt &shown = restore ? entry.kept : fresh;
        const auto id = upload_(shown.pixels);
        if (id != 0)
        {
            entry.retry_us = 0;
            entry.texture = {id, shown.pixels.width, shown.pixels.height};
            if (!shown.fill.rgba.empty())
                entry.fill = {upload_(shown.fill), shown.fill.width, shown.fill.height};
            if (!shown.backdrop.rgba.empty())
                entry.backdrop = {upload_(shown.backdrop), shown.backdrop.width,
                                  shown.backdrop.height};
            entry.facts = shown.facts;
            entry.bytes = size;
            texture_bytes_ += size;
            // Waited for in view since an earlier frame: it fades in. Kept or ahead: at once.
            const auto seen = seen_.find(key);
            entry.fade_from_us =
                !restore && seen != seen_.end() && seen->second < tick_ ? now_us : 0;
            if (seen != seen_.end())
                seen_.erase(seen);
        }
        else
            entry.retry_us = now_us + kUploadRetryUs; // tried again from its pixels
        // A failed upload keeps its pixels to try again: past kKeepBytes for this one alone.
        if (!restore && id == 0 && !copy)
            (void)keep_room(size, rank, key, true);
        if (!restore && (copy || id == 0))
        {
            entry.kept = std::move(fresh);
            entry.kept_bytes = size;
            entry.kept_at = tick_;
            kept_bytes_ += size;
        }
    }
}

std::vector<ArtService::Plan> ArtService::plans(const Wanted &wanted, std::uint64_t now)
{
    std::vector<Plan> plans;
    for (const auto &candidate : wanted.candidates)
    {
        const auto &url = candidate.url;
        if (url.empty() || url.size() > iptv::http::kMaxUrlBytes ||
            !iptv::http::IsSupportedPlaylistUrl(url.c_str()))
            continue;
        // A rewrite known to be missing goes straight to the original's own entry.
        auto fetch_url = art_fetch_url(url, wanted.role);
        // A header still that failed at its size asks for the row's meanwhile; a missing one
        // goes back to the address asked for (below).
        if (const auto failed = failures_.blocked(fetch_url, now);
            failed && *failed != FetchClass::not_found)
            if (auto smaller = art_smaller_url(fetch_url, wanted.role); !smaller.empty())
                fetch_url = std::move(smaller);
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
        plans.push_back({url, std::move(fetch_url), skip_rewrite});
    }
    return plans;
}

void ArtService::start(std::uint64_t now)
{
    auto &scheduler = jobs();
    // Pictures waiting for room do not hold a job back, but count against the in-flight cap.
    std::size_t waiting = 0;
    for (const auto &ready : ready_)
        waiting += bytes_of(ready.art);
    for (const auto &key : order_)
    {
        if (entries_.contains(key) ||
            std::any_of(flights_.begin(), flights_.end(),
                        [&](const Flight &flight) { return flight.key == key; }) ||
            std::any_of(ready_.begin(), ready_.end(),
                        [&](const Ready &ready) { return ready.key == key; }))
            continue;
        const auto &wanted = wanted_.at(key);
        auto plans = this->plans(wanted, now);
        if (plans.empty())
        {
            missing_.insert(key);
            continue;
        }
        missing_.erase(key);
        // What is on screen first: a look-ahead job makes way (it is asked for again later).
        if (flights_.size() >= kJobs && rank_of(wanted.priority) <= rank_of(ArtPriority::visible))
            make_way(rank_of(wanted.priority));
        // Let-go jobs do not count against kJobs, so a new focus never waits behind them.
        if (platform::monotonic_us() < held_until_us_ || flights_.size() >= kJobs ||
            flights_.size() + scheduler.view().stopping(jobs::JobClass::art) >= kLiveJobs ||
            in_flight_->load(std::memory_order_relaxed) + waiting + kJobReserveBytes >
                in_flight_cap_ ||
            !scheduler.admits(jobs::JobClass::art) || !room_possible(rank_of(wanted.priority)))
            continue; // only what is missing is found out
        auto job = std::make_shared<Job>(
            wanted.role, std::move(plans),
            std::make_shared<Slot>(generation_, in_flight_, scheduler.reserve_counter()), fetcher_,
            port_, std::exchange(pending_fails_, {}));
        scheduler.submit(job);
        scheduler.admit_now(job);
        if (!job->running() && !job->ended())
        {
            scheduler.cancel(job); // not let in: nothing starts for a second
            held_until_us_ = platform::monotonic_us() + 1000000;
        }
        if (job->ended() && !job->ran())
        {
            pending_fails_ = std::move(job->fails); // for the next one
            scheduler.dispose(std::move(job), true);
        }
        else
            flights_.push_back({key, std::move(job)});
    }
}
} // namespace ptv
