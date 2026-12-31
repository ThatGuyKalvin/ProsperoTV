// ProsperoTV - A virtual list: only the visible movies or episodes are drawn.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include "tv/vod_screen.hpp"
#include "tv/category_path.hpp"
#include "tv/draw.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_text.hpp"
#include "tv/title_text.hpp"
#include "tv/widgets/backdrop.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/skeleton.hpp"
#include "tv/widgets/tokens.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <cstdlib>
#include <initializer_list>
#include <iterator>

namespace ptv
{
namespace
{
constexpr int kRows = 7;
constexpr float kLetterX = 1274.0f;
constexpr float kLetterTop = 294.0f;
constexpr float kLetterPitch = 24.0f;
constexpr float kLetterText = 24.0f; // secondary text's least size
// The posters: five across, two rows in view, and the room their ring needs.
// 2:3, the posters' own shape, and two lines of title under each.
constexpr float kPosterW = metric::poster_w, kPosterH = metric::poster_h, kCaption = 64.0f;
constexpr float kPosterGap = 24.0f, kPosterGapX = metric::grid_gap, kGridTop = 282.0f,
                kRingRoom = 12.0f;
// The focused episode's poster beside the list, and a details page's.
constexpr Rect kSidePoster{1350, 300, 320, 480}, kDetailPoster{140, 270, 320, 480};
// An episode's still beside the list: 16:9.
constexpr Rect kSideStill{1344, 300, 480, 270};
// A series' episodes, one per row.
constexpr float kEpisodeH = 75.0f, kEpisodePitch = 85.0f, kListTop = 288.0f;
// The first is the default: the provider's newest additions, or a show's episodes in order.
constexpr const char *kSorts[] = {"Recently added", "Title A-Z", "Title Z-A", "Newest year",
                                  "Highest rating"};
constexpr int kSortCount = static_cast<int>(std::size(kSorts));
} // namespace
VodScreen::VodScreen(Shared &shared) : shared_(shared)
{
    versions_.set_fonts(shared.fonts);
    ui::GridStyle &style = grid_.style();
    style.theme = shared.theme;
    style.cell_height = kPosterH + kCaption;
    style.gap_x = kPosterGapX;
    style.gap_y = kPosterGap;
    style.padding = kRingRoom;
    style.card.focus_scale = 1.0f;
    style.card.lift = 0.0f;
    style.card.ring = false; // the one ring is drawn with the poster (draw_poster)
    style.card.glow = false;
    style.scroll_thumb = true; // where in a long letter
    style.entrance_step = 0.0f;
    style.exits.up = true;
    style.exits.right = false; // the letter jump is opened before the grid sees Right
    grid_.set_shape(5, 2);
    grid_.set_bounds({kMargin - kRingRoom, kGridTop - kRingRoom,
                      5 * kPosterW + 4 * kPosterGapX + 2 * kRingRoom,
                      2 * (kPosterH + kCaption) + kPosterGap + 2 * kRingRoom});
    grid_.cell = [this](ui::Canvas &canvas, const Rect &cell, std::size_t index,
                        const widgets::RowView *view, float focus)
    {
        if (index >= rows_.size())
            return;
        const Row &row = rows_[index];
        const bool ringed = shared_.screen_focused && !filters_open_ && !details_open_ &&
                            !letters_.is_open() && focus > 0.5f;
        const Rect box{cell.x, cell.y, kPosterW, kPosterH};
        if (view == nullptr)
        {
            widgets::draw_skeleton_block(canvas.list, box, 12, shared_.clock,
                                         shared_.reduce_motion);
            return;
        }
        if (ringed)
            draw_focus(canvas.list, box, 12, FocusKind::large, shared_.focus_pop.value());
        const bool here = static_cast<int>(index) == shared_.model.view.vod_focus;
        const auto &font = face_for(canvas.fonts, canvas.fonts.semibold, row.text);
        const std::string title = readable(font, row.text);
        widgets::TileView tile;
        tile.title = title;
        tile.title_face = &font;
        tile.art = poster_art(row, title, here);
        tile.art.face = &font;
        widgets::draw_tile(canvas.list, shared_, {cell.x, cell.y, kPosterW, cell.h},
                           widgets::TileShape::poster, tile, here ? 1.0f : 0.0f, grid_.bounds());
    };
    list_.style.bounds = {kMargin, kListTop, 1110,
                          kRows * kEpisodePitch - (kEpisodePitch - kEpisodeH)};
    list_.style.row_h = kEpisodeH;
    list_.style.gap = kEpisodePitch - kEpisodeH;
    list_.style.fill = shared.theme.surface;
    list_.style.text = shared.theme.text_muted;
    list_.style.text_focused = shared.theme.text;
    list_.style.exit_left = list_.style.exit_right = false; // edges refuse
    list_.window.set_shape(1, kRows);
    list_.text = [this](gfx::DrawList &list, const Rect &r, const widgets::RowView &view,
                        std::size_t index, const widgets::Marquee *marquee)
    {
        const auto &font = face_for(shared_.fonts, shared_.fonts.semibold, view.text);
        const std::string text = readable(font, view.text);
        const float width = r.w - 70.0f;
        const bool two = marquee && marquee->still() && font.measure(text, 25) > width;
        const bool here = static_cast<int>(index) == shared_.model.view.vod_focus;
        widgets::draw_long_text(list, font, text, r.x + 24, two ? r.y + 32 : r.y + 46, 25, width,
                                here ? shared_.theme.text : shared_.theme.text_muted, marquee, 28);
    };
}
bool VodScreen::Rows::row(std::size_t index, widgets::RowView *out)
{
    if (index >= screen.rows_.size())
        return false;
    const Row &row = screen.rows_[index];
    out->key = std::to_string(static_cast<int>(row.kind)) + ":" + std::to_string(row.item) + ":" +
               row.category;
    out->text = row.text;
    out->art = screen.art_ref(row).grp;
    return true;
}
const VodScreen::ArtRef &VodScreen::art_ref(const Row &row) const
{
    static const ArtRef kNone;
    const auto &model = shared_.model;
    if (!shows_a_title(row) || row.item >= model.vod().catalog().size())
        return kNone;
    // Once per frame: anything the answer depends on starts again.
    auto &cache = art_refs_;
    if (cache.clock != shared_.clock || cache.revision != model.vod().revision() ||
        cache.kind != model.view.vod_kind || cache.cover != model.view.vod_series_cover)
    {
        cache.clock = shared_.clock;
        cache.revision = model.vod().revision();
        cache.kind = model.view.vod_kind;
        cache.cover = model.view.vod_series_cover;
        cache.rows.clear();
    }
    const auto [at, added] = cache.rows.try_emplace(row.item);
    if (!added)
        return at->second;
    ArtRef &ref = at->second;
    const auto item = model.vod().catalog()[row.item];
    const auto &details = model.vod().details(item.id);
    const std::string_view own = details.poster.empty() ? item.tvg_logo : details.poster;
    ref.has_own = !own.empty();
    if (model.view.vod_kind == static_cast<int>(VodKind::episodes))
    {
        // Its own picture, then the series' poster: one group, so the tile never flickers.
        ref.episode = true;
        ref.grp = episode_group(item.id, own, model.view.vod_series_cover);
    }
    else
        ref.grp = std::string(own);
    return ref;
}
widgets::ArtView VodScreen::poster_art(const Row &row, std::string_view title, bool focused) const
{
    const ArtRef &ref = art_ref(row);
    widgets::ArtView view;
    if (ref.grp.empty())
        view = art_view(shared_, std::string_view(), ArtRole::poster, focused);
    else
    {
        const ArtState state = shared_.art.state(ref.grp, ArtRole::poster);
        view = art_view(shared_, state, ArtRole::poster, focused);
        // The series' poster for an episode without its own: whole, over its fill, badged.
        if (ref.episode && view.kind == widgets::ArtView::Kind::ok &&
            (!ref.has_own || state.candidate > 0))
            widgets::stand_in(view, state.fill, state.backdrop, tr("Episode"));
    }
    view.title = title;
    return view;
}
void VodScreen::follow_focus(bool snap, int offset)
{
    const auto focus = static_cast<std::size_t>(std::max(shared_.model.view.vod_focus, 0));
    if (columns() == 1)
    {
        list_.window.set_count(rows_.size());
        if (list_.window.focus() != focus || snap)
            snap ? list_.window.place(focus, offset >= 0 ? offset : kRows - 1)
                 : list_.window.set_focus(focus);
    }
    else if (columns() > 2)
    {
        grid_.fetch(source_);
        if (static_cast<std::size_t>(grid_.focus()) != focus || snap)
            snap ? grid_.place(focus, offset >= 0 ? offset : 1) : grid_.set_focus(focus, true);
    }
}
int VodScreen::view_offset() const
{
    if (columns() == 1)
        return static_cast<int>(list_.window.focus() - list_.window.top());
    return columns() > 2 ? grid_.view_offset() : 0;
}
std::string VodScreen::memory_row() const
{
    const auto &view = shared_.model.view;
    if (view.vod_kind < 0)
        return "overview";
    return std::to_string(shared_.model.selected_source_id()) + "/" +
           std::to_string(view.vod_kind) + "/" + view.vod_series + "/" + view.vod_category + "/" +
           (view.vod_all ? "all" : "") + "/" + view.vod_genre + "/" + view.vod_year + "/" +
           std::to_string(view.vod_sort) + "?" + view.vod_query;
}
std::string VodScreen::identity(const Row &row) const
{
    switch (row.kind)
    {
    case Kind::item:
        return "i:" + std::string(shared_.model.vod().catalog()[row.item].id);
    case Kind::resume:
        return "r:" + std::string(shared_.model.vod().catalog()[row.item].id);
    case Kind::category:
        return "c:" + row.category;
    default:
        return "k:" + std::to_string(static_cast<int>(row.kind));
    }
}
int VodScreen::find_identity(std::string_view id) const
{
    if (id.size() < 2)
        return -1;
    const std::string_view rest = id.substr(2);
    const auto &catalog = shared_.model.vod().catalog();
    for (std::size_t i = 0; i < rows_.size(); ++i)
    {
        const Row &row = rows_[i];
        const bool same = id[0] == 'i'   ? row.kind == Kind::item && catalog[row.item].id == rest
                          : id[0] == 'r' ? row.kind == Kind::resume && catalog[row.item].id == rest
                          : id[0] == 'c' ? row.kind == Kind::category && row.category == rest
                                         : identity(row) == id;
        if (same)
            return static_cast<int>(i);
    }
    return -1;
}
void VodScreen::remember_focus()
{
    const int focus = shared_.model.view.vod_focus;
    const Row *row = focused();
    // Rows read from a list the library has since replaced name nothing until sync().
    if (row == nullptr || revision_ != shared_.model.vod().revision())
        return;
    FocusSpot spot;
    spot.row = memory_row();
    spot.item = identity(*row);
    spot.index = focus;
    spot.offset = view_offset();
    synced_item_ = spot.item; // the viewer's moves are the place a list change keeps
    if (spot.row == remembered_.row && spot.item == remembered_.item &&
        spot.index == remembered_.index && spot.offset == remembered_.offset)
        return;
    if (focus > 0)
        spot.before = identity(rows_[static_cast<std::size_t>(focus - 1)]);
    if (static_cast<std::size_t>(focus + 1) < rows_.size())
        spot.after = identity(rows_[static_cast<std::size_t>(focus + 1)]);
    remembered_ = spot;
    shared_.session.focus.remember("vod", std::move(spot));
}
int VodScreen::columns() const
{
    return shared_.model.view.vod_kind < 0                                      ? 2
           : shared_.model.view.vod_kind == static_cast<int>(VodKind::episodes) ? 1
                                                                                : 5;
}
bool VodScreen::title_order() const
{
    const auto &view = shared_.model.view;
    return (view.vod_kind == static_cast<int>(VodKind::movies) ||
            view.vod_kind == static_cast<int>(VodKind::series)) &&
           (view.vod_sort == 1 || (view.vod_sort == 0 && undated_));
}
bool VodScreen::has_letters() const
{
    // Only a list in title order has its letters together; another sort keeps its order.
    return title_order() && !rows_.empty() &&
           std::any_of(letter_starts_.begin(), letter_starts_.end(),
                       [](int start) { return start >= 0; });
}
std::array<bool, kLetterCount> VodScreen::leads() const
{
    return letter_leads_;
}
bool VodScreen::letters_worth_opening() const
{
    const auto &view = shared_.model.view;
    return (view.vod_kind == static_cast<int>(VodKind::movies) ||
            view.vod_kind == static_cast<int>(VodKind::series)) &&
           !rows_.empty() && widgets::LetterJump::worth_opening(letter_leads_);
}
int VodScreen::current_letter() const
{
    const auto *row = focused();
    if (row && !row->key.empty() && letter_starts_[letter_of_key(row->key)] >= 0)
        return letter_of_key(row->key);
    return -1;
}
bool VodScreen::hash_last() const
{
    const int hash = letter_starts_[0];
    if (hash < 0)
        return false;
    for (int letter = 1; letter < kLetterCount; ++letter)
        if (letter_starts_[letter] >= 0 && letter_starts_[letter] < hash)
            return true;
    return false;
}
void VodScreen::enter_letters()
{
    // A layer over the list: in title order its sort and scroll stay as they are. Another sort
    // turns to title order while it is open, on the same title, where it was on screen.
    auto &view = shared_.model.view;
    if (!title_order())
    {
        const Row *row = focused();
        letters_item_ = row != nullptr ? identity(*row) : std::string();
        letters_offset_ = view_offset();
        letters_sort_ = view.vod_sort;
        view.vod_sort = 1;
        sync();
        if (const int at = find_identity(letters_item_); at >= 0)
        {
            view.vod_focus = at;
            follow_focus(true, letters_offset_);
        }
        remember_focus();
    }
    letters_.open(current_letter(), leads());
}
void VodScreen::restore_order()
{
    if (letters_sort_ < 0)
        return;
    auto &view = shared_.model.view;
    view.vod_sort = letters_sort_;
    letters_sort_ = -1;
    sync();
    if (const int at = find_identity(letters_item_); at >= 0)
    {
        view.vod_focus = at;
        follow_focus(true, letters_offset_);
    }
    remember_focus();
}
void VodScreen::jump_to(int letter)
{
    letters_sort_ = -1; // a jump keeps the title order
    if (letter < 0 || letter >= kLetterCount || letter_starts_[letter] < 0)
        return;
    shared_.model.view.vod_focus = letter_starts_[letter];
    // The letter's first row at the top of the view.
    const auto at = static_cast<std::size_t>(letter_starts_[letter]);
    if (columns() == 1)
        list_.window.place(at, 0);
    else if (columns() > 2)
        grid_.place(at, 0);
    remember_focus(); // a list change in the same frame keeps the jump
}
void VodScreen::enter()
{
    letters_.close();
    versions_.dismiss();
    if (letters_sort_ >= 0)
    {
        shared_.model.view.vod_sort = letters_sort_;
        letters_sort_ = -1;
    }
    const auto &view = shared_.model.view;
    // A canceled download stays canceled on a tab return: only Refresh asks again.
    if (view.vod_kind >= 0 && !shared_.model.vod_cancelled(view.vod_kind, view.vod_series))
        shared_.model.vod().select(static_cast<VodKind>(view.vod_kind), view.vod_series);
    sync();
}
bool VodScreen::shows_a_title(const Row &row)
{
    return row.kind == Kind::item || row.kind == Kind::resume;
}
const VodScreen::Row *VodScreen::focused() const
{
    const int focus = shared_.model.view.vod_focus;
    return focus >= 0 && static_cast<std::size_t>(focus) < rows_.size() ? &rows_[focus] : nullptr;
}
bool VodScreen::focused_plays() const
{
    const Row *row = focused();
    return row && (row->kind == Kind::resume ||
                   (row->kind == Kind::item &&
                    shared_.model.view.vod_kind != static_cast<int>(VodKind::series)));
}
void VodScreen::sync()
{
    auto &model = shared_.model;
    auto &view = model.view;
    const auto &vod = model.vod();
    model.set_vod_overview(view.vod_kind < 0);
    rows_.clear();
    parental_out_ = hidden_out_ = false;
    category_text_ = view.vod_category;
    if (view.vod_kind < 0)
        rows_ = {{Kind::movies, tr("Movies"), {}, 0, model.vod_count(VodKind::movies)},
                 {Kind::shows, tr("Series"), {}, 0, model.vod_count(VodKind::series)}};
    else
    {
        const auto &catalog = vod.catalog();
        const bool episodes = view.vod_kind == static_cast<int>(VodKind::episodes);
        std::map<std::string, std::string> categories;
        std::vector<Row> items;
        bool location_worded = view.vod_category.empty();
        for (unsigned i = 0; i < catalog.size(); ++i)
        {
            const auto item = catalog[i];
            if (!view.vod_category.empty() &&
                !category_belongs(item.group_title, view.vod_category))
                continue;
            if (!model.vod_allowed(i))
            {
                parental_out_ = true;
                continue;
            }
            // The group stays the key; an account's season is worded to show.
            const auto season = episodes ? season_text(item) : std::string{};
            if (!location_worded && item.group_title == view.vod_category)
            {
                category_text_ = season.empty() ? group_text(item.id, item.group_title) : season;
                location_worded = true;
            }
            const auto &details = vod.details(item.id);
            const auto genres = vod_genres(details.genre);
            if ((!view.vod_genre.empty() &&
                 std::find(genres.begin(), genres.end(), view.vod_genre) == genres.end()) ||
                (!view.vod_year.empty() && details.year != view.vod_year))
                continue;
            const bool searching =
                !view.vod_query.empty() || !view.vod_genre.empty() || !view.vod_year.empty();
            if (!searching && !view.vod_all)
            {
                auto child = category_trim(item.group_title);
                while (!child.empty() && category_parent(child) != view.vod_category)
                    child = category_parent(child);
                if (!child.empty() && child != view.vod_category)
                {
                    categories.emplace(std::string(child),
                                       !season.empty() ? season
                                       : child == item.group_title && category_leaf(child) == child
                                           ? group_text(item.id, child)
                                           : std::string(category_leaf(child)));
                    continue;
                }
            }
            if (model.category_hidden(item.group_title))
            {
                hidden_out_ = true;
                continue;
            }
            const bool found = contains_nocase(item.name, view.vod_query);
            if (!episodes)
            {
                if (found)
                    items.push_back({Kind::item, std::string(item.name), {}, i});
                continue;
            }
            // An episode is also found by the words the screen shows.
            auto name = episode_text(item);
            if (found || contains_nocase(locale::without_isolates(name), view.vod_query))
                items.push_back({Kind::item, std::move(name), {}, i});
        }
        const bool plain = !view.vod_all && view.vod_query.empty() && view.vod_genre.empty() &&
                           view.vod_year.empty();
        // Where the show was left, above its seasons.
        const auto resume =
            plain && view.vod_category.empty() && episodes ? model.series_resume() : std::nullopt;
        if (resume)
        {
            auto label = std::string(tr("Continue")) + " · " + episode_text(catalog[resume->index]);
            if (resume->position_us)
                label += " (" +
                         locale::count("%s min watched", "%s min watched",
                                       resume->position_us / 60000000) +
                         ")";
            rows_.push_back({Kind::resume, std::move(label), {}, resume->index});
        }
        if (plain && !catalog.empty())
            rows_.push_back({Kind::all, tr("Browse all"), {}, 0});
        std::vector<std::pair<std::string, std::string>> ordered(categories.begin(),
                                                                 categories.end());
        if (episodes)
            std::sort(ordered.begin(), ordered.end(),
                      [](const auto &left, const auto &right)
                      {
                          return left.first.size() != right.first.size()
                                     ? left.first.size() < right.first.size()
                                     : left.first < right.first;
                      });
        for (const auto &[path, name] : ordered)
            rows_.push_back({Kind::category, name, path, 0});
        // Episodes sort by the saved name, in one order for every language.
        const auto key = [&](const Row &row)
        { return episodes ? catalog[row.item].name : std::string_view(row.text); };
        std::stable_sort(items.begin(), items.end(),
                         [&](const Row &left, const Row &right)
                         {
                             const auto &a = vod.details(catalog[left.item].id);
                             const auto &b = vod.details(catalog[right.item].id);
                             // Newest first, and titles added together keep the provider's
                             // order. Titles without a date (0) follow by title, so a playlist,
                             // which gives no dates, is listed by title as before.
                             if (view.vod_sort == 0 && !episodes)
                             {
                                 const auto older = vod.added(left.item);
                                 const auto newer = vod.added(right.item);
                                 if (older != newer)
                                     return older > newer;
                                 if (older)
                                     return false;
                             }
                             if (view.vod_sort == 2)
                                 return key(left) > key(right);
                             if (view.vod_sort == 3 && a.year != b.year)
                                 return a.year > b.year;
                             if (view.vod_sort == 4 && std::strtof(a.rating.c_str(), nullptr) !=
                                                           std::strtof(b.rating.c_str(), nullptr))
                                 return std::strtof(a.rating.c_str(), nullptr) >
                                        std::strtof(b.rating.c_str(), nullptr);
                             if (episodes && view.vod_sort != 1)
                                 return catalog[left.item].source_line <
                                        catalog[right.item].source_line;
                             return key(left) < key(right);
                         });
        undated_ = !episodes && std::none_of(items.begin(), items.end(), [&](const Row &item)
                                             { return vod.added(item.item) != 0; });
        rows_.insert(rows_.end(), std::make_move_iterator(items.begin()),
                     std::make_move_iterator(items.end()));
    }
    letter_starts_.fill(-1);
    letter_leads_.fill(false);
    if (view.vod_kind == static_cast<int>(VodKind::movies) ||
        view.vod_kind == static_cast<int>(VodKind::series))
    {
        for (auto &row : rows_)
            if (row.kind == Kind::item || row.kind == Kind::category)
            {
                iptv::ChannelView named{};
                named.name = row.text;
                row.key = sort_key(named);
            }
        if (title_order())
            std::stable_sort(rows_.begin(), rows_.end(),
                             [](const Row &left, const Row &right)
                             {
                                 if (left.key.empty() || right.key.empty())
                                     return left.key.empty() && !right.key.empty();
                                 return left.key < right.key;
                             });
        for (int i = 0; i < static_cast<int>(rows_.size()); ++i)
            if (!rows_[i].key.empty() &&
                (rows_[i].kind != Kind::category || !model.category_hidden(rows_[i].category)))
            {
                const int letter = letter_of_key(rows_[i].key);
                letter_leads_[static_cast<std::size_t>(letter)] = true;
                if (title_order() && letter_starts_[letter] < 0)
                    letter_starts_[letter] = i;
            }
    }
    if (letters_.is_open() && !has_letters())
    {
        letters_.close();
        if (letters_sort_ >= 0)
        {
            // The list emptied under the letter jump: its own sort again.
            view.vod_sort = letters_sort_;
            letters_sort_ = -1;
            sync();
            return;
        }
    }
    // ---- where the focus goes ----
    // Another list (a level, a filter, a search begun or cleared) opens at its own place, or
    // its remembered neighbour; a new search at its first result. The same list keeps its
    // focused row where it went, and its scroll unless that row moved.
    const std::string row = memory_row();
    const bool new_row = row != synced_row_;
    const int before = view.vod_focus;
    int offset = -1;
    const auto position = [this](std::string_view id) { return find_identity(id); };
    const int count = static_cast<int>(rows_.size());
    if (new_row)
    {
        const bool new_search =
            !synced_row_.empty() && !view.vod_query.empty() && view.vod_query != synced_query_;
        const FocusSpot *spot = new_search ? nullptr : shared_.session.focus.find("vod", row);
        if (spot != nullptr && count > 0)
        {
            view.vod_focus = FocusMemory::seek(*spot, count, position);
            offset = spot->offset;
        }
        else if (new_search)
            view.vod_focus = 0;
        else if (!synced_item_.empty() && count > 0)
        {
            // A list without a place of its own (another sort, a filter): the same title.
            FocusSpot same;
            same.item = synced_item_;
            same.index = view.vod_focus;
            view.vod_focus = FocusMemory::seek(same, count, position);
        }
    }
    else if (!synced_item_.empty() && count > 0)
    {
        const bool same = view.vod_focus >= 0 && view.vod_focus < count &&
                          identity(rows_[static_cast<std::size_t>(view.vod_focus)]) == synced_item_;
        // Continue arriving above the first row takes the top: the viewer was at the top.
        const bool continue_on_top = before == 0 && rows_.front().kind == Kind::resume;
        if (!same && !continue_on_top)
        {
            FocusSpot spot = remembered_.row == row ? remembered_ : FocusSpot{};
            spot.item = synced_item_;
            spot.index = view.vod_focus;
            view.vod_focus = FocusMemory::seek(spot, count, position);
            offset = view_offset();
        }
    }
    if (details_open_)
    {
        const auto found = std::find_if(
            rows_.begin(), rows_.end(), [&](const Row &row)
            { return row.kind == Kind::item && vod.catalog()[row.item].id == detail_item_id_; });
        if (found == rows_.end())
            details_open_ = false;
        else
            view.vod_focus = static_cast<int>(found - rows_.begin());
    }
    view.vod_focus = std::clamp(view.vod_focus, 0, std::max(0, static_cast<int>(rows_.size()) - 1));
    grid_.invalidate();
    list_.window.invalidate();
    // A glide under way and the scroll stay, unless the list or the focused row changed.
    follow_focus(new_row || view.vod_focus != before || offset >= 0, offset);
    synced_row_ = row;
    synced_query_ = view.vod_query;
    synced_item_ = focused() != nullptr ? identity(*focused()) : std::string();
    revision_ = vod.revision();
    model_revision_ = model.revision();
    counts_revision_ = model.search_revision();
}
void VodScreen::update(float dt)
{
    shared_.model.set_vod_overview(shared_.model.view.vod_kind < 0);
    if (revision_ != shared_.model.vod().revision() ||
        model_revision_ != shared_.model.revision() ||
        counts_revision_ != shared_.model.search_revision())
        sync();
    const bool reduced = shared_.settings.reduced_motion;
    versions_.update(dt, reduced);
    refresh_versions();
    follow_focus(false);
    if (columns() == 1)
        list_.update(dt, reduced, source_);
    else if (columns() > 2)
    {
        grid_.set_active(shared_.screen_focused && !letters_.is_open());
        grid_.update(dt, reduced);
        grid_.fetch(source_);
    }
    remember_focus();
    inline_ = shared_.model.view.vod_kind >= 0 ? shared_.messages.inline_for(list_state())
                                               : overview_state();
    // What the library would add about a list shown: cut short, not saved, or not refreshed.
    note_ = {};
    if (shared_.model.view.vod_kind >= 0 && !rows_.empty())
        note_ = list_note();
}
// The library's facts about the list shown, in short words.
widgets::InlineMessage VodScreen::list_note() const
{
    const auto &model = shared_.model;
    const auto line = model.vod().status_line();
    const auto *source = model.saved_source(model.selected_source_id());
    const std::string name = source ? source_display_name(*source) : std::string();
    const int kind = model.view.vod_kind;
    switch (line.code)
    {
    case VodStatus::first_titles:
        return {model.vod().status(), false};
    case VodStatus::not_saved:
        return {tr("List not saved"), true};
    case VodStatus::no_connection:
        return {tr("Couldn't connect"), true};
    case VodStatus::list_failed:
    case VodStatus::not_started:
        if (kind == static_cast<int>(VodKind::movies))
            return {locale::fill(tr("Couldn't refresh %s's movies"), {name}), true};
        if (kind == static_cast<int>(VodKind::episodes))
            return {tr("Couldn't refresh the episodes"), true};
        return {locale::fill(tr("Couldn't refresh %s's series"), {name}), true};
    default:
        return {};
    }
}
ListState VodScreen::list_state()
{
    const auto &model = shared_.model;
    const auto &view = model.view;
    const auto &vod = model.vod();
    ListState state;
    state.kind = view.vod_kind == static_cast<int>(VodKind::movies)     ? ListKind::movies
                 : view.vod_kind == static_cast<int>(VodKind::episodes) ? ListKind::episodes
                                                                        : ListKind::series;
    const auto *source = model.saved_source(model.selected_source_id());
    state.source = source ? source_display_name(*source) : std::string();
    state.any_source = model.is_set_up(model.active_source());
    state.has_list = vod.loaded();
    state.loading_since = model.vod_started_ms();
    state.downloading = vod.downloading(); // a saved list's read has no Cancel
    state.cancelled = !state.loading_since && model.vod_cancelled(view.vod_kind, view.vod_series);
    // A source that has no on-demand lists at all has none of this kind.
    state.has_list = state.has_list || !vod.available();
    state.source_has_none = !vod.available() || (vod.loaded() && vod.catalog().empty());
    if (list_never_came())
    {
        state.has_list = state.source_has_none = false;
        state.cancelled = model.channels_cancelled();
    }
    else if (channels_coming()) // the wait, never "has none" before the list is in
    {
        state.has_list = state.source_has_none = false;
        state.loading_since = model.channels_started_ms();
        state.downloading = model.refreshing();
    }
    state.items = !rows_.empty();
    state.query = view.vod_query;
    state.filtered = !view.vod_genre.empty() || !view.vod_year.empty();
    // Said as parental rules only when they took titles out of this list.
    state.kids_only = parental_out_ && model.parental().kids_only();
    state.hidden = parental_out_ && !state.kids_only;
    state.viewer_hidden = hidden_out_;
    // The titles so far, from the line the library would say: held across download and save.
    const auto line = vod.status_line();
    std::uint64_t titles = 0;
    if (!line.args.empty() &&
        (line.code == VodStatus::downloading_films_count ||
         line.code == VodStatus::downloading_shows_count ||
         line.code == VodStatus::saving_films || line.code == VodStatus::saving_shows))
        titles = std::strtoull(line.args.front().c_str(), nullptr, 10);
    state.so_far = hold_.take(state.loading_since, titles);
    return state;
}
// The two cards stand only with something behind them: no source, or none of either, says so.
InlineState VodScreen::overview_state() const
{
    const auto &model = shared_.model;
    ListState list;
    list.any_source = model.is_set_up(model.active_source());
    list.has_list = list.items = true;
    InlineState state = shared_.messages.inline_for(list);
    const auto movies = model.vod_count(VodKind::movies), series = model.vod_count(VodKind::series);
    if (list.any_source && channels_coming())
    {
        list.has_list = list.items = false;
        list.loading_since = model.channels_started_ms();
        list.downloading = model.refreshing();
        state = shared_.messages.inline_for(list);
    }
    else if (list.any_source && list_never_came())
    {
        const auto *source = model.saved_source(model.selected_source_id());
        list.source = source ? source_display_name(*source) : std::string();
        list.has_list = list.items = false;
        list.cancelled = model.channels_cancelled();
        state = shared_.messages.inline_for(list);
    }
    else if (list.any_source &&
        (!model.vod().available() || (movies == 0u && series == 0u)))
    {
        const auto *source = model.saved_source(model.selected_source_id());
        state.show = InlineState::Show::empty;
        state.empty = {widgets::EmptyKind::no_list,
                       locale::fill(tr("%s has no movies or series"),
                                    {source ? source_display_name(*source) : std::string()}),
                       {}, widgets::EmptyAction::none, {}};
        // Parental rules or hidden categories leave them out: said as such, never as none.
        const auto movies_out = model.vod_narrowed(VodKind::movies),
                   series_out = model.vod_narrowed(VodKind::series);
        const bool parental = movies_out.parental || series_out.parental;
        if (parental || movies_out.viewer || series_out.viewer)
        {
            list.has_list = true;
            list.items = false;
            list.kids_only = parental && model.parental().kids_only();
            list.hidden = parental && !list.kids_only;
            list.viewer_hidden = !parental;
            state = shared_.messages.inline_for(list);
        }
    }
    return state;
}
bool VodScreen::act_inline(ui::Feedback &feedback)
{
    auto &model = shared_.model;
    auto &view = model.view;
    if (inline_.show == InlineState::Show::progress)
    {
        if (inline_.progress.cancel.empty())
            return false;
        if (channels_coming() && model.refreshing())
            model.cancel_refresh();
        else if (model.vod().downloading())
            model.cancel_vod(view.vod_kind, view.vod_series);
        else
            return false;
    }
    else if (inline_.show != InlineState::Show::empty)
        return false;
    else
        switch (inline_.empty.action)
        {
        case widgets::EmptyAction::none:
            return false;
        case widgets::EmptyAction::add_source:
        case widgets::EmptyAction::go_to_sources:
            wants_sources_ = true; // App opens the tab
            break;
        case widgets::EmptyAction::try_again:
            if (list_never_came())
            {
                model.refresh(true);
                break;
            }
            model.vod().select(static_cast<VodKind>(view.vod_kind), view.vod_series, true);
            break;
        case widgets::EmptyAction::clear_filters:
            view.vod_query.clear();
            view.vod_genre.clear();
            view.vod_year.clear();
            view.vod_focus = 0;
            sync();
            break;
        }
    feedback.play(audio::Cue::select);
    return true;
}
void VodScreen::draw_inline(ui::Canvas &canvas) const
{
    const bool focused = shared_.screen_focused && !filters_open_ && !details_open_;
    const float pop = shared_.focus_pop.value();
    constexpr float cx = kMargin + 560.0f, top = 420.0f;
    switch (inline_.show)
    {
    case InlineState::Show::skeleton:
        for (int i = 0; i < 10; ++i)
            widgets::draw_skeleton_block(canvas.list,
                                         {kMargin + (i % 5) * (kPosterW + kPosterGapX),
                                          kGridTop + (i / 5) * (kPosterH + kCaption + kPosterGap),
                                          kPosterW, kPosterH},
                                         12, shared_.clock, shared_.reduce_motion);
        break;
    case InlineState::Show::progress:
    {
        widgets::ProgressView view = inline_.progress;
        view.focused = focused;
        widgets::draw_progress(canvas.list, canvas.fonts, cx, top, view, shared_.clock,
                               shared_.settings.reduced_motion, pop);
        break;
    }
    case InlineState::Show::empty:
        widgets::draw_empty(canvas.list, canvas.fonts, cx, top, 1100.0f, inline_.empty, focused,
                            pop);
        break;
    case InlineState::Show::list:
    case InlineState::Show::nothing:
        break;
    }
}
void VodScreen::refresh()
{
    if (shared_.model.active_source() == iptv::SourceKind::Custom)
    {
        shared_.model.refresh(true);
        return;
    }
    const auto &view = shared_.model.view;
    if (view.vod_kind < 0)
    {
        shared_.model.set_vod_overview(true, true);
        sync();
        return;
    }
    if (view.vod_kind >= 0)
        shared_.model.vod().select(static_cast<VodKind>(view.vod_kind), view.vod_series, true);
}
bool VodScreen::back()
{
    auto &view = shared_.model.view;
    if (versions_.is_open())
    {
        versions_.close(); // the page that opened it keeps the focus
        return true;
    }
    if (details_open_)
    {
        details_open_ = false;
        return true;
    }
    if (filters_open_)
    {
        filters_open_ = false;
        return true;
    }
    if (letters_.back())
    {
        restore_order();
        return true;
    }
    if (!view.vod_query.empty())
    {
        // sync() takes the list back to its place before the search.
        view.vod_query.clear();
        sync();
        return true;
    }
    else if (view.vod_all)
        view.vod_all = false;
    else if (!view.vod_category.empty())
        view.vod_category = category_parent(view.vod_category);
    else if (view.vod_kind == static_cast<int>(VodKind::episodes))
    {
        view.vod_kind = static_cast<int>(VodKind::series);
        view.vod_series.clear();
        view.vod_series_name.clear();
        view.vod_series_cover.clear();
        shared_.model.vod().select(VodKind::series);
    }
    else if (view.vod_kind >= 0)
    {
        view.vod_kind = -1;
        shared_.model.vod().stop();
    }
    else
        return false;
    view.vod_focus = 0;
    sync();
    return true;
}
void VodScreen::handle(const InputFrame &input, ui::Feedback &feedback)
{
    handle_input(input, feedback);
    // A list change later in the frame keeps what the viewer did, not the place before.
    remember_focus();
}
void VodScreen::handle_input(const InputFrame &input, ui::Feedback &feedback)
{
    auto &model = shared_.model;
    auto &view = model.view;
    if (filters_open_)
    {
        handle_filters(input);
        return;
    }
    // The library may have changed since the last update: no index is read stale.
    refresh_versions();
    if (versions_.is_open())
    {
        if (versions_.handle(input, feedback) == widgets::SheetEvent::chosen)
        {
            const int chosen = versions_.chosen();
            if (chosen >= 0 && static_cast<std::size_t>(chosen) < versions_list_.size() &&
                model.vod_allowed(versions_list_[static_cast<std::size_t>(chosen)]))
            {
                detail_choice_ = versions_list_[static_cast<std::size_t>(chosen)];
                detail_choice_id_ = versions_ids_[static_cast<std::size_t>(chosen)];
                model.vod().request_details(*detail_choice_);
            }
        }
        return;
    }
    if (details_open_)
    {
        if (input.is_pressed(Action::menu) && takes_options())
        {
            open_versions(feedback);
            return;
        }
        if (input.is_pressed(Action::confirm) && detail_choice_ && focused_plays())
        {
            // The chosen version plays; the grid's focus stays on the title.
            details_open_ = false;
            if (model.play_vod(*detail_choice_))
                feedback.play(audio::Cue::select);
            return;
        }
        if (input.nav == Direction::down)
            detail_scroll_ = std::min(2400.0f, detail_scroll_ + 80);
        if (input.nav == Direction::up)
            detail_scroll_ = std::max(0.0f, detail_scroll_ - 80);
        if (input.is_pressed(Action::west))
        {
            details_open_ = false;
            return;
        }
        if (!input.is_pressed(Action::confirm))
            return;
        details_open_ = false;
    }
    // The letter jump is a layer: it has the controller while it is open.
    if (letters_.is_open())
    {
        const int letter = letters_.handle(input, feedback);
        if (letter >= 0)
            jump_to(letter);
        else if (!letters_.is_open())
            restore_order();
        return;
    }
    if (input.is_pressed(Action::r3) && view.vod_kind >= 0)
    {
        filters_open_ = true;
        filter_focus_ = 0;
        return;
    }
    if (input.is_pressed(Action::west) && focused() && focused()->kind == Kind::item)
    {
        details_open_ = true;
        detail_item_id_ = model.vod().catalog()[focused()->item].id;
        detail_scroll_ = 0;
        detail_choice_.reset();
        detail_choice_id_.clear();
        versions_.dismiss();
        versions_key_ = {};
        refresh_versions();
        model.vod().request_details(focused()->item);
        return;
    }
    if (input.is_pressed(Action::touch) && view.vod_all && columns() > 1)
    {
        view.vod_all = false;
        view.vod_query.clear();
        view.vod_genre.clear();
        view.vod_year.clear();
        view.vod_category.clear();
        view.vod_focus = 0;
        sync();
        return;
    }
    if (input.is_pressed(Action::touch) && focused() && focused()->kind == Kind::category &&
        view.vod_kind != static_cast<int>(VodKind::episodes))
    {
        const auto category = focused()->category;
        if (!model.parental().enabled())
            shared_.messages.block(tr("Set a parent PIN in Settings first"),
                                   tr("Locking a category needs a parent PIN."));
        else if (!model.set_category_rule(category, (model.category_rule(category, false) + 1) % 3))
            feedback.play(audio::Cue::error);
        sync();
        return;
    }
    if (input.is_pressed(Action::west) && focused() && focused()->kind == Kind::category &&
        view.vod_kind != static_cast<int>(VodKind::episodes))
    {
        const auto category = focused()->category;
        if (!model.hide_category(category, !model.category_hidden(category)))
            feedback.play(audio::Cue::error);
        sync();
        return;
    }
    if ((rows_.empty() || standing_in()) && input.is_pressed(Action::confirm) &&
        act_inline(feedback))
        return;
    if (standing_in()) // the cards are not there to choose
        return;
    const auto old = view.vod_focus;
    if (input.nav == Direction::right && !input.nav_repeat && letters_worth_opening() &&
        (view.vod_focus % columns() == columns() - 1 ||
         view.vod_focus + 1 == static_cast<int>(rows_.size())))
    {
        enter_letters();
        feedback.play(audio::Cue::open, 1.03f);
        return;
    }
    follow_focus(false);
    bool sounded = false; // the grid plays its own cues, as Live TV's does
    if (columns() == 1)
    {
        // Up at the top is the app's (the tab bar); the list never wraps.
        const widgets::ListEvent event = list_.handle(input);
        if (event == widgets::ListEvent::refused && !input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
        if (event == widgets::ListEvent::ended)
        {
            feedback.play(audio::Cue::error, 0.8f, 0.0f, 0.3f); // a short bump
            feedback.rumble(0.1f, 0.05f);
        }
        if (list_.paged() != 0)
        {
            feedback.play(audio::Cue::tab, list_.paged() > 0 ? 0.96f : 1.04f, 0.0f,
                          list_.page_held() ? 0.5f : 1.0f);
            sounded = true;
        }
        view.vod_focus = static_cast<int>(list_.window.focus());
    }
    else if (columns() > 2)
    {
        // Moves and L2/R2 pages; no edge wraps.
        grid_.handle(input, feedback);
        view.vod_focus = grid_.focus();
        sounded = true;
    }
    else
    {
        // The two cards of the overview: a short menu, as before.
        if (input.nav == Direction::up)
            view.vod_focus -= columns();
        if (input.nav == Direction::down)
            view.vod_focus += columns();
        if (input.nav == Direction::left && view.vod_focus % columns() > 0)
            --view.vod_focus;
        if (input.nav == Direction::right && view.vod_focus % columns() + 1 < columns())
            ++view.vod_focus;
    }
    view.vod_focus = std::clamp(view.vod_focus, 0, std::max(0, static_cast<int>(rows_.size()) - 1));
    if (old != view.vod_focus && !sounded)
        feedback.play(audio::Cue::focus);
    if (!input.is_pressed(Action::confirm) || !focused() || !model.vod().available())
        return;
    const auto row = *focused();
    if (row.count == 0)
    {
        feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f); // its card says it has none
        return;
    }
    if (row.kind == Kind::movies || row.kind == Kind::shows)
    {
        view.vod_genre.clear();
        view.vod_year.clear();
        view.vod_sort = 0;
        view.vod_kind =
            static_cast<int>(row.kind == Kind::movies ? VodKind::movies : VodKind::series);
        view.vod_all = true;
        model.vod().select(static_cast<VodKind>(view.vod_kind));
    }
    else if (row.kind == Kind::resume)
    {
        if (model.play_series_resume())
            feedback.play(audio::Cue::select);
        return;
    }
    else if (row.kind == Kind::category)
        view.vod_category = row.category;
    else if (row.kind == Kind::all)
        view.vod_all = true;
    else if (view.vod_kind == static_cast<int>(VodKind::series))
    {
        if (!model.vod_allowed(row.item))
            return;
        const auto show = model.vod().catalog()[row.item];
        view.vod_genre.clear();
        view.vod_year.clear();
        view.vod_sort = 0;
        view.vod_series = show.tvg_id;
        view.vod_series_name = show.name;
        view.vod_series_cover = show.tvg_logo;
        view.vod_series_group = show.group_title;
        view.vod_series_adult = show.adult;
        view.vod_kind = static_cast<int>(VodKind::episodes);
        view.vod_category.clear();
        view.vod_query.clear();
        view.vod_all = false;
        model.vod().select(VodKind::episodes, view.vod_series);
    }
    else
    {
        if (model.play_vod(row.item))
            feedback.play(audio::Cue::select);
        return;
    }
    feedback.play(audio::Cue::select);
    view.vod_focus = 0;
    sync();
}
std::vector<ArtWant> VodScreen::image_urls() const
{
    // The focused title first, then the window's art in its order and priorities.
    std::vector<ArtWant> urls;
    const auto add = [&](const std::string &group, ArtPriority priority)
    {
        if (group.empty() ||
            std::any_of(urls.begin(), urls.end(),
                        [&](const ArtWant &want) { return want.group() == group; }))
            return;
        urls.push_back(group_want(group, ArtRole::poster, priority));
    };
    // A details page shows the version chosen on it, its poster with it.
    if (const auto chosen = details_open_ ? detail_choice_ : std::nullopt;
        chosen && *chosen < shared_.model.vod().catalog().size())
        add(art_ref(Row{Kind::item, {}, {}, *chosen}).grp, ArtPriority::focused);
    if (const auto *row = focused())
        add(art_ref(*row).grp, ArtPriority::focused);
    // The grid's and the list's keys are art_ref()'s groups.
    if (columns() > 2)
        for (auto &want : grid_.art())
            add(want.url, want.priority);
    else if (columns() == 1)
        for (auto &want : list_.window.art())
            add(want.url, want.priority);
    return urls;
}
void VodScreen::draw_poster(ui::Canvas &canvas, const Row &row, const Rect &box, float ring) const
{
    if (ring > 0.0f)
        draw_focus(canvas.list, box, 12, FocusKind::large, ring);
    const auto &font = face_for(canvas.fonts, canvas.fonts.semibold, row.text);
    const std::string title = readable(font, row.text);
    auto art = poster_art(row, title, true);
    art.face = &font;
    widgets::draw_art(canvas.list, shared_, box, 12, art);
}
void VodScreen::draw(ui::Canvas &canvas) const
{
    const auto &model = shared_.model;
    const auto &view = model.view;
    const auto &fonts = canvas.fonts;
    auto &draw = canvas.list;
    const auto &theme = shared_.theme;
    // The one ring: on the list's item unless a panel or the letters have the focus.
    const bool ringed =
        shared_.screen_focused && !filters_open_ && !details_open_ && !letters_.is_open();
    const auto white = theme.text;
    const auto muted = theme.text_muted;
    const auto accent = tone::accent;
    const auto panel = theme.surface;
    const auto lit = kWhite.with_alpha(0.16f);
    const std::string heading = view.vod_kind < 0    ? tr("On demand")
                                : view.vod_kind == 0 ? tr("Movies")
                                : view.vod_kind == 1 ? tr("Series")
                                                     : view.vod_series_name;
    const auto &face = title_face(fonts, heading);
    ui::text(draw, fonts.semibold, tr("YOUR LIBRARY"), kMargin, 163, 17, tone::accent_text,
             gfx::Align::left, 3);
    ui::text(draw, face, face.font->fit(readable(face, heading), 46, 1180), kMargin, 219, 46,
             white);
    std::string location = view.vod_category.empty() ? tr("All categories") : category_text_;
    if (!view.vod_query.empty())
        location += " · " + view.vod_query;
    if (!view.vod_genre.empty())
        location += " · " + view.vod_genre;
    if (!view.vod_year.empty())
        location += " · " + view.vod_year;
    if (view.vod_kind >= 0 && view.vod_sort == 1)
        location += " · " + std::string(tr("Title A-Z"));
    const auto &location_face = face_for(fonts, fonts.regular, location);
    ui::text(draw, location_face,
             location_face.font->fit(readable(location_face, location), 21, 1160), kMargin, 252, 21,
             muted);
    if (standing_in())
        draw_inline(canvas);
    else if (view.vod_kind < 0)
    {
        ui::text(draw, fonts.regular, tr("Choose what to watch."), kMargin, 300, 25, muted);
        for (int i = 0; i < int(rows_.size()); ++i)
        {
            const auto &row = rows_[i];
            const bool selected = view.vod_focus == i;
            const Rect box{kMargin + i * 880.0f, 352, 848, 450};
            if (selected && ringed)
                draw_focus(draw, box, 24, FocusKind::large, shared_.focus_pop.value());
            draw.bordered_rect(box, 24, selected ? lit : panel, 1, theme.outline);
            for (int n = 2; n >= 0; --n)
                draw.bordered_rect({box.x + 518 + n * 37.0f, box.y + 65 + n * 24.0f, 142, 208}, 8,
                                   n == 0 ? tone::wine : tone::panel_lit, 1,
                                   tone::accent.with_alpha(0.6f));
            const auto &font = face_for(fonts, fonts.semibold, row.text);
            ui::text(draw, font, readable(font, row.text), box.x + 40, box.y + 116, 48, white);
            if (row.count == 0u) // its card says why it has none, never "0 titles"
            {
                const auto *source = model.saved_source(model.selected_source_id());
                const std::string name = source ? source_display_name(*source) : std::string();
                const auto out = model.vod_narrowed(row.kind == Kind::movies ? VodKind::movies
                                                                             : VodKind::series);
                const std::string none =
                    out.parental ? std::string(model.parental().kids_only()
                                                   ? tr("Kids-only mode is on")
                                                   : tr("Hidden by parental controls"))
                    : out.viewer ? std::string(tr("Some categories are hidden"))
                                 : locale::fill(tr(row.kind == Kind::movies ? "%s has no movies"
                                                                            : "%s has no series"),
                                                {name});
                ui::text(draw, fonts.regular, none, box.x + 42, box.y + 166, 24, muted);
            }
            ui::text(draw, fonts.semibold, tr("Browse library"), box.x + 42, box.y + 376, 25,
                     selected ? accent : muted);
        }
    }
    else if (columns() > 1)
    {
        grid_.draw(canvas);
        if (!rows_.empty() || inline_.show != InlineState::Show::empty)
            draw.rounded_rect({1320, 282, 504, 610}, 18, panel);
        if (const auto *row = focused())
        {
            const auto &font = face_for(fonts, fonts.semibold, row->text);
            ui::paragraph(draw, font, readable(font, row->text), 1352, 338, 34, 440, 43, white, 3);
            std::string metadata, plot;
            if (shows_a_title(*row))
            {
                const auto item = model.vod().catalog()[row->item];
                const auto &details = model.vod().details(item.id);
                metadata = details.year;
                if (!details.rating.empty())
                    metadata += std::string(metadata.empty() ? "" : " · ") +
                                locale::fill(tr("Rating %s"), {details.rating});
                if (!details.genre.empty())
                    metadata += (metadata.empty() ? "" : " · ") + details.genre;
                plot = details.plot;
                if (plot.empty())
                    plot = season_text(item);
                if (plot.empty())
                    plot = group_text(item.id, item.group_title);
            }
            else
            {
                metadata = tr("Collection");
                plot = tr("Open this collection to explore its titles.");
            }
            const auto &meta = face_for(fonts, fonts.regular, metadata);
            ui::paragraph(draw, meta, readable(meta, metadata), 1352, 497, 21, 440, 30,
                          tone::accent_text, 2);
            const auto &body = face_for(fonts, fonts.regular, plot);
            ui::paragraph(draw, body, readable(body, plot), 1352, 584, 24, 440, 35, muted, 6);
            ui::text(draw, fonts.semibold,
                     row->kind == Kind::item && view.vod_kind == 0 ? tr("Watch movie") : tr("Open"),
                     1352, 848, 24, white);
        }
    }
    else
    {
        list_.draw(draw, fonts, ringed, shared_.focus_pop.value());
        if (const auto *row = focused(); row && shows_a_title(*row))
            draw_poster(canvas, *row,
                        view.vod_kind == static_cast<int>(VodKind::episodes) ? kSideStill
                                                                             : kSidePoster,
                        0.0f); // the focus is on the row
    }
    if (rows_.empty())
        draw_inline(canvas);
    else if (!note_.text.empty())
        widgets::draw_inline(draw, fonts, kMargin, 951, 1180, note_);
    if (has_letters())
        draw_letters(canvas);
    if (letters_.is_open())
    {
        draw.rounded_rect({0, 0, kWidth, kHeight}, 0, tone::black.with_alpha(0.5f));
        letters_.draw(draw, fonts, tr("Jump to a letter"),
                      shared_.screen_focused ? shared_.focus_pop.value() : 0.0f,
                      letters_sort_ >= 0 ? tr("Sorted by title") : std::string_view{});
    }
    if (details_open_)
        draw_details(canvas);
    if (filters_open_)
        draw_filters(canvas);
}
void VodScreen::draw_letters(ui::Canvas &canvas) const
{
    auto &draw = canvas.list;
    const auto accent = tone::accent;
    const auto muted = shared_.theme.text_muted;
    const int selected = current_letter(); // none on "Browse all"
    const bool last = hash_last();
    for (int letter = 0; letter < kLetterCount; ++letter)
    {
        const int slot = !last ? letter : letter == 0 ? kLetterCount - 1 : letter - 1;
        const float y = kLetterTop + static_cast<float>(slot) * kLetterPitch;
        const bool available = letter_starts_[letter] >= 0;
        // Where the list is; the letter jump (Right from the last column) does the jumping.
        const bool active = available && letter == selected;
        if (active)
            draw.rounded_rect({kLetterX - 17, y - 11, 34, 22}, 7, kWhite.with_alpha(0.16f));
        const char label[]{letter_char(letter), '\0'};
        ui::text(draw, canvas.fonts.semibold, label, kLetterX, baseline_for(y, kLetterText),
                 kLetterText, active ? accent : muted.with_alpha(available ? 0.9f : 0.25f),
                 gfx::Align::center);
    }
}
int VodScreen::hints(ui::Hint *out, int capacity) const
{
    const auto only = [&](std::initializer_list<ui::Hint> hints)
    {
        const int count = std::min(capacity, static_cast<int>(hints.size()));
        std::copy_n(hints.begin(), count, out);
        return count;
    };
    if (letters_.is_open())
        return only({{ui::Button::cross, tr("Choose")}, {ui::Button::circle, tr("Back")}});
    if (filters_open_)
        return only({{ui::Button::dpad, tr("Change")},
                     {ui::Button::square, tr("Reset")},
                     {ui::Button::cross, tr("Close")}});
    if (versions_.is_open())
        return only({{ui::Button::cross, tr("Choose")}, {ui::Button::circle, tr("Back")}});
    if (details_open_ && takes_options())
        return only({{ui::Button::dpad, tr("Scroll")},
                     {ui::Button::cross, focused_plays() ? tr("Watch") : tr("Open")},
                     {ui::Button::options, tr("Version")},
                     {ui::Button::circle, tr("Back")}});
    if (details_open_)
        return only({{ui::Button::dpad, tr("Scroll")},
                     {ui::Button::cross, focused_plays() ? tr("Watch") : tr("Open")},
                     {ui::Button::circle, tr("Back")}});
    ui::Hint hints[7];
    int count = 0;
    if ((rows_.empty() && shared_.model.view.vod_kind >= 0) || standing_in())
    {
        // The button that stands in for the list.
        if (inline_.show == InlineState::Show::progress && !inline_.progress.cancel.empty())
            hints[count++] = {ui::Button::cross, inline_.progress.cancel.c_str()};
        else if (inline_.show == InlineState::Show::empty &&
                 inline_.empty.action != widgets::EmptyAction::none)
            hints[count++] = {ui::Button::cross, inline_.empty.button.c_str()};
    }
    else if (!focused() || focused()->count != 0)
        hints[count++] = {ui::Button::cross, focused_plays() ? tr("Watch") : tr("Open")};
    if (shared_.model.view.vod_kind >= 0)
    {
        if (focused() && focused()->kind == Kind::item)
            hints[count++] = {ui::Button::square, tr("Details")};
        if (shared_.model.view.vod_all && columns() > 1)
            hints[count++] = {ui::Button::touchpad, tr("Categories")};
        if (focused() && focused()->kind == Kind::category && columns() > 1)
        {
            hints[count++] = {ui::Button::square, tr("Show or hide")};
            hints[count++] = {ui::Button::touchpad, tr("Protection")};
        }
        // Filters act only on a list that came; a wait or a failure has its own button.
        if (!rows_.empty() || inline_.empty.action == widgets::EmptyAction::clear_filters)
            hints[count++] = {ui::Button::right_stick, tr("Filter and sort")};
        hints[count++] = {ui::Button::triangle, tr("Search")};
    }
    hints[count++] = {ui::Button::circle, tr("Back")};
    if (count < 6 && !standing_in() && (!rows_.empty() || shared_.model.view.vod_kind < 0))
        hints[count++] = {ui::Button::options, tr("Refresh")};
    const int copied = std::min(capacity, count);
    std::copy_n(hints, copied, out);
    return copied;
}
unsigned VodScreen::result_count() const
{
    return static_cast<unsigned>(std::count_if(rows_.begin(), rows_.end(), [](const Row &row)
                                               { return row.kind == Kind::item; }));
}
std::vector<std::string> VodScreen::result_titles() const
{
    std::vector<std::string> titles;
    for (const auto &row : rows_)
        if (row.kind == Kind::item)
            titles.push_back(row.text);
    return titles;
}
std::vector<std::string> VodScreen::category_titles() const
{
    std::vector<std::string> titles;
    for (const auto &row : rows_)
        if (row.kind == Kind::category)
            titles.push_back(row.text);
    return titles;
}
void VodScreen::handle_filters(const InputFrame &input)
{
    auto &view = shared_.model.view;
    if (input.is_pressed(Action::confirm) || input.is_pressed(Action::r3))
    {
        filters_open_ = false;
        return;
    }
    if (input.nav == Direction::up)
        filter_focus_ = std::max(0, filter_focus_ - 1);
    if (input.nav == Direction::down)
        filter_focus_ = std::min(2, filter_focus_ + 1);
    if (input.is_pressed(Action::west))
    {
        view.vod_genre.clear();
        view.vod_year.clear();
        view.vod_sort = 0;
        view.vod_focus = 0;
        sync();
        return;
    }
    const int direction = input.nav == Direction::right ? 1 : input.nav == Direction::left ? -1 : 0;
    if (!direction)
        return;
    if (filter_focus_ == 2)
        view.vod_sort = (view.vod_sort + direction + kSortCount) % kSortCount;
    else
    {
        std::set<std::string> facets;
        const auto &vod = shared_.model.vod();
        for (unsigned i = 0; i < vod.catalog().size(); ++i)
        {
            if (!shared_.model.vod_allowed(i))
                continue;
            const auto &details = vod.details(vod.catalog()[i].id);
            if (filter_focus_ == 0)
            {
                for (auto &genre : vod_genres(details.genre))
                    if (facets.size() < 256)
                        facets.insert(std::move(genre));
            }
            else if (!details.year.empty())
                facets.insert(details.year);
        }
        std::vector<std::string> choices{std::string()};
        choices.insert(choices.end(), facets.begin(), facets.end());
        auto &value = filter_focus_ == 0 ? view.vod_genre : view.vod_year;
        const auto found = std::find(choices.begin(), choices.end(), value);
        int at = found == choices.end() ? 0 : static_cast<int>(found - choices.begin());
        at = (at + direction + static_cast<int>(choices.size())) % static_cast<int>(choices.size());
        value = choices[at];
    }
    view.vod_focus = 0;
    sync();
}
void VodScreen::draw_filters(ui::Canvas &canvas) const
{
    auto &list = canvas.list;
    const auto &view = shared_.model.view;
    list.rounded_rect({220, 190, 1480, 650}, 24, tone::vod_panel);
    ui::text(list, canvas.fonts.semibold, tr("Filter and sort"), 280, 265, 38, kWhite);
    const int sort = std::clamp(view.vod_sort, 0, kSortCount - 1);
    const bool episodes = view.vod_kind == static_cast<int>(VodKind::episodes);
    const std::string values[] = {
        locale::fill(tr("Genre: %s"), {view.vod_genre.empty() ? tr("All") : view.vod_genre}),
        locale::fill(tr("Year: %s"), {view.vod_year.empty() ? tr("All") : view.vod_year}),
        locale::fill(tr("Sort: %s"),
                     {sort == 0 && episodes ? tr("Episode order") : tr(kSorts[sort])})};
    for (int i = 0; i < 3; ++i)
    {
        const float y = 310 + i * 105.0f;
        if (filter_focus_ == i && shared_.screen_focused)
            draw_focus(list, {270, y, 1380, 86}, 12, FocusKind::stacked, shared_.focus_pop.value());
        list.rounded_rect({270, y, 1380, 86}, 12, kWhite.with_alpha(0.05f));
        const auto &face = face_for(canvas.fonts, canvas.fonts.regular, values[i]);
        ui::text(list, face, face.font->fit(readable(face, values[i]), 28, 1280), 300, y + 54, 28,
                 kWhite);
    }
    ui::text(list, canvas.fonts.regular,
             tr("Filters use loaded metadata. Open a title to fetch missing details."), 280, 770,
             22, shared_.theme.text_muted);
}
void VodScreen::draw_details(ui::Canvas &canvas) const
{
    const auto shown = detail_item();
    if (!shown)
        return;
    const auto &model = shared_.model;
    const auto item = model.vod().catalog()[*shown];
    const auto &details = model.vod().details(item.id);
    auto &list = canvas.list;
    constexpr Rect kPage{90, 120, 1740, 815};
    list.rounded_rect(kPage, 24, tone::vod_panel);
    // The poster's backdrop at the page's end side, under a scrim of the page's colour.
    const Row page_row{Kind::item, {}, {}, *shown};
    if (const auto &ref = art_ref(page_row); !ref.grp.empty())
    {
        const ArtState state = shared_.art.state(ref.grp, ArtRole::poster);
        widgets::draw_backdrop(list, kPage, tone::vod_panel,
                               {state.backdrop, art_view(shared_, state, ArtRole::poster).opacity},
                               24);
    }
    const auto name = episode_text(item);
    const auto &title = face_for(canvas.fonts, canvas.fonts.semibold, name);
    ui::text(list, title, title.font->fit(readable(title, name), 36, 1610), 140, 183, 36, kWhite);
    const std::string summary =
        details.year + (details.genre.empty() ? "" : "  /  " + details.genre) +
        (details.rating.empty()
             ? ""
             : "  /  " + locale::fill(tr("Rating %s"), {details.rating + " / 10"}));
    const auto &summary_face = face_for(canvas.fonts, canvas.fonts.regular, summary);
    ui::text(list, summary_face, summary_face.font->fit(readable(summary_face, summary), 24, 1560),
             140, 230, 24, tone::accent_text);
    if (versions_list_.size() > 1)
    {
        // Which version the page is: Options changes it.
        // Its category and tell too: the name alone is the same on each.
        std::string tell;
        for (const auto &version : version_rows())
            if (version.current)
                for (const std::string *part : {&version.category, &version.tell})
                    if (!part->empty())
                        tell += (tell.empty() ? "" : " · ") + locale::isolate(*part);
        const std::string label =
            widgets::version_label(version_source_, item.name, false, tell);
        const auto &face = face_for(canvas.fonts, canvas.fonts.regular, label);
        ui::text(list, face, face.font->fit(readable(face, label), 24, 1560), 140, 800, 24,
                 tone::muted);
    }
    {
        Row named = page_row;
        named.text = std::string(item.name);
        draw_poster(canvas, named, kDetailPoster, 0.0f);
    }
    list.push_clip({510, 270, 1240, 540});
    float y = 302 - detail_scroll_;
    // No synopsis, or none to be had (a playlist's title): one quiet line either way.
    const bool told = !details.plot.empty() || model.vod().details_loading(item.id);
    const std::string plot = !details.plot.empty() ? details.plot
                             : told ? tr("Loading title details…")
                                    : tr("No synopsis supplied by the provider.");
    const auto &plot_face = face_for(canvas.fonts, canvas.fonts.regular, plot);
    y = ui::paragraph(list, plot_face, readable(plot_face, plot), 510, y, 27, 1210, 39,
                      told ? kWhite : shared_.theme.text_muted, 200) +
        35;
    if (!details.cast.empty())
    {
        const std::string cast = locale::fill(tr("Cast: %s"), {details.cast});
        const auto &cast_face = face_for(canvas.fonts, canvas.fonts.regular, cast);
        ui::paragraph(list, cast_face, readable(cast_face, cast), 510, y, 24, 1210, 36,
                      shared_.theme.text_muted, 100);
    }
    list.pop_clip();
}
std::optional<unsigned> VodScreen::detail_item() const
{
    const auto size = shared_.model.vod().catalog().size();
    const auto shown = detail_choice_ ? detail_choice_ : page_item_;
    return shown && *shown < size ? shown : std::nullopt;
}

bool VodScreen::refresh_versions()
{
    const auto &model = shared_.model;
    if (!details_open_)
    {
        if (versions_list_.empty() && !page_item_)
            return false;
        versions_list_.clear();
        versions_ids_.clear();
        page_item_.reset();
        detail_choice_.reset();
        versions_.dismiss();
        versions_key_ = {};
        return true;
    }
    auto key = std::tuple{model.vod().revision(), model.revision(), detail_item_id_};
    if (key == versions_key_)
        return false;
    versions_key_ = std::move(key);
    // The page's title by its id, never the grid's focus: a re-sort moves that.
    const auto &catalog = model.vod().catalog();
    const auto before = versions_ids_;
    versions_list_.clear();
    versions_ids_.clear();
    page_item_.reset();
    for (unsigned i = 0; i < catalog.size() && !page_item_; ++i)
        if (catalog[i].id == detail_item_id_)
            page_item_ = i;
    if (page_item_ && model.view.vod_kind == static_cast<int>(VodKind::movies))
    {
        // The same title, byte for byte (the exact rule for titles without an id), and only
        // where the grid would show it: never a locked title or one in a hidden category.
        const std::string name(catalog[*page_item_].name);
        for (unsigned i = 0; i < catalog.size(); ++i)
            if (catalog[i].name == name && model.vod_allowed(i) &&
                !model.category_hidden(catalog[i].group_title))
            {
                versions_list_.push_back(i);
                versions_ids_.emplace_back(catalog[i].id);
            }
    }
    detail_choice_.reset();
    for (std::size_t at = 0; at < versions_ids_.size(); ++at)
        if (!detail_choice_id_.empty() && versions_ids_[at] == detail_choice_id_)
            detail_choice_ = versions_list_[at];
    if (!detail_choice_)
        detail_choice_id_.clear();
    if (versions_.is_open())
    {
        // The menu again, on the version it was on; gone, or nothing left to choose: closed.
        const int focus = versions_.focus();
        const std::string focused_id =
            focus >= 0 && static_cast<std::size_t>(focus) < before.size() ? before[focus] : "";
        const auto found = std::find(versions_ids_.begin(), versions_ids_.end(), focused_id);
        if (versions_list_.size() < 2 || found == versions_ids_.end())
            versions_.dismiss();
        else
        {
            versions_.set_items(version_menu_items());
            versions_.set_focus(static_cast<int>(found - versions_ids_.begin()));
        }
    }
    else if (versions_list_.size() < 2)
        versions_.dismiss();
    return true;
}

namespace
{
// "MKV" from an address ending in .mkv, before any query; empty when it has no such ending.
std::string container_of(std::string_view url)
{
    url = url.substr(0, url.find_first_of("?#"));
    const auto slash = url.rfind('/');
    const auto dot = url.rfind('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash))
        return {};
    std::string ext(url.substr(dot + 1));
    if (ext.empty() || ext.size() > 5)
        return {};
    for (char &c : ext)
    {
        if (!std::isalnum(static_cast<unsigned char>(c)))
            return {};
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return ext;
}
} // namespace

std::vector<widgets::VersionItem> VodScreen::version_rows() const
{
    const auto &model = shared_.model;
    const auto &catalog = model.vod().catalog();
    const auto *source = model.saved_source(model.selected_source_id());
    version_source_ = source ? source_display_name(*source) : std::string();
    const auto shown = detail_item();
    std::vector<widgets::VersionItem> versions;
    for (const unsigned i : versions_list_)
    {
        if (i >= catalog.size())
            break;
        const auto entry = catalog[i];
        widgets::VersionItem version;
        version.title = std::string(entry.name);
        version.source = version_source_;
        version.category = label_text(category_leaf(entry.group_title));
        version.dot = tone::source_dot(0);
        version.current = shown && i == *shown;
        // What tells the copies apart: the container and the date added, else the place.
        std::string tell = container_of(entry.url);
        if (const auto added = model.vod().added(i); added != 0)
            tell += (tell.empty() ? "" : " · ") +
                    locale::fill(tr("Added %s"), {locale::day_month(added)});
        version.tell = std::move(tell);
        versions.push_back(std::move(version));
    }
    // Still alike (no container or date, or the same in the same category): their place.
    // Which are alike is worked out first, before any tell gains its number.
    std::vector<bool> alike(versions.size());
    for (std::size_t a = 0; a < versions.size(); ++a)
    {
        alike[a] = versions[a].tell.empty();
        for (std::size_t b = 0; b < versions.size() && !alike[a]; ++b)
            alike[a] = b != a && versions[b].category == versions[a].category &&
                       versions[b].tell == versions[a].tell;
    }
    for (std::size_t a = 0; a < versions.size(); ++a)
    {
        if (!alike[a])
            continue;
        const std::string copy =
            locale::fill(tr("Copy %s"), {locale::number(static_cast<unsigned>(a + 1))});
        versions[a].tell = versions[a].tell.empty() ? copy : versions[a].tell + " · " + copy;
    }
    return versions;
}

std::vector<widgets::MenuItem> VodScreen::version_menu_items() const
{
    auto items = widgets::version_items(version_rows());
    for (auto &item : items)
        provider_text(shared_.fonts, item, true); // the provider's title and category
    return items;
}

void VodScreen::open_versions(ui::Feedback &feedback)
{
    refresh_versions();
    const auto shown = detail_item();
    if (versions_list_.size() < 2 || !shown)
        return;
    const std::string title(shared_.model.vod().catalog()[*shown].name);
    widgets::open_versions(versions_, readable(shared_.fonts.regular, title), version_rows());
    versions_.set_items(version_menu_items());
    feedback.play(audio::Cue::open);
}

void VodScreen::draw_layers(ui::Canvas &canvas) const
{
    versions_.draw(canvas.list, canvas.fonts, shared_.focus_pop.value(), shared_.sheet_focused);
}

} // namespace ptv
