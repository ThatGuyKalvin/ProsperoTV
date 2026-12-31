// ProsperoTV - Live TV and Favorites: the channel in focus as a hero, the list as a grid.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/category_path.hpp"
#include "tv/i18n.hpp"
#include "tv/browse_screen.hpp"
#include "tv/platform.hpp"
#include "tv/widgets/focus.hpp"

#include "tv/draw.hpp"
#include "tv/widgets/skeleton.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_text.hpp"
#include "tv/title_text.hpp"
#include "tv/widgets/progress.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <vector>

namespace ptv
{

namespace
{

const char *group_label(Group group)
{
    return tr(Model::group_name(group));
}

constexpr int kColumns = 5;
constexpr int kRowsInView = 2;
constexpr float kTileHeight = 200.0f;
constexpr float kGapX = 22.0f;
constexpr float kGapY = 20.0f;
constexpr float kGridTop = 510.0f;
constexpr float kGridPad = 20.0f; // room for the focused tile to grow and wear its ring
constexpr float kTileRadius = 20.0f;
constexpr float kListY = 480.0f;  // the centre line of the row above the grid
// The letters of the alphabet stand in a column right of the grid.
constexpr float kRailRoom = 58.0f; // what the grid gives up for them
constexpr float kRailX = kWidth - kMargin - 10.0f;
constexpr float kRailTop = 452.0f; // the centre of the first letter
constexpr float kRailPitch = 20.5f;
constexpr float kRailText = 24.0f; // secondary text's least size
constexpr float kGridWidth = kWidth - 2.0f * kMargin - kRailRoom;
constexpr Rect kHeroArt{1304.0f, 126.0f, 520.0f, 300.0f};
constexpr float kHeroRadius = 28.0f;
constexpr float kHeroText = 1120.0f; // the width the hero's words may take

// The lists of Live TV, in the order of their chips. Favorites has a tab of
// its own.
constexpr Group kChips[] = {Group::all,          Group::recent, Group::recently_added,
                            Group::most_watched, Group::news,   Group::sports,
                            Group::kids};
constexpr int kChipCount = static_cast<int>(std::size(kChips));

int chip_of(Group group)
{
    for (int i = 0; i < kChipCount; ++i)
        if (kChips[i] == group)
            return i;
    return 0;
}

} // namespace

std::size_t BrowseScreen::Channels::size_hint() const
{
    return model.has_catalog() ? model.visible_count() : 0u;
}

bool BrowseScreen::Channels::row(std::size_t index, widgets::RowView *out)
{
    if (index >= size_hint())
        return false;
    const iptv::ChannelView channel = model.channel(model.visible(static_cast<unsigned>(index)));
    out->key = channel.id;
    out->text = channel.name;
    out->art = channel.tvg_logo;
    return true;
}

BrowseScreen::BrowseScreen(Shared &shared) : shared_(shared), channels_(shared.model)
{
    const ui::Theme &theme = shared.theme;

    ui::GridStyle &style = grid_.style();
    style.theme = theme;
    style.cell_height = kTileHeight;
    style.gap_x = kGapX;
    style.gap_y = kGapY;
    style.padding = kGridPad;
    style.card.radius = kTileRadius;
    style.card.focus_scale = metric::lift;
    style.card.lift = 4.0f;
    // The one ring is drawn with each tile (draw_focus), not by the kit.
    style.card.ring = false;
    style.card.glow = false;
    style.scroll_thumb = true; // where in a long letter; the letters say which
    style.exits.right = true;
    grid_.set_shape(kColumns, kRowsInView);
    grid_.set_bounds({kMargin - kGridPad, kGridTop, kGridWidth + 2.0f * kGridPad,
                      kRowsInView * (kTileHeight + kGapY) + 2.0f * kGridPad + 12.0f});
    rail_y_.snap(kRailTop);
    grid_.cell = [this](ui::Canvas &canvas, const Rect &cell, std::size_t index,
                        const widgets::RowView *row, float focus)
    {
        const Model &model = shared_.model;
        if (row == nullptr || index >= model.visible_count())
        {
            widgets::draw_tile_skeleton(canvas.list, cell, shared_.clock, shared_.reduce_motion);
            return;
        }
        // Only while the grid has focus: the kit fades an idle grid's focus out slowly.
        if (zone_ == Zone::grid && shared_.screen_focused)
            draw_focus(canvas.list, cell, kTileRadius, FocusKind::large, focus);
        const bool here = zone_ == Zone::grid && shared_.screen_focused &&
                          static_cast<int>(index) == grid_.focus();
        ChannelTileText text;
        const auto view =
            channel_tile(shared_, model.channel(model.visible(static_cast<unsigned>(index))),
                         focus, text, here ? &marquee_ : nullptr);
        widgets::draw_tile(canvas.list, shared_, cell, widgets::TileShape::channel, view, focus,
                           grid_.bounds());
    };

    // The chosen list is the focused chip; no counts (UX: "No counts").
    groups_.style.follow = true;
    groups_.set_fonts(&shared.fonts);
    groups_.set_bounds({kMargin, kListY - metric::chip_h * 0.5f, 1000.0f, metric::chip_h});
    rebuild_chips();

    empty_.style.theme = theme;
    empty_.style.title_size = 44.0f;
    empty_.style.body_size = 26.0f;
    empty_.style.hint_size = 26.0f;
    empty_.style.max_text_width = 820.0f;
    empty_.set_bounds({420.0f, 560.0f, 1080.0f, 380.0f});
    empty_.icon = [](ui::Canvas &canvas, const Rect &area)
    { draw_mark(canvas.list, area.cx(), area.cy(), area.w * 0.8f); };
}

void BrowseScreen::show(bool favorites)
{
    Model &model = shared_.model;
    favorites_ = favorites;
    zone_ = Zone::grid;
    model.set_group(favorites ? Group::favorites : model.view.live_group);
    rebuild_chips();
    groups_.select(current_chip());
    grid_.style().exits.up = !favorites;
    letters_.close();

    grid_.fetch(channels_);
    seen_search_ = search_key();
    was_narrowed_ = model.narrowed();
    // Each tab opens from its own memory (its item, its place in the view, a neighbour when it
    // is gone). The channel the view names only seeds a list never seen in this session. A
    // search, new to this tab, opens at its first result.
    if (model.narrowed())
        grid_.set_focus(0, true);
    else if (!restore_focus())
        grid_.set_focus(std::max(model.position_of(model.view.focused_channel), 0), true);
    // Kept when the list changes before the first frame (a history read taken in).
    if (const auto channel = focused())
        focused_id_ = channel->id;
    else
        focused_id_.clear();
    seen_revision_ = model.revision();
    has_previous_ = false;
    swap_.running = false;
    rail_y_.snap(rail_y(current_letter()));
    rail_focus_.snap(0.0f);
    enter();
}

void BrowseScreen::enter()
{
    age_ = 0.0f;
    grid_.enter();
    empty_.enter();
}

unsigned BrowseScreen::focused_index() const
{
    return shared_.model.visible(static_cast<unsigned>(grid_.focus()));
}

std::optional<iptv::ChannelView> BrowseScreen::focused() const
{
    const Model &model = shared_.model;
    if (!model.has_catalog() || count() == 0 ||
        static_cast<unsigned>(grid_.focus()) >= model.visible_count())
        return std::nullopt;
    return model.channel(focused_index());
}

int BrowseScreen::current_letter() const
{
    return count() > 0 ? shared_.model.letter_at(static_cast<unsigned>(grid_.focus())) : 0;
}

std::vector<ArtWant> BrowseScreen::image_urls() const
{
    // The focused channel first, then the grid's window: the rows in view and the page ahead.
    std::vector<ArtWant> urls;
    for (auto &ask : grid_.art())
        urls.emplace_back(std::move(ask.url), ArtRole::logo, ask.priority);
    return urls;
}

void BrowseScreen::show_focus(int before, bool animate)
{
    if (animate)
    {
        begin_swap(before);
        return;
    }
    has_previous_ = false;
    swap_.running = false;
}

float BrowseScreen::appear(int order) const
{
    return tween::stagger(age_, order, 0.06f, 0.5f);
}

void BrowseScreen::begin_swap(int from)
{
    const Model &model = shared_.model;
    has_previous_ = from >= 0 && static_cast<unsigned>(from) < model.visible_count();
    if (has_previous_)
    {
        previous_index_ = model.visible(static_cast<unsigned>(from));
        // Kept across frames, so with texts of its own: a download may
        // replace the catalog while the hero changes hands.
        previous_ = model.channel(previous_index_).Copy();
        previous_favorite_ = model.is_favorite(previous_);
    }
    travel_ = grid_.focus() >= from ? 1.0f : -1.0f;
    swap_.start(0.34f);
}

// The list changed under the grid: start it from its first channel.
void BrowseScreen::restart_list()
{
    const Model &model = shared_.model;
    grid_.fetch(channels_);
    // A row seen before opens where it was left; a new one at its first channel.
    if (!restore_focus())
        grid_.set_focus(0, true);
    seen_revision_ = model.revision();
    has_previous_ = false;
    swap_.running = false;
    focused_id_.clear();
    age_ = 0.32f; // the hero stays; only the list arrives again
    grid_.enter();
    empty_.enter();
}

const char *BrowseScreen::memory_screen() const
{
    return favorites_ ? "favorites" : "live";
}

// Per source: another source's category of the same name is another list.
std::string BrowseScreen::memory_row() const
{
    const Model &model = shared_.model;
    std::string row = std::to_string(model.selected_source_id());
    if (!favorites_)
        row +=
            "/" + std::to_string(static_cast<int>(model.group())) + "/" + model.provider_category();
    // A search keeps its own places, apart from the list's; a new or changed one opens at its
    // first result (update()).
    if (model.narrowed())
        row += "?" + search_key();
    return row;
}

void BrowseScreen::remember_focus()
{
    const Model &model = shared_.model;
    const int focus = grid_.focus();
    const int count = this->count();
    if (count == 0 || focused_id_.empty())
        return; // an empty list says nothing about where the focus was
    const int offset = grid_.view_offset();
    std::string row = memory_row();
    if (remembered_.item == focused_id_ && remembered_.index == focus &&
        remembered_.offset == offset && remembered_.row == row)
        return;
    FocusSpot spot;
    spot.row = std::move(row);
    spot.item = focused_id_;
    spot.index = focus;
    spot.offset = offset;
    if (focus > 0)
        spot.before = model.channel(model.visible(static_cast<unsigned>(focus - 1))).id;
    if (focus + 1 < count)
        spot.after = model.channel(model.visible(static_cast<unsigned>(focus + 1))).id;
    remembered_ = spot;
    shared_.session.focus.remember(memory_screen(), std::move(spot));
}

bool BrowseScreen::restore_focus()
{
    const Model &model = shared_.model;
    const FocusSpot *spot = shared_.session.focus.find(memory_screen(), memory_row());
    const int at = spot ? FocusMemory::seek(*spot, count(), [&](std::string_view id)
                                            { return model.position_of(id); })
                        : -1;
    if (at < 0)
        return false;
    grid_.place(static_cast<std::size_t>(at), spot->offset);
    return true;
}

// The provider's categories, in its order, without the hidden ones. A
// category inside another ("US / Sports") is a chip too, under its own name:
// the sheet (Touchpad) is where the levels are browsed. Keyed by what each
// chip shows, so a category arriving never moves the focus.
void BrowseScreen::rebuild_chips()
{
    const Model &model = shared_.model;
    std::vector<std::string> categories;
    for (const auto &facet : model.provider_categories())
    {
        if (facet.value.empty() || facet.count == 0 || model.category_hidden(facet.value))
            continue;
        categories.push_back(facet.value);
        if (categories.size() == 200)
            break;
    }
    chip_categories_ = std::move(categories);
    const std::string chosen = current_chip();
    std::vector<widgets::Chip> chips;
    // A list with nothing in it is skipped, never shown as a count of 0; the chosen one stays.
    const auto add_group = [&](Group group)
    {
        const std::string key = group_key(group);
        chips.push_back({key, group_label(group),
                         model.group_size(group) > 0 || key == chosen
                             ? widgets::ChipState::on
                             : widgets::ChipState::disabled});
    };
    for (int i = 0; i < 4; ++i)
        add_group(kChips[i]);
    if (chip_categories_.empty())
        for (const Group group : {Group::news, Group::sports, Group::kids})
            add_group(group);
    else
        for (const auto &category : chip_categories_)
        {
            std::string label = label_text(category_leaf(category));
            if (label.empty())
                label = label_text(category); // a leaf of signs alone: the whole path
            chips.push_back({"category:" + category, std::move(label)});
        }
    groups_.set(std::move(chips));
}

std::string BrowseScreen::group_key(Group group)
{
    return "group:" + std::to_string(static_cast<int>(group));
}

// The chip that stands for what the list shows now. A category chosen in the
// sheet that has no chip of its own (a parent) leaves its list lit, and the label
// at the right says what narrows the list.
std::string BrowseScreen::current_chip() const
{
    const Model &model = shared_.model;
    const std::string category(model.provider_category());
    if (!chip_categories_.empty() &&
        std::find(chip_categories_.begin(), chip_categories_.end(), category) !=
            chip_categories_.end())
        return "category:" + category;
    const Group group = model.view.live_group;
    const bool shown = std::find(std::begin(kChips), std::begin(kChips) + 4, group) !=
                           std::begin(kChips) + 4 ||
                       (chip_categories_.empty() && chip_of(group) > 0);
    return group_key(shown ? group : Group::all);
}

void BrowseScreen::apply_group(const std::string &chip)
{
    Model &model = shared_.model;
    constexpr std::string_view kCategory = "category:";
    if (chip.starts_with(kCategory))
    {
        // All and Recent are lists of the whole source; a provider's chip is
        // the whole source narrowed to that category and what is under it.
        model.view.live_group = Group::all;
        model.set_group(Group::all);
        model.set_provider_category(std::string_view(chip).substr(kCategory.size()));
        restart_list();
        return;
    }
    Group group = Group::all;
    for (const Group each : kChips)
        if (group_key(each) == chip)
            group = each;
    model.view.live_group = group;
    model.set_group(group);
    if (!chip_categories_.empty())
        model.set_provider_category({});
    restart_list();
}

bool BrowseScreen::at_top() const
{
    if (!shared_.model.has_catalog() || zone_ == Zone::groups)
        return true;
    if (letters_.is_open() || !favorites_)
        return false;
    return count() == 0 || grid_.focus() < kColumns;
}

std::string BrowseScreen::search_key() const
{
    const Model &model = shared_.model;
    return model.query() + '\x1f' + model.country() + '\x1f' + model.category() + '\x1f' +
           model.language() + '\x1f' + std::to_string(model.quality());
}

std::string BrowseScreen::search_summary() const
{
    const Model &model = shared_.model;
    std::string summary;
    const auto add = [&](const std::string &part)
    {
        if (part.empty())
            return;
        if (!summary.empty())
            summary += "  \xC2\xB7  ";
        summary += part;
    };
    if (!model.query().empty())
        add("\"" + model.query() + "\"");
    add(model.country());
    if (!favorites_) // Live TV's chip does not narrow Favorites
        add(label_text(model.provider_category()));
    add(model.category());
    add(model.language());
    if (model.quality() != kQualityAny)
        add(quality_filter_name(model.quality()));
    return summary;
}

bool BrowseScreen::takes_focus() const
{
    // A search that empties Favorites leaves the focus on the tab bar, where Back clears it.
    const Model &model = shared_.model;
    // A wait has nothing to focus until its Cancel comes: the tab bar holds the focus, and it
    // comes back to the screen with the button.
    if (!model.has_catalog())
        return inline_button() ||
               (inline_.show == InlineState::Show::progress && !inline_.progress.cancel.empty());
    return !favorites_ || count() > 0;
}

std::array<bool, kLetterCount> BrowseScreen::leads() const
{
    std::array<bool, kLetterCount> leads{};
    for (int letter = 0; letter < kLetterCount; ++letter)
        leads[static_cast<std::size_t>(letter)] = shared_.model.letter_start(letter) >= 0;
    return leads;
}

bool BrowseScreen::letters_worth_opening() const
{
    // Only a list in the order of names has its letters together; a ranked one keeps its order.
    return shared_.model.name_ordered() && widgets::LetterJump::worth_opening(leads());
}

bool BrowseScreen::hash_last() const
{
    const int hash = shared_.model.letter_start(0);
    if (hash < 0)
        return false;
    for (int letter = 1; letter < kLetterCount; ++letter)
        if (const int start = shared_.model.letter_start(letter); start >= 0 && start < hash)
            return true;
    return false;
}

float BrowseScreen::rail_y(int letter) const
{
    const int slot = !hash_last() ? letter : letter == 0 ? kLetterCount - 1 : letter - 1;
    return kRailTop + static_cast<float>(slot) * kRailPitch;
}

void BrowseScreen::note_focus()
{
    if (const auto channel = focused())
        focused_id_ = channel->id;
}

BrowseScreen::Result BrowseScreen::handle(const InputFrame &input, ui::Feedback &feedback)
{
    Model &model = shared_.model;
    if (!model.has_catalog())
    {
        Result result = Result::none;
        if (input.is_pressed(Action::confirm))
            (void)act_inline(feedback, &result);
        return result;
    }
    // The letter jump is a layer over the list: it has the controller while it is open.
    if (letters_.is_open())
    {
        const int letter = letters_.handle(input, feedback);
        if (letter >= 0 && model.letter_start(letter) >= 0)
        {
            // The letter's first row goes to the top of the view, its channels after it.
            const int before = grid_.focus();
            grid_.place(static_cast<std::size_t>(model.letter_start(letter)), 0);
            show_focus(before, true);
            // Kept if the list changes before the next frame (a read taken in this frame).
            note_focus();
        }
        return Result::none;
    }
    if (input.is_pressed(Action::north))
    {
        feedback.play(audio::Cue::open);
        return Result::search;
    }

    if (zone_ == Zone::groups)
    {
        if (input.nav != Direction::none || input.is_pressed(Action::confirm))
            emptied_by_search_ = false; // the chips are the viewer's choice now
        if (input.nav == Direction::down || input.is_pressed(Action::confirm))
        {
            if (count() > 0 || inline_button())
            {
                zone_ = Zone::grid;
                feedback.play(audio::Cue::focus, 0.97f);
            }
            else
            {
                feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
            }
            return Result::none;
        }
        if (input.nav == Direction::left || input.nav == Direction::right)
        {
            if (groups_.move(input.nav == Direction::right ? 1 : -1))
            {
                feedback.play(audio::Cue::focus);
                apply_group(groups_.selected());
            }
            else if (!input.nav_repeat)
                feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        }
        return Result::none;
    }

    if (count() == 0)
    {
        Result result = Result::none;
        if (!favorites_ && input.nav == Direction::up)
        {
            zone_ = Zone::groups;
            feedback.play(audio::Cue::focus, 1.03f);
        }
        else if (input.is_pressed(Action::confirm))
            (void)act_inline(feedback, &result);
        return result;
    }

    const int before = grid_.focus();
    // Right at the end of a row opens the letter jump, when it has somewhere to go.
    grid_.style().exits.right = letters_worth_opening();
    const ui::Event event = grid_.handle(input, feedback);
    if (grid_.focus() != before)
        note_focus();
    if (grid_.exit() == Direction::up)
    {
        zone_ = Zone::groups;
        feedback.play(audio::Cue::focus, 1.03f);
        return Result::none;
    }
    if (grid_.exit() == Direction::right)
    {
        // Only a press of its own opens the letters: a held Right stops at the end of the row.
        if (!input.nav_repeat)
        {
            letters_.open(current_letter(), leads());
            feedback.play(audio::Cue::open, 1.03f);
        }
        return Result::none;
    }
    if (grid_.paged() != 0)
        show_focus(before, !grid_.page_held()); // L2 and R2 turn a screenful (the grid's cue)
    else if (event == ui::Event::moved)
        begin_swap(before);
    if (event == ui::Event::activated)
    {
        if (selection_mode_)
            return Result::selected;
        if (model.play(focused_index()))
            return Result::play;
    }

    if (input.is_pressed(Action::west))
    {
        const iptv::ChannelView &channel = model.channel(focused_index());
        const std::string name = shown_name(shared_.fonts, channel);
        keep_place_ = favorites_;
        switch (model.toggle_favorite(focused_index()))
        {
        case Model::Starred::added:
            feedback.play(audio::Cue::favorite_on);
            shared_.messages.confirm(ToastCode::added_favorite, name);
            break;
        case Model::Starred::removed:
            feedback.play(audio::Cue::favorite_off);
            shared_.messages.confirm(ToastCode::removed_favorite, name);
            break;
        case Model::Starred::failed:
            keep_place_ = false;
            feedback.play(audio::Cue::error);
            shared_.messages.block(tr("Favorites could not be saved"),
                                    tr("The console's storage refused the change."));
            break;
        }
        star_.trigger();
    }
    return Result::none;
}

bool BrowseScreen::back(ui::Feedback &feedback)
{
    if (!shared_.model.has_catalog())
        return false;
    // Up one level, the focus kept: the letter jump closes, the grid goes to its chips, the
    // chips to the tab bar (false). The chip stays chosen.
    if (letters_.back())
    {
        feedback.play(audio::Cue::back);
        return true;
    }
    if (zone_ == Zone::grid && !favorites_ && !groups_.chips().empty())
    {
        zone_ = Zone::groups;
        feedback.play(audio::Cue::back);
        return true;
    }
    return false;
}

void BrowseScreen::update(float dt)
{
    Model &model = shared_.model;
    const bool reduced = shared_.settings.reduced_motion;
    age_ += dt;

    // ---- follow the list ----
    if (model.revision() != seen_revision_)
    {
        seen_revision_ = model.revision();
        remembered_.row.clear(); // the neighbours may have changed: write the spot again
        // A new or changed search opens at its first result.
        const std::string search = search_key();
        const bool new_search = search != seen_search_ && model.narrowed();
        // A search cleared: back to the place the list had before it.
        const bool search_ended = was_narrowed_ && !model.narrowed();
        seen_search_ = search;
        was_narrowed_ = model.narrowed();
        const int kept = model.position_of(focused_id_);
        const int old = grid_.focus();
        const int offset = this->count() > 0 ? grid_.view_offset() : 0;
        grid_.invalidate();
        grid_.fetch(channels_);
        const int count = this->count();
        // The focused channel kept: at the same row on screen, though channels came above it.
        // Gone (a refresh, an empty list filled again): the memory's neighbour, else the first.
        if (count > 0 && new_search)
            grid_.set_focus(0, true);
        else if (count > 0 && search_ended && restore_focus())
        {
        }
        else if (count > 0 && kept >= 0)
            grid_.place(static_cast<std::size_t>(kept), offset);
        else if (count > 0 && keep_place_)
            grid_.set_focus(static_cast<std::size_t>(std::min(old, count - 1)), true);
        else if (count > 0 && !restore_focus())
            grid_.set_focus(0, true);
        has_previous_ = false;
        swap_.running = false;
        if (kept < 0)
        {
            grid_.enter();
            empty_.enter();
        }
    }
    else
    {
        grid_.fetch(channels_);
    }
    keep_place_ = false;
    if (const std::optional<iptv::ChannelView> channel = focused())
    {
        focused_id_ = channel->id;
        model.view.focused_channel = focused_id_;
        remember_focus();
    }
    else
    {
        focused_id_.clear();
    }
    // ---- what stands in for an empty list: one of the five, or the wait ----
    inline_ = shared_.messages.inline_for(list_state());
    kids_only_ = model.has_catalog() && count() == 0 && !favorites_ && !model.filtering() &&
                 model.parental().kids_only() && model.group() != Group::recent &&
                 model.group() != Group::most_watched;
    if (kids_only_)
    {
        inline_ = {};
        // Nothing the provider offers is marked for children, or approved by a parent: an
        // empty app is not a broken one.
        empty_.title = tr("Kids-only mode is on");
        empty_.body = tr("No category is approved for kids yet. A parent can approve "
                         "categories or leave kids-only mode in Settings.");
        empty_.action.clear();
    }

    if (count() == 0 || !model.name_ordered())
        letters_.close();
    // An empty list with no button leaves only its chips to stand on; a search that fills
    // again gives the list its focus back. A button that appears is one Down away.
    if (zone_ == Zone::grid && count() == 0 && !favorites_ && model.has_catalog() &&
        !inline_button())
    {
        zone_ = Zone::groups;
        emptied_by_search_ = model.narrowed();
    }
    else if (zone_ == Zone::groups && emptied_by_search_ && count() > 0)
    {
        zone_ = Zone::grid;
        emptied_by_search_ = false;
    }
    marquee_.focus(focused_id_);
    marquee_.update(dt, reduced);

    // ---- the letters, and a held L2 or R2 ----
    rail_y_.target = rail_y(current_letter());
    rail_focus_.target = letters_.is_open() ? 1.0f : 0.0f;
    if (reduced)
    {
        rail_y_.snap(rail_y_.target);
        rail_focus_.snap(rail_focus_.target);
    }
    rail_y_.update(dt, 24.0f);
    rail_focus_.update(dt, 18.0f);

    // ---- the chips follow the lists: categories come and go, an empty list is skipped ----
    // Watching marks Recent without a new revision: the lists' own counts it.
    if (model.revision() != chips_revision_ || model.lists_revision() != chips_lists_revision_)
    {
        chips_revision_ = model.revision();
        chips_lists_revision_ = model.lists_revision();
        rebuild_chips();
    }
    if (!favorites_ && groups_.selected() != current_chip())
        groups_.select(current_chip()); // the category was chosen or cleared elsewhere

    // One focus on screen: the part that is not in use shows no ring at all.
    grid_.set_active(zone_ == Zone::grid && !letters_.is_open() && shared_.screen_focused);
    empty_.style.reduced_motion = reduced;

    // The kit fades the grid's focus and glides the chips whatever the style says: with
    // Reduce motion a long step settles them at once.
    grid_.update(dt, reduced);
    grid_.fetch(channels_); // the window where the focus ended this frame
    groups_.update(dt, reduced);
    empty_.update(dt);
    swap_.update(dt);
    star_.update(dt, 5.0f);
}

ListState BrowseScreen::list_state()
{
    const Model &model = shared_.model;
    ListState state;
    const auto *source = model.saved_source(model.selected_source_id());
    state.source = source ? source_display_name(*source) : std::string();
    state.any_source = model.is_set_up(model.active_source());
    state.has_list = model.has_catalog() || model.source_empty();
    state.loading_since = model.channels_started_ms();
    state.downloading = model.refreshing(); // not a read of the saved list
    state.cancelled = model.channels_cancelled();
    state.source_has_none =
        model.source_empty() || (model.has_catalog() && model.channel_count() == 0);
    state.items = count() > 0;
    state.query = model.query();
    const bool watched = model.group() == Group::recent || model.group() == Group::most_watched;
    state.filtered = model.filtering() || (!favorites_ && model.group() != Group::all && !watched);
    state.favorites = favorites_;
    state.watched = !favorites_ && watched;
    state.so_far =
        hold_.take(model.refresh_started_ms(), std::uint64_t{model.refresh_progress()}) / 1000u * 1000u;
    return state;
}

void BrowseScreen::draw_hero_text(ui::Canvas &canvas, const iptv::ChannelView &channel,
                                  unsigned index, bool favorite, float alpha, float dx) const
{
    if (alpha <= 0.01f)
        return;
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    const ui::Theme &theme = shared_.theme;
    const bool reduced = shared_.settings.reduced_motion;
    const float x = kMargin + dx;
    const auto rise = [&](int order) { return reduced ? 0.0f : 16.0f * (1.0f - appear(order)); };

    list.push_opacity(alpha);

    // ---- which channel, and what kind ----
    list.push_opacity(appear(0));
    const std::string kicker =
        (favorites_ ? std::string(tr("FAVORITE"))
                    : locale::fill(tr("CHANNEL %s"), {shared_.model.number_label(index)})) +
        "  \xC2\xB7  " +
        ui::upper(readable(face_for(fonts, fonts.semibold, category_text(channel)),
                           category_text(channel)));
    const ui::FontRef &kicker_face = face_for(fonts, fonts.semibold, kicker);
    ui::text(list, kicker_face, kicker_face.font->fit(kicker, 18.0f, kHeroText * 0.8f), x,
             156.0f + rise(0), 18.0f, tone::accent_text, gfx::Align::left, 4.0f);
    list.pop_opacity();

    // ---- the name: a long one first drops a size, then takes an ellipsis ----
    std::vector<std::string> notes;
    const std::string name = shown_name(fonts, channel, &notes);
    // Montserrat for the name, unless it lacks a letter of it.
    const ui::FontRef &face = title_face(fonts, name);
    list.push_opacity(appear(1));
    const float size = face.measure(name, 76.0f) <= kHeroText ? 76.0f : 58.0f;
    // Still too long: it scrolls while it has the focus (one line: the place is under it).
    const widgets::Marquee *scroll = channel.id == focused_id_ ? &marquee_ : nullptr;
    widgets::draw_long_text(list, face, name, x - 3.0f, 234.0f + rise(1), size, kHeroText,
                            theme.text, scroll, 0.0f, false);
    list.pop_opacity();

    list.push_opacity(appear(2));
    const auto time = static_cast<std::int64_t>(platform::unix_time());
    const auto *now = shared_.model.guide().now(channel.id, time);
    const auto *next = shared_.model.guide().next(channel.id, time);
    const std::string place = now    ? locale::fill(tr("Now: %s"), {now->title})
                              : next ? tr("No program on now")
                                     : place_text(channel);
    const ui::FontRef &place_face = face_for(fonts, fonts.regular, place);
    ui::text(list, place_face, place_face.font->fit(readable(place_face, place), 24.0f, kHeroText),
             x, 280.0f + rise(2), 24.0f, theme.text_muted);
    if (now || next)
    {
        const std::string line =
            next ? locale::fill(tr("Next %s · %s"), {locale::time_of_day(next->start), next->title})
                 : tr("Next: No program information");
        const auto &face = face_for(fonts, fonts.regular, line);
        ui::text(list, face, face.font->fit(line, 21, kHeroText), x, 309 + rise(2), 21,
                 theme.text_muted);
    }
    list.pop_opacity();

    // ---- what the record says about the picture, and how the last try went ----
    list.push_opacity(appear(3));
    const float chips_y = 346.0f + rise(3);
    float at = x;
    const std::string picture = resolution_label(channel);
    const auto tag = [&](std::string_view label, const Color *dot = nullptr)
    { at += widgets::draw_tag(list, fonts, theme, at, chips_y, label, dot) + 12.0f; };
    tag(picture.empty() ? tr("Auto quality") : picture);
    const char *codec = codec_label(channel);
    if (codec[0] != '\0')
        tag(codec);
    for (const std::string &note : notes)
        tag(fonts.semibold.font->fit(note, 19.0f, 220.0f));
    if (channel.playback_status == iptv::PlaybackStatus::playable)
        tag(tr("Opened last time"), &tone::good);
    else if (channel.playback_status == iptv::PlaybackStatus::failed)
        tag(tr("Did not open last time"), &tone::bad);
    list.pop_opacity();

    // ---- what Cross and Square will do ----
    list.push_opacity(appear(4));
    const float cy = 402.0f + rise(4);
    const char *action = selection_mode_ ? tr("Choose") : tr("Watch");
    const float width = 16.0f + 40.0f + 14.0f + fonts.semibold.measure(action, 27.0f) + 34.0f;
    const Rect pill{x, cy - 34.0f, width, 68.0f};
    list.shadow({pill.x, pill.y + 10.0f, pill.w, pill.h}, 34.0f, 24.0f,
                tone::black.with_alpha(0.4f));
    list.rounded_rect(pill, 34.0f, tone::cream);
    ui::draw_button(list, fonts, ui::GlyphStyle::dark(), ui::Button::cross, pill.x + 14.0f, cy,
                    40.0f);
    ui::text(list, fonts.semibold, action, pill.x + 70.0f, baseline_for(cy, 27.0f), 27.0f,
             tone::ink);
    const float star_x = pill.x + pill.w + 18.0f + 34.0f;
    list.circle(star_x, cy, 34.0f, kWhite.with_alpha(0.1f));
    list.ring(star_x, cy, 34.0f, 1.5f, kWhite.with_alpha(0.22f));
    list.star(star_x, cy - 1.0f, 15.0f + 8.0f * star_.value, favorite ? tone::accent : tone::cream,
              favorite ? 0.0f : 2.5f);
    ui::draw_button(list, fonts, ui::GlyphStyle::dark(), ui::Button::right_stick, star_x + 75, cy,
                    34);
    ui::text(list, fonts.regular, tr("Guide"), star_x + 120, baseline_for(cy, 23), 23,
             theme.text_muted);
    list.pop_opacity();

    list.pop_opacity();
}

void BrowseScreen::draw_hero_art(ui::Canvas &canvas, const iptv::ChannelView &channel,
                                 float alpha) const
{
    if (alpha <= 0.01f)
        return;
    gfx::DrawList &list = canvas.list;
    const Color accent = art_colors(channel.id).accent;
    list.push_opacity(alpha * appear(1));
    const Rect set = tv_body(kHeroArt);
    list.shadow({set.x, set.y + 26.0f, set.w, set.h}, kHeroRadius, 56.0f,
                tone::black.with_alpha(0.5f));
    list.glow(set.inset(-4.0f), kHeroRadius + 4.0f, 80.0f, accent.with_alpha(0.24f));
    const auto preview = shared_.preview.find(channel.id);
    if (preview.id)
    {
        const auto screen = draw_tv_shell(list, kHeroArt, kHeroRadius, art_colors(channel.id));
        list.rounded_rect(screen, screen.h * 0.13f, tone::screen_glass);
        // Keep the complete picture inside the curved screen, without cropping.
        const float scale =
            std::min(screen.w * 0.91f / preview.width, screen.h * 0.91f / preview.height);
        const float w = preview.width * scale, h = preview.height * scale;
        list.image(preview.id, {screen.cx() - w / 2, screen.cy() - h / 2, w, h}, {0, 0, 1, 1},
                   kWhite);
    }
    else
    {
        auto art = art_view(shared_, channel.tvg_logo, ArtRole::logo);
        const std::string name = shown_name(canvas.fonts, channel);
        art.title = name;
        art.face = &face_for(canvas.fonts, canvas.fonts.semibold, name);
        draw_tv_set(list, shared_, kHeroArt, kHeroRadius, art_colors(channel.id), art);
    }
    list.pop_opacity();
}

void BrowseScreen::draw_list_header(ui::Canvas &canvas) const
{
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    const ui::Theme &theme = shared_.theme;
    const Model &model = shared_.model;

    list.push_opacity(appear(5));
    if (favorites_)
    {
        ui::text(list, fonts.semibold, tr("Your favorites"), kMargin, baseline_for(kListY, 27.0f),
                 27.0f, theme.text);
    }
    else
    {
        groups_.draw(list, fonts, zone_ == Zone::groups && shared_.screen_focused,
                     shared_.focus_pop.value(), shared_.clock);
    }

    // ---- at the right: what narrows the list, else its order (clear of Watch above). No
    // position counter: the letters say where. ----
    const float right = kWidth - kMargin - kRailRoom; // clear of the letters
    if (!model.filtering() &&
        (model.group() == Group::recently_added || model.group() == Group::most_watched))
        ui::text(list, fonts.regular,
                 model.group() == Group::recently_added ? tr("First seen by this app, newest first")
                                                        : tr("Most watched first"),
                 right, baseline_for(kListY, 18.0f), 18.0f, theme.text_muted, gfx::Align::right);
    if (model.filtering())
    {
        const std::string summary = search_summary();
        const float room = right - (favorites_ ? 420.0f : 980.0f);
        const std::string shown = fonts.semibold.font->fit(summary, 20.0f, room - 150.0f);
        const float width = fonts.semibold.measure(shown, 20.0f);
        ui::text(list, fonts.semibold, shown, right, baseline_for(kListY, 20.0f), 20.0f, theme.text,
                 gfx::Align::right);
        ui::text(list, fonts.semibold, tr("SEARCH"), right - width - 16.0f,
                 baseline_for(kListY, 16.0f), 16.0f, tone::accent_text, gfx::Align::right, 3.0f);
    }
    list.pop_opacity();
}

bool BrowseScreen::inline_button() const
{
    return inline_.show == InlineState::Show::empty &&
           inline_.empty.action != widgets::EmptyAction::none;
}

bool BrowseScreen::act_inline(ui::Feedback &feedback, Result *result)
{
    Model &model = shared_.model;
    if (inline_.show == InlineState::Show::progress && !inline_.progress.cancel.empty() &&
        model.refreshing())
    {
        model.cancel_refresh();
        feedback.play(audio::Cue::select);
        return true;
    }
    if (inline_.show != InlineState::Show::empty)
        return false;
    switch (inline_.empty.action)
    {
    case widgets::EmptyAction::none:
        return false;
    case widgets::EmptyAction::add_source:
    case widgets::EmptyAction::go_to_sources:
        *result = Result::sources;
        break;
    case widgets::EmptyAction::try_again:
        model.refresh(true);
        break;
    case widgets::EmptyAction::clear_filters:
        model.clear_narrowing();
        model.clear_filters();
        if (!favorites_ && model.group() != Group::all)
            apply_group(group_key(Group::all));
        break;
    }
    feedback.play(audio::Cue::select);
    return true;
}

void BrowseScreen::draw_inline(ui::Canvas &canvas) const
{
    const bool focused = shared_.screen_focused && zone_ != Zone::groups;
    const float pop = shared_.focus_pop.value();
    const float cx = kMargin + kGridWidth * 0.5f;
    const float top = shared_.model.has_catalog() ? kGridTop + 40.0f : 400.0f;
    if (inline_.show == InlineState::Show::empty)
        widgets::draw_empty(canvas.list, canvas.fonts, cx, top, kGridWidth, inline_.empty, focused,
                            pop);
    else if (inline_.show == InlineState::Show::progress)
    {
        widgets::ProgressView view = inline_.progress;
        view.focused = focused;
        widgets::draw_progress(canvas.list, canvas.fonts, cx, top, view, shared_.clock,
                               shared_.settings.reduced_motion, pop);
    }
}

void BrowseScreen::draw_waiting(ui::Canvas &canvas) const
{
    // The shape of the screen while the list comes.
    gfx::DrawList &list = canvas.list;
    const Color bone = tone::skeleton_block;
    list.rounded_rect({kMargin, 140.0f, 300.0f, 18.0f}, 8.0f, bone);
    list.rounded_rect({kMargin, 180.0f, 820.0f, 64.0f}, 16.0f, bone);
    list.rounded_rect({kMargin, 262.0f, 480.0f, 26.0f}, 10.0f, bone);
    widgets::draw_skeleton_block(list, kHeroArt, kHeroRadius, shared_.clock, shared_.reduce_motion);
    const float w = (kGridWidth - (kColumns - 1) * kGapX) / kColumns;
    for (int i = 0; i < kColumns * kRowsInView; ++i)
        widgets::draw_tile_skeleton(
            list,
            {kMargin + static_cast<float>(i % kColumns) * (w + kGapX),
             kGridTop + kGridPad + static_cast<float>(i / kColumns) * (kTileHeight + kGapY), w,
             kTileHeight},
            shared_.clock, shared_.reduce_motion);
}

void BrowseScreen::draw(ui::Canvas &canvas) const
{
    const Model &model = shared_.model;
    if (!model.has_catalog())
    {
        if (inline_.show == InlineState::Show::skeleton)
            draw_waiting(canvas);
        draw_inline(canvas);
        return;
    }

    const std::optional<iptv::ChannelView> channel = focused();
    if (channel)
    {
        const unsigned index = focused_index();
        const bool favorite = model.is_favorite(*channel);
        if (swap_.running && has_previous_)
        {
            // The old lines leave quickly; the new ones land a beat later.
            const float t = swap_.progress();
            const float distance = shared_.settings.reduced_motion ? 0.0f : 1.0f;
            const float leave = tween::clamp01(t * 3.0f);
            const float arrive = tween::clamp01((t - 0.24f) / 0.76f);
            draw_hero_art(canvas, previous_, 1.0f - tween::smoothstep(leave));
            draw_hero_art(canvas, *channel, tween::smoothstep(arrive));
            draw_hero_text(canvas, previous_, previous_index_, previous_favorite_,
                           1.0f - tween::smoothstep(leave),
                           -travel_ * 36.0f * distance * tween::cubic_in(leave));
            draw_hero_text(canvas, *channel, index, favorite, tween::smoothstep(arrive),
                           travel_ * 48.0f * distance * (1.0f - tween::quint_out(arrive)));
        }
        else
        {
            draw_hero_art(canvas, *channel, 1.0f);
            draw_hero_text(canvas, *channel, index, favorite, 1.0f, 0.0f);
        }
    }
    else
    {
        // No channel to speak of: the screen's own name holds the hero's place.
        ui::Painter paint(canvas.list, canvas.fonts, shared_.theme, canvas.glass);
        canvas.list.push_opacity(appear(0));
        ui::text(canvas.list, canvas.fonts.semibold, favorites_ ? tr("FAVORITES") : tr("LIVE TV"),
                 kMargin, 156.0f, 18.0f, tone::accent_text, gfx::Align::left, 4.0f);
        paint.heading(favorites_ ? tr("Your favorite channels") : tr("Live TV"), kMargin - 3.0f,
                      234.0f, 76.0f);
        canvas.list.pop_opacity();
    }

    draw_list_header(canvas);
    if (count() == 0)
    {
        if (kids_only_)
            empty_.draw(canvas);
        else
            draw_inline(canvas);
        return;
    }
    grid_.draw(canvas);
    if (shared_.model.name_ordered())
        draw_rail(canvas);
    if (letters_.is_open())
    {
        canvas.list.rounded_rect({0.0f, 0.0f, kWidth, kHeight}, 0.0f, tone::black.with_alpha(0.5f));
        letters_.draw(canvas.list, canvas.fonts, tr("Jump to a letter"),
                      shared_.screen_focused ? shared_.focus_pop.value() : 0.0f);
    }
}

void BrowseScreen::draw_rail(ui::Canvas &canvas) const
{
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    const Model &model = shared_.model;
    const float focus = tween::clamp01(rail_focus_.value);
    const float y = rail_y_.value;

    list.push_opacity(appear(5));
    // The plate of the letter in use: orange while the list has the focus, cream while the
    // letter jump is open over it. The rail only says where the list is.
    // One pitch tall, so it never reaches over the letters beside it.
    const Rect plate{kRailX - 15.0f, y - kRailPitch * 0.5f, 30.0f, kRailPitch};
    list.rounded_rect(plate, kRailPitch * 0.5f, tone::accent);
    if (focus > 0.01f)
        list.rounded_rect(plate, kRailPitch * 0.5f, tone::cream.with_alpha(focus));
    for (int letter = 0; letter < kLetterCount; ++letter)
    {
        const char text[2] = {letter_char(letter), '\0'};
        const float cy = rail_y(letter);
        const float near = std::abs(cy - y) / kRailPitch;
        const float size = kRailText;
        // Letters with nothing under them stay, dimmed: the column keeps its shape.
        const Color color = near < 0.5f                       ? tone::ink
                            : model.letter_start(letter) >= 0 ? shared_.theme.text.with_alpha(0.88f)
                                                              : kWhite.with_alpha(0.2f);
        ui::text(list, fonts.semibold, text, kRailX, baseline_for(cy, size), size, color,
                 gfx::Align::center);
    }
    list.pop_opacity();
}

int BrowseScreen::hints(ui::Hint *out, int capacity) const
{
    const Model &model = shared_.model;
    int count = 0;
    const auto add = [&](ui::Hint hint)
    {
        if (count < capacity)
            out[count++] = hint;
    };
    // The button that stands in for the list: its verb.
    const char *verb = inline_button()                                ? inline_.empty.button.c_str()
                       : inline_.show == InlineState::Show::progress &&
                               !inline_.progress.cancel.empty()       ? inline_.progress.cancel.c_str()
                                                                      : nullptr;
    if (!model.has_catalog())
    {
        if (verb)
            add({ui::Button::cross, verb});
        return count;
    }
    if (zone_ == Zone::grid && grid_.count() == 0 && verb)
        add({ui::Button::cross, verb});
    if (zone_ == Zone::groups)
    {
        add({ui::Button::dpad, tr("Choose a list")});
    }
    else if (letters_.is_open())
    {
        // A layer: only its own actions.
        add({ui::Button::cross, tr("Choose")});
        add({ui::Button::circle, tr("Back")});
        return count;
    }
    else if (focused())
    {
        add({ui::Button::cross, selection_mode_ ? tr("Choose") : tr("Watch")});
        add({ui::Button::square,
             model.is_favorite(*focused()) ? tr("Unfavorite") : tr("Favorite")});
        if (grid_.count() > grid_.window().page()) // more than one screenful
            add({ui::Button::l2, tr("Page"), ui::Button::r2});
    }
    add({ui::Button::triangle, tr("Search")});
    if (model.narrowed())
        add({ui::Button::circle, tr("Clear the search")});
    return count;
}

} // namespace ptv
