// ProsperoTV - Parental controls shared by browsing and every playback path.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"
#include "tv/category_path.hpp"
#include "tv/platform.hpp"
#include <openssl/crypto.h>
#include <utility>

namespace ptv
{
bool Model::playback_allowed() const
{
    const std::lock_guard lock(viewing_mutex_);
    return parental_.viewing_allowed(platform::unix_time());
}
const char *Model::viewing_reason() const
{
    const std::lock_guard lock(viewing_mutex_);
    return parental_.viewing_reason(platform::unix_time());
}
bool Model::viewing_tick(bool active)
{
    const std::lock_guard lock(viewing_mutex_);
    const bool allowed =
        parental_.viewing_tick(platform::unix_time(), platform::monotonic_us(), active);
    return allowed;
}
bool Model::set_viewing_limits(unsigned minutes, int bedtime, unsigned wake)
{
    if (!require_parent())
        return false;
    (void)viewing_tick(false);
    if (!parental_.set_limits(minutes, bedtime, wake))
    {
        notify(Level::error, NoticeCode::parental_not_saved);
        return false;
    }
    parental_changed();
    return true;
}
bool Model::require_parent()
{
    if (parental_.unlocked())
        return true;
    notify(Level::warning, NoticeCode::pin_required);
    return false;
}
int Model::category_rule(std::string_view category, bool inherited) const
{
    int result = 0;
    for (category = category_trim(category); !category.empty();
         category = category_parent(category))
    {
        const auto found = category_rules_.find(std::string(category));
        if (found != category_rules_.end())
        {
            if (found->second == 1)
                return 1; // A child's approval cannot override an adult parent.
            if (found->second == 2)
                result = 2;
        }
        if (!inherited)
            break;
    }
    return result;
}
// An error keeps what was read for this source before. With nothing read for it yet, every
// category counts as locked until a read succeeds, and that is said once.
void Model::read_category_settings()
{
    const auto source = source_id(active_source_);
    auto rules = source == category_source_ ? category_rules_ : std::map<std::string, int>{};
    auto hidden =
        source == category_source_ ? hidden_categories_ : std::unordered_set<std::string>{};
    if (library_.read_category_rules(source, &rules) &&
        library_.read_hidden_categories(source, &hidden))
    {
        category_rules_ = std::move(rules);
        hidden_categories_ = std::move(hidden);
        category_source_ = source;
        categories_unread_ = categories_told_ = false;
        return;
    }
    next_category_read_us_ = platform::monotonic_us() + 1000000u;
    if (source == category_source_)
        return; // the last good settings stand
    category_rules_.clear();
    hidden_categories_.clear();
    categories_unread_ = true;
    if (!std::exchange(categories_told_, true))
        notify(Level::warning, NoticeCode::categories_locked, {});
}
bool Model::content_allowed(const iptv::ChannelView &channel) const
{
    const std::lock_guard lock(viewing_mutex_);
    if (!parental_.valid() || (parental_.enabled() && !library_.ready()))
        return false;
    if (!parental_.enabled())
        return true;
    if (categories_unread_) // every category locked (read_category_settings)
        return !parental_.kids_only() && parental_.unlocked();
    bool adult = channel.adult;
    bool kids = false;
    const auto category = [&](std::string_view name)
    {
        const int rule = category_rule(name);
        adult = adult || adult_category(name) || rule == 1;
        kids = kids || kids_category(name) || rule == 2;
    };
    category(channel.group_title);
    for (auto other : channel.alternate_group_titles)
        category(other);
    return parental_.kids_only() ? kids && !adult : !adult || parental_.unlocked();
}
bool Model::vod_allowed(unsigned index) const
{
    if (index >= vod_.catalog().size())
        return false;
    const auto item = vod_.catalog()[index];
    if (vod_.kind() != VodKind::episodes)
        return content_allowed(item);
    // Episodes inherit the selected show's category even after loading a cached episode list.
    auto episode = item;
    episode.group_title = view.vod_series_group;
    episode.adult = episode.adult || view.vod_series_adult;
    return content_allowed(episode);
}
bool Model::set_category_rule(std::string_view category, int rule)
{
    const auto source = source_id(active_source_);
    if (!parental_.enabled() || !require_parent() ||
        !library_.set_category_rule(source, category, rule))
        return false;
    if (source == category_source_) // written: it stands even if the read back fails
    {
        if (rule == 0)
            category_rules_.erase(std::string(category));
        else
            category_rules_[std::string(category)] = rule;
    }
    read_category_settings();
    parental_changed();
    return true;
}
void Model::parental_changed()
{
    stop_discovery();
    play_requested_ = false;
    play_request_ = {};
    mark_visibility();
    recount_groups();
    rebuild_visible();
}
void Model::clear_pin()
{
    wipe_text(first_pin_);
    pin_step_ = PinStep::none;
    withdraw_text(TextField::parent_pin);
}
void Model::parental_action(ParentalAction action)
{
    if (text_wanted_ || text_open_ != 0 || !keyboard_ready_)
        return;
    clear_pin();
    if (!parental_.valid())
    {
        notify(Level::error, NoticeCode::parental_restore);
        return;
    }
    if (action == ParentalAction::unlock)
    {
        if (!parental_.enabled())
            return;
        if (platform::unix_time() < parental_.wait_until())
        {
            notify(Level::warning, NoticeCode::pin_attempts);
            return;
        }
        pin_step_ = PinStep::unlock;
    }
    else if (action == ParentalAction::lock)
    {
        parental_.lock();
        parental_changed();
        notify(Level::ready, NoticeCode::parental_locked);
        return;
    }
    else
    {
        if (!require_parent())
            return;
        if (action == ParentalAction::set_pin)
            pin_step_ = PinStep::create;
        else
        {
            const bool ok = action == ParentalAction::kids
                                ? parental_.set_kids(!parental_.kids_only())
                                : parental_.remove();
            if (!ok)
                notify(Level::error, NoticeCode::kids_needs_pin);
            else
                parental_changed();
            return;
        }
    }
    ask_pin();
}
void Model::ask_pin(std::optional<NoticeCode> problem)
{
    auto request = text_request(TextField::parent_pin,
                                pin_step_ == PinStep::create    ? "New parent PIN"
                                : pin_step_ == PinStep::confirm ? "Confirm parent PIN"
                                                                : "Parent PIN",
                                "4 to 8 digits", {}, 8);
    request.password = true;
    // The keyboard is the PIN's only field: a refused PIN is said in its title.
    request.problem = problem;
    want_text(std::move(request));
}
void Model::answer_pin(const std::string &text)
{
    if (pin_step_ == PinStep::none)
        return;
    if (pin_step_ == PinStep::create)
    {
        if (!Parental::valid_pin(text))
        {
            ask_pin(NoticeCode::pin_length);
            return;
        }
        first_pin_ = text;
        pin_step_ = PinStep::confirm;
        ask_pin();
        return;
    }
    const bool unlocking = pin_step_ == PinStep::unlock;
    const bool same = first_pin_.size() == text.size() &&
                      CRYPTO_memcmp(first_pin_.data(), text.data(), text.size()) == 0;
    if (!unlocking && !same)
    {
        clear_pin();
        pin_step_ = PinStep::create;
        ask_pin(NoticeCode::pin_mismatch);
        return;
    }
    const auto now = platform::unix_time();
    const bool ok = unlocking ? parental_.unlock(text, now)
                              : pin_step_ == PinStep::confirm && parental_.set_pin(text);
    clear_pin();
    parental_changed();
    if (ok)
        notify(Level::ready, unlocking ? NoticeCode::pin_unlocked : NoticeCode::pin_saved);
    else if (!unlocking)
        notify(Level::error, NoticeCode::parental_not_saved);
    else if (now < parental_.wait_until())
        notify(Level::warning, NoticeCode::pin_attempts);
    else
    {
        pin_step_ = PinStep::unlock;
        ask_pin(NoticeCode::pin_refused);
    }
}
} // namespace ptv
