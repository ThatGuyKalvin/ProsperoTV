// ProsperoTV - One query across active and saved source catalogs.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"
#include "tv/diag.hpp"
#include "tv/category_path.hpp"
#include "tv/local_tv.hpp"
#include "tv/platform.hpp"
#include "iptv_store.h"
#include <algorithm>
#include <iterator>

namespace ptv
{
void Model::begin_search()
{
    const diag::Section timed("frame: search opened");
    if (searching_)
        return;
    searching_ = true;
    vod_.drop_parked(); // room for the lists a search needs
    search_movies_.configure_like(vod_);
    search_shows_.configure_like(vod_);
    search_movies_.select(VodKind::movies);
    search_shows_.select(VodKind::series);
    if (!provider_category_.empty() && group_ != Group::favorites)
        rebuild_visible(); // without Live TV's category chip while Search is open
}
void Model::end_search()
{
    const diag::Section timed("frame: search closed");
    searching_ = false;
    stop_discovery();
    leave_search_lists();
    // A search left on replaces Live TV's category chip; with nothing searched it comes back.
    if (!provider_category_.empty() && group_ != Group::favorites)
    {
        if (narrowed())
            provider_category_.clear();
        rebuild_visible();
    }
}
// Nobody looks at the two lists now: the counts are enough, or nothing at all. A download on
// its way goes on for its counts and the cache, as a refetch that anything asked for stops.
void Model::leave_search_lists()
{
    if (searching_)
        return;
    if (vod_overview_)
    {
        search_movies_.select_counts(VodKind::movies);
        search_shows_.select_counts(VodKind::series);
        return;
    }
    for (auto *library : {&search_movies_, &search_shows_})
        if (library->downloading())
        {
            library->select_counts(library->kind());
            vod_refetching_ = static_cast<int>(library->kind());
        }
        else
            library->stop();
}
// For a source refreshed or left, whose lists are of no more use.
void Model::stop_search_lists()
{
    set_vod_overview(false);
    end_search();
    search_movies_.stop();
    search_shows_.stop();
    vod_refetching_ = -1;
}
void Model::set_vod_overview(bool active, bool force)
{
    if (active == vod_overview_ && !force)
        return;
    vod_overview_ = active;
    if (!active)
    {
        leave_search_lists();
        return;
    }
    if (!searching_ || force)
    {
        // The browser may have refreshed a shared cache: read the summaries again.
        search_movies_.configure_like(vod_, true);
        search_shows_.configure_like(vod_, true);
        if (searching_)
        {
            search_movies_.select(VodKind::movies, {}, force);
            search_shows_.select(VodKind::series, {}, force);
        }
        else
        {
            search_movies_.select_counts(VodKind::movies, force);
            search_shows_.select_counts(VodKind::series, force);
        }
    }
}
Model::VodNarrowing Model::vod_narrowed(VodKind kind) const
{
    VodNarrowing result;
    if (!vod_.available())
        return result;
    // Titles in all, those the parental rules allow, and those the viewer has not hidden too.
    std::uint64_t total = 0, permitted = 0, shown = 0;
    const auto &library = kind == VodKind::movies ? search_movies_ : search_shows_;
    if (library.summary().valid)
        for (const auto &category : library.summary().categories)
        {
            iptv::ChannelView view{};
            view.group_title = category.name;
            view.media_kind =
                kind == VodKind::movies ? iptv::MediaKind::movie : iptv::MediaKind::episode;
            std::uint64_t allowed = content_allowed(view) ? category.titles - category.adult : 0;
            view.adult = true;
            if (category.adult && content_allowed(view))
                allowed += category.adult;
            total += category.titles;
            permitted += allowed;
            if (!category_hidden(category.name))
                shown += allowed;
        }
    else if (library.loaded())
        for (const auto item : library.catalog())
        {
            ++total;
            permitted += content_allowed(item) ? 1 : 0;
            shown += search_vod_allowed(item) ? 1 : 0;
        }
    result.parental = permitted < total;
    result.viewer = shown < permitted;
    return result;
}
std::optional<unsigned> Model::vod_count(VodKind kind) const
{
    if (!vod_.available())
        return 0;
    if (active_source_ == iptv::SourceKind::Custom && !has_catalog())
        return std::nullopt;
    const auto &library = kind == VodKind::movies ? search_movies_ : search_shows_;
    if (library.summary().valid)
    {
        // Hidden categories and the parental rules apply per category.
        unsigned count = 0;
        for (const auto &category : library.summary().categories)
        {
            if (category_hidden(category.name))
                continue;
            iptv::ChannelView view{};
            view.group_title = category.name;
            view.media_kind =
                kind == VodKind::movies ? iptv::MediaKind::movie : iptv::MediaKind::episode;
            if (content_allowed(view))
                count += category.titles - category.adult;
            view.adult = true;
            if (category.adult && content_allowed(view))
                count += category.adult;
        }
        return count;
    }
    if (!library.loaded())
        return std::nullopt;
    unsigned count = 0;
    for (const auto item : library.catalog())
        if (search_vod_allowed(item))
            ++count;
    return count;
}
void Model::refresh_counts(bool inspect)
{
    counts_.channels = 0;
    for (const auto channel : catalog_)
        if (channel.media_kind == iptv::MediaKind::live)
            ++counts_.channels;
    if (!vod_.available() || active_source_ == iptv::SourceKind::Custom)
    {
        drop_count(VodKind::movies); // no list files: nothing to count later
        drop_count(VodKind::series);
    }
    if (!vod_.available())
    {
        counts_.movies.reset();
        counts_.shows.reset();
        return;
    }
    if (active_source_ == iptv::SourceKind::Custom)
    {
        unsigned movies = 0, shows = 0;
        VodLibrary::playlist_counts(catalog_, &movies, &shows);
        counts_.movies = movies;
        counts_.shows = shows;
        return;
    }
    if (!inspect)
        return; // the same source: every list saved since was counted then
    count_saved(VodKind::movies);
    count_saved(VodKind::series);
}
// A saved list's title count, without reading its rows, once no save holds the file.
struct Model::CountJob final : jobs::Job
{
    CountJob() : Job(jobs::JobClass::counts)
    {
    }
    std::string file;
    std::uint64_t source = 0;
    CacheGate *gate = nullptr;
    // The answer, read once ended. Not finished: cut short (a close, an interrupt), asked again.
    std::optional<unsigned> count;
    bool finished = false;
    void run() override
    {
        const Resource turn(*this);
        const CacheTurn held(gate, file, [this] { return cancelled() || interrupted(); });
        if (!held || !checkpoint(jobs::point::read_open) || interrupted())
            return;
        iptv::StoreReport report;
        std::uint64_t saved = 0;
        if (iptv::InspectCatalog(file, &report, &saved) == iptv::StoreStatus::ok &&
            report.catalog_version >= 5 && saved == source)
            count = static_cast<unsigned>(report.records);
        finished = true;
    }
};
// Xtream lists are counted from their saved files, so a long list is never read for it. Unknown
// until its job has ended.
void Model::count_saved(VodKind kind)
{
    drop_count(kind);
    (kind == VodKind::movies ? counts_.movies : counts_.shows).reset();
    auto job = std::make_shared<CountJob>();
    job->file = vod_.cache_file(kind);
    job->source = source_id(active_source_);
    job->gate = &cache_gate_;
    count_jobs_[static_cast<std::size_t>(kind)] = job;
    jobs_.submit(std::move(job), {vod_.cache_file(kind)});
}
void Model::drop_count(VodKind kind)
{
    put_away(std::exchange(count_jobs_[static_cast<std::size_t>(kind)], {}));
}
// Only a count of the list chosen now.
void Model::take_counts()
{
    for (const auto kind : {VodKind::movies, VodKind::series})
    {
        auto &job = count_jobs_[static_cast<std::size_t>(kind)];
        if (!job || !job->ended())
            continue;
        const bool current =
            job->file == vod_.cache_file(kind) && job->source == source_id(active_source_);
        if (current && (!job->ran() || !job->finished))
        {
            count_saved(kind); // cut short: not a count
            continue;
        }
        if (current)
        {
            (kind == VodKind::movies ? counts_.movies : counts_.shows) = job->count;
            ++revision_;
        }
        put_away(std::exchange(job, {}));
    }
}
// A list one library saved is counted, and old in every other that holds it.
void Model::take_saved_lists()
{
    VodLibrary *const libraries[] = {&vod_, &home_series_, &search_movies_, &search_shows_};
    for (auto *library : libraries)
        for (const auto &list : library->take_saved())
        {
            interrupted_saves_.erase(list.path);
            if (active_source_ != iptv::SourceKind::Xtream ||
                list.source_id != source_id(active_source_))
                continue;
            (list.kind == VodKind::movies ? counts_.movies : counts_.shows) = list.titles;
            drop_count(list.kind); // newer than what it reads
            saved_closing_[static_cast<std::size_t>(list.kind)] = true;
            for (auto *other : libraries)
                if (other != library)
                    other->invalidate(list.kind);
        }
}
bool Model::channel_visible(unsigned index) const
{
    return index < catalog_.size() && index < marks_.size() && !(marks_[index] & 4u) &&
           content_allowed(channel(index));
}
bool Model::search_vod_allowed(const iptv::ChannelView &item) const
{
    if (!content_allowed(item) || category_hidden(item.group_title))
        return false;
    for (const auto group : item.alternate_group_titles)
        if (category_hidden(group))
            return false;
    return true;
}
ModelStatus Model::search_empty() const
{
    if (query_.empty())
        return ModelStatus::search_prompt;
    if (refreshing() && !catalog_loaded_) // a list shown is searched while a newer one comes
        return ModelStatus::search_wait_channels;
    const auto pending = [](const VodLibrary &library)
    { return library.busy() || library.requested(); };
    const bool movies = pending(search_movies_), shows = pending(search_shows_);
    if (movies && shows)
        return ModelStatus::search_wait_both;
    if (movies)
        return ModelStatus::search_wait_films;
    if (shows)
        return ModelStatus::search_wait_shows;
    if (search_loading())
        return ModelStatus::search_wait_sources;
    if (guide_refreshing() || guide_load_)
        return ModelStatus::search_wait_guide;
    return ModelStatus::search_no_matches;
}

namespace
{
// The stored identity, never one derived from the address.
std::uint64_t saved_fingerprint(const SavedSource &source)
{
    return source.kind >= 1 && source.kind <= 5 ? source.fingerprint : 0;
}
} // namespace

// Its answer is not wanted any more; the scheduler lets it end.
void Model::stop_discovery()
{
    if (discovery_job_)
        jobs_.cancel(std::exchange(discovery_job_, {}));
    discovery_matches_.clear();
    ++discovery_generation_;
    discovery_rest_.clear();
    discovery_query_.clear();
    discovery_requested_.clear();
    discovery_missing_ = 0;
    discovery_truncated_ = false;
    ++discovery_revision_;
}
bool Model::reap_discovery()
{
    if (!discovery_job_)
        return true;
    if (!discovery_job_->ended())
        return false;
    const auto job = std::exchange(discovery_job_, {});
    if (!job->ran())
        job->missing = static_cast<unsigned>(job->sources.size()); // no thread to be had
    if (!job->let_go() && job->query == query_)
    {
        if (discovery_query_ != job->query)
        {
            discovery_matches_.clear();
            ++discovery_generation_;
            discovery_missing_ = 0;
            discovery_truncated_ = false;
        }
        std::move(job->matches.begin(), job->matches.end(),
                  std::back_inserter(discovery_matches_));
        std::copy(std::begin(job->counts), std::end(job->counts), std::begin(discovery_counts_));
        discovery_query_ = job->query;
        discovery_missing_ += job->missing;
        discovery_truncated_ = discovery_truncated_ || job->truncated;
        ++discovery_revision_;
        if (!discovery_rest_.empty())
            discovery_due_ = platform::monotonic_us() + discovery_pace_us_;
    }
    return true;
}

void Model::poll_discovery()
{
    if (!searching_)
        return;
    const auto identity = query_ + "\n" + country_ + "\n" + category_ + "\n" + language_ + "\n" +
                          std::to_string(quality_);
    if (discovery_requested_ != identity)
    {
        discovery_requested_ = identity;
        discovery_query_.clear();
        if (discovery_job_)
            jobs_.cancel(std::exchange(discovery_job_, {}));
        discovery_matches_.clear();
        ++discovery_generation_;
        discovery_rest_.clear();
        discovery_missing_ = 0;
        discovery_truncated_ = false;
        discovery_due_ = platform::monotonic_us() + 150000 + discovery_pace_us_;
        ++discovery_revision_;
    }
    if (!reap_discovery() || query_.empty() || platform::monotonic_us() < discovery_due_)
        return;
    if (discovery_query_ == query_ && discovery_rest_.empty())
        return; // every source is in
    auto job = std::make_shared<DiscoveryJob>();
    if (discovery_query_ != query_ && discovery_rest_.empty())
    {
        collect_discovery_sources();
        std::fill(std::begin(discovery_counts_), std::end(discovery_counts_), 0u);
        if (discovery_rest_.empty())
        {
            discovery_query_ = query_; // no other source to search
            ++discovery_revision_;
            return;
        }
    }
    job->sources.push_back(std::move(discovery_rest_.front()));
    discovery_rest_.erase(discovery_rest_.begin());
    std::copy(std::begin(discovery_counts_), std::end(discovery_counts_), std::begin(job->counts));
    job->query = query_;
    job->country = country_;
    job->category = category_;
    job->language = language_;
    job->quality = quality_;
    job->gate = &cache_gate_;
    discovery_job_ = job;
    jobs_.submit(std::move(job));
}

void Model::collect_discovery_sources()
{
    for (const auto &source : sources_)
    {
        if (source.id == selected_source_id_ || source.url.empty() || source.kind < 1 ||
            source.kind > 5)
            continue;
        DiscoverySource saved;
        saved.id = source.id;
        saved.kind = source.kind;
        saved.name = source.name;
        saved.fingerprint = saved_fingerprint(source);
        // A category read that fails shows none of the source (fail closed).
        const bool read = library_.read_hidden_categories(saved.fingerprint, &saved.hidden) &&
                          library_.read_category_rules(saved.fingerprint, &saved.rules);
        saved.hidden_channels = library_.hidden_channels(saved.fingerprint);
        saved.names = library_.channel_names(saved.fingerprint);
        saved.valid = parental_.valid() && library_.ready() && read;
        saved.parental = parental_.enabled();
        saved.kids = parental_.kids_only();
        saved.unlocked = parental_.unlocked();
        saved.paths =
            SourcePaths::of(cache_dir_, source.id, static_cast<iptv::SourceKind>(source.kind));
        auto config = library_.guide_url(source.id);
        for (const auto &[channel, guide] : library_.guide_mapping(source.id))
            config += "\n" + channel + "\n" + guide;
        saved.guide_shift = library_.guide_timing(source.id).first;
        saved.guide_fingerprint =
            config.empty()
                ? saved.fingerprint
                : iptv::CustomSourceId(std::to_string(saved.fingerprint) + "\n" + config);
        discovery_rest_.push_back(std::move(saved));
    }
}

void Model::DiscoveryJob::run()
{
    const auto allowed = [](const DiscoverySource &source, const iptv::ChannelView &item)
    {
        bool visible = source.valid && !source.hidden_channels.contains(std::string(item.id));
        bool adult = item.adult, kids = false;
        const auto category = [&](std::string_view name)
        {
            adult |= adult_category(name);
            kids |= kids_category(name);
            for (name = category_trim(name); !name.empty(); name = category_parent(name))
            {
                visible &= !source.hidden.contains(std::string(name));
                const auto found = source.rules.find(std::string(name));
                if (found != source.rules.end())
                {
                    adult |= found->second == 1;
                    kids |= found->second == 2;
                }
            }
        };
        category(item.group_title);
        for (const auto group : item.alternate_group_titles)
            category(group);
        return visible &&
               (!source.parental || (source.kids ? kids && !adult : !adult || source.unlocked));
    };
    const auto add = [&](const DiscoverySource &source, SearchResult::Kind kind,
                         const iptv::ChannelView &item, std::string title, std::string detail,
                         std::int64_t start = 0)
    {
        if (kind == SearchResult::Kind::channel)
            if (const auto renamed = source.names.find(std::string(item.id));
                renamed != source.names.end())
                title = renamed->second;
        if (kind == SearchResult::Kind::channel &&
            ((quality != kQualityAny && quality != quality_of(item)) ||
             !matches_channel_filters(item, country, category, language)))
            return;
        if (!allowed(source, item) || !contains_nocase(title, query))
            return;
        if (counts[static_cast<unsigned>(kind)]++ >= 250)
        {
            truncated = true;
            return;
        }
        matches.push_back({{kind, std::string(item.id), std::move(title), std::move(detail), start,
                            source.fingerprint, source.id, source.name, source.kind,
                            std::string(item.tvg_logo)},
                           item.Copy()});
    };
    for (const auto &source : sources)
    {
        if (cancelled())
            break;
        bool lacking = false; // a list of it not saved: counted once for the source
        iptv::Catalog catalog;
        iptv::StoreLimits limits;
        limits.allow_empty = true;
        limits.quick_check = false;
        limits.remove_backup = true; // read() holds the turn
        const auto &control = store();
        limits.control = &control;
        iptv::StoreReport report;
        const auto stopped = [this] { return cancelled(); };
        const auto read = [&](const std::string &file)
        {
            const Resource held(*this);
            const CacheTurn turn(gate, file, stopped);
            return turn &&
                   iptv::LoadCatalog(file, &catalog, limits, &report) == iptv::StoreStatus::ok &&
                   report.catalog_version >= 5 && catalog.source_id == source.fingerprint;
        };
        const bool live_saved = read(source.paths.catalog);
        if (!live_saved)
        {
            lacking = true;
            catalog.Clear();
        }
        Guide guide;
        {
            const auto &file = source.paths.guide;
            const Resource held(*this);
            if (const CacheTurn turn(gate, file, stopped); turn)
                guide.load(file, source.guide_fingerprint, &control);
        }
        (void)guide.set_time_shift(source.guide_shift);
        for (std::size_t i = 0; i < catalog.size() && !cancelled(); ++i)
        {
            const auto item = catalog[i];
            if (item.media_kind != iptv::MediaKind::live)
                continue;
            add(source, SearchResult::Kind::channel, item, std::string(item.name),
                std::string(item.group_title));
            for (const auto &programme : guide.programmes(item.id))
            {
                if (cancelled())
                    break;
                add(source, SearchResult::Kind::programme, item, programme.title,
                    std::string(item.name), programme.start);
            }
        }
        guide = {};
        if (source.kind == 1)
        {
            VodLibrary library;
            library.configure_playlist(&catalog);
            for (const auto kind : {VodKind::movies, VodKind::series})
            {
                if (cancelled())
                    break;
                library.select(kind);
                for (const auto item : library.catalog())
                {
                    if (cancelled())
                        break;
                    add(source,
                        kind == VodKind::movies ? SearchResult::Kind::movie
                                                : SearchResult::Kind::show,
                        item, std::string(item.name), std::string(item.group_title));
                }
            }
        }
        else if (source.kind == 2)
        {
            catalog.Clear();
            for (int kind = 0; kind < 2 && !cancelled(); ++kind)
            {
                const auto file = source.paths.vod(static_cast<VodKind>(kind), {});
                if (!read(file))
                {
                    lacking = true;
                    continue;
                }
                for (const auto item : catalog)
                {
                    if (cancelled())
                        break;
                    add(source, kind == 0 ? SearchResult::Kind::movie : SearchResult::Kind::show,
                        item, std::string(item.name), std::string(item.group_title));
                }
            }
        }
        missing += lacking ? 1u : 0u;
    }
}

Model::DiscoverySource Model::discovery_policy(std::uint64_t source) const
{
    DiscoverySource policy;
    policy.valid = library_.read_hidden_categories(source, &policy.hidden) &&
                   library_.read_category_rules(source, &policy.rules);
    policy.hidden_channels = library_.hidden_channels(source);
    return policy;
}

bool Model::discovery_allowed(const DiscoveryMatch &match, const DiscoverySource *policy) const
{
    const auto *source = saved_source(match.result.saved_source_id);
    if (!source || saved_fingerprint(*source) != match.result.source_id || !parental_.valid() ||
        !library_.ready())
        return false;
    DiscoverySource current;
    if (!policy)
    {
        current = discovery_policy(match.result.source_id);
        policy = &current;
    }
    bool adult = match.item.adult, kids = false, visible = true;
    const auto category = [&](std::string_view name)
    {
        adult |= adult_category(name);
        kids |= kids_category(name);
        for (name = category_trim(name); !name.empty(); name = category_parent(name))
        {
            visible &= !policy->hidden.contains(std::string(name));
            const auto rule = policy->rules.find(std::string(name));
            if (rule != policy->rules.end())
            {
                adult |= rule->second == 1;
                kids |= rule->second == 2;
            }
        }
    };
    category(match.item.group_title);
    for (const auto &group : match.item.alternate_group_titles)
        category(group);
    return policy->valid && visible && !policy->hidden_channels.contains(match.item.id) &&
           (!parental_.enabled() ||
            (parental_.kids_only() ? kids && !adult : !adult || parental_.unlocked()));
}

bool Model::activate_search_result(const SearchResult &result)
{
    if (!searching_ || pin_prompt() || !playback_allowed())
        return false;
    if (!result.saved_source_id || result.saved_source_id == selected_source_id_)
    {
        if (result.source_id != source_id(active_source_))
            return false;
        if (result.kind == SearchResult::Kind::channel)
            return play_channel(result.id);
        if (result.kind == SearchResult::Kind::programme)
        {
            const auto at = catalog_.Find(result.id);
            const auto programmes = guide().programmes(result.id);
            return at != iptv::Catalog::npos && channel_visible(at) &&
                   std::any_of(programmes.begin(), programmes.end(), [&](const Programme &p)
                               { return p.start == result.programme_start; });
        }
        return activate_search_vod(result);
    }
    const auto found =
        std::find_if(discovery_matches_.begin(), discovery_matches_.end(),
                     [&](const DiscoveryMatch &match)
                     {
                         return match.result.saved_source_id == result.saved_source_id &&
                                match.result.source_id == result.source_id &&
                                match.result.kind == result.kind && match.result.id == result.id &&
                                match.result.programme_start == result.programme_start;
                     });
    if (found == discovery_matches_.end() || !discovery_allowed(*found) || refresh_running())
        return false;
    const auto item = found->item; // Source selection closes search and releases its snapshots.
    use_saved_source(result.saved_source_id);
    if (selected_source_id_ != result.saved_source_id ||
        source_id(active_source_) != result.source_id)
        return false;
    if (result.kind == SearchResult::Kind::channel)
        return play_channel(result.id);
    if (result.kind == SearchResult::Kind::programme)
    {
        const auto at = catalog_.Find(result.id);
        const auto programmes = guide().programmes(result.id);
        // Its guide is still being read: the match was found in that file.
        return at != iptv::Catalog::npos && channel_visible(at) &&
               (guide_load_ != nullptr ||
                std::any_of(programmes.begin(), programmes.end(),
                            [&](const Programme &p) { return p.start == result.programme_start; }));
    }
    if (!search_vod_allowed(item))
        return false;
    if (result.kind == SearchResult::Kind::movie)
        return queue_vod(item, {});
    view.vod_series = item.tvg_id;
    view.vod_series_name = item.name;
    view.vod_series_cover = item.tvg_logo;
    view.vod_series_group = item.group_title;
    view.vod_series_adult = item.adult;
    view.vod_kind = static_cast<int>(VodKind::episodes);
    view.vod_category.clear();
    view.vod_query.clear();
    view.vod_all = false;
    view.vod_focus = 0;
    vod_.select(VodKind::episodes, view.vod_series);
    return true;
}
bool Model::activate_search_vod(const SearchResult &result)
{
    if (!searching_ || result.source_id != source_id(active_source_) || pin_prompt() ||
        (result.kind != SearchResult::Kind::movie && result.kind != SearchResult::Kind::show))
        return false;
    const auto &library = result.kind == SearchResult::Kind::movie ? search_movies_ : search_shows_;
    const auto at = library.catalog().Find(result.id);
    if (at == iptv::Catalog::npos)
        return false;
    const auto item = library.catalog()[at];
    if (!search_vod_allowed(item))
        return false;
    if (result.kind == SearchResult::Kind::movie)
        return queue_vod(item, {});
    view.vod_series = item.tvg_id;
    view.vod_series_name = item.name;
    view.vod_series_cover = item.tvg_logo;
    view.vod_series_group = item.group_title;
    view.vod_series_adult = item.adult;
    view.vod_kind = static_cast<int>(VodKind::episodes);
    view.vod_category.clear();
    view.vod_query.clear();
    view.vod_all = false;
    view.vod_focus = 0;
    vod_.select(VodKind::episodes, view.vod_series);
    return true;
}
} // namespace ptv
