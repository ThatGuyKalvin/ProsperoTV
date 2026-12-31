// ProsperoTV - Search and filter: a drawer over the channel list it narrows.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/i18n.hpp"
#include "tv/search_sheet.hpp"

#include "tv/draw.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_text.hpp"
#include "tv/title_text.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/progress.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace ptv
{

namespace
{

constexpr float kSheetWidth = 820.0f;
constexpr float kFieldHeight = 68.0f;
constexpr float kRowHeight = 64.0f;
constexpr float kRowGap = 12.0f;
// The results panel: its chips, then the rows.
constexpr Rect kResults{kMargin, 120.0f, 960.0f, 850.0f};
constexpr float kTypesY = 262.0f, kSourcesY = 346.0f;
constexpr float kResultH = 84.0f;
constexpr const char *kTypeKeys[] = {"all", "live", "movies", "series"};
constexpr const char *kAllSources = "all"; // the source chips' first; the others are ids

SearchType type_of(const Model::SearchResult &result)
{
    switch (result.kind)
    {
    case Model::SearchResult::Kind::movie:
        return SearchType::movies;
    case Model::SearchResult::Kind::show:
        return SearchType::series;
    default:
        return SearchType::live;
    }
}

std::string source_key(const Model::SearchResult &result)
{
    return std::to_string(result.saved_source_id);
}

} // namespace

std::string search_result_line(const Model::SearchResult &result)
{
    const auto detail = group_text(result.id, result.detail);
    auto line =
        result.source_name.empty()
            ? detail
            : source_display_name(result.saved_source_id, result.source_kind, result.source_name) +
                  " · " + detail;
    if (result.kind == Model::SearchResult::Kind::programme)
        line += " · " + locale::isolate(locale::date_time(result.programme_start));
    return line;
}

namespace
{
std::vector<ui::SelectOption> options_of(const char *any, std::span<const Facet> facets)
{
    std::vector<ui::SelectOption> options;
    options.reserve(facets.size() + 1);
    options.emplace_back(any);
    for (const Facet &facet : facets)
        options.emplace_back(facet.value, locale::count("%s channel", "%s channels", facet.count));
    return options;
}

// The option a filter value stands for: 0 is "all".
int index_of(std::span<const Facet> facets, const std::string &value)
{
    if (value.empty())
        return 0;
    for (std::size_t i = 0; i < facets.size(); ++i)
        if (equals_nocase(facets[i].value, value))
            return static_cast<int>(i) + 1;
    return 0;
}

void style_select(ui::Select &select, const ui::Theme &theme, const char *label)
{
    select.style.theme = theme;
    select.style.label = ui::SelectLabel::inside;
    select.style.field_height = kRowHeight;
    select.style.value_size = 24.0f;
    select.style.max_rows = 6;
    select.style.scrim = 0.25f;
    select.style.highlight.kind = ui::HighlightKind::ring; // the one focus ring
    select.set_label(label);
    select.set_limits({kMargin, 110.0f, kWidth - kMargin - 20.0f, 870.0f});
}

} // namespace

SearchSheet::SearchSheet(Shared &shared, widgets::Keyboard &keyboard)
    : shared_(shared), keyboard_(keyboard)
{
    const ui::Theme &theme = shared.theme;
    sheet_.style.theme = theme;
    sheet_.style.edge = ui::SheetEdge::right;
    sheet_.style.size = kSheetWidth;
    sheet_.style.padding = 48.0f;
    sheet_.style.title_size = 40.0f;
    sheet_.style.scrim = 0.55f;
    sheet_.style.scrim_color = tone::night;
    sheet_.set_title(tr("Search and filter"));
    sheet_.content = [this](ui::Canvas &canvas, const Rect &, float opacity)
    { draw_content(canvas, opacity); };

    const Rect area = this->area();
    float y = area.y + 8.0f;

    field_.style.theme = theme;
    field_.style.field_height = kFieldHeight;
    field_.style.text_size = 26.0f;
    field_.style.remember = false;
    field_.style.max_rows = 0;
    field_.style.exits.down = true;
    field_.style.exits.left = true; // to the results, for a remote without L1
    field_.style.clear_button = false; // nothing to trap the focus: Square resets, as hinted
    field_.set_placeholder(tr("Channels, movies, series, programs"));
    field_.set_bounds({area.x, y, area.w, kFieldHeight});
    y += kFieldHeight + 46.0f;

    style_select(country_, theme, tr("Country"));
    style_select(category_, theme, tr("Category"));
    style_select(language_, theme, tr("Language"));
    country_.set_bounds({area.x, y, area.w, kRowHeight});
    y += kRowHeight + kRowGap;
    category_.set_bounds({area.x, y, area.w, kRowHeight});
    y += kRowHeight + kRowGap;
    language_.set_bounds({area.x, y, area.w, kRowHeight});
    y += kRowHeight + 46.0f;

    quality_.style.theme = theme;
    quality_.style.kind = ui::TabKind::segmented;
    quality_.style.width = ui::TabWidth::fill;
    quality_.style.height = 58.0f;
    quality_.style.text_size = 22.0f;
    quality_.style.padding = 10.0f;
    std::vector<ui::TabItem> sizes;
    sizes.push_back({tr("Any")});
    for (unsigned quality = 1; quality < kQualityCount; ++quality)
        sizes.push_back({quality_filter_name(quality)});
    quality_.set_tabs(std::move(sizes));
    quality_.set_bounds({area.x, y, area.w, 58.0f});
    quality_.set_focused(false);

    for (widgets::Chips *chips : {&types_, &sources_})
    {
        chips->set_fonts(&shared.fonts);
        chips->style.max_width = 300.0f;
    }
    types_.set_bounds({kResults.x + 24.0f, kTypesY - metric::chip_h * 0.5f, kResults.w - 48.0f,
                       metric::chip_h});
    sources_.set_bounds({kResults.x + 24.0f, kSourcesY - metric::chip_h * 0.5f,
                         kResults.w - 48.0f, metric::chip_h});
    sources_.style.least = 3; // All sources and two sources
    types_.style.follow = sources_.style.follow = true;
    types_.select(kTypeKeys[0]);
    sources_.select(kAllSources);

    count_.snap(0.0f);
    sync();
}

// Where the drawer's content goes: the sheet's own content area, stopped at
// the screen's safe edge.
Rect SearchSheet::area() const
{
    Rect inside = sheet_.content_rect();
    inside.w = kWidth - kMargin - inside.x;
    return inside;
}

ui::Select &SearchSheet::select_of(Zone zone)
{
    return zone == Zone::country ? country_ : zone == Zone::category ? category_ : language_;
}

bool SearchSheet::usable(Zone zone) const
{
    const Model &model = shared_.model;
    switch (zone)
    {
    case Zone::country:
        return !model.countries().empty();
    case Zone::category:
        return !model.categories().empty();
    case Zone::language:
        return !model.languages().empty();
    case Zone::show: // greyed out with no channel to show: Reset beside it takes the step
        return model.visible_count() > 0;
    default:
        return true;
    }
}

void SearchSheet::sync()
{
    const Model &model = shared_.model;
    seen_revision_ = model.revision();
    country_.set_options(options_of(tr("All countries"), model.countries()));
    category_.set_options(options_of(tr("All categories"), model.categories()));
    language_.set_options(options_of(tr("All languages"), model.languages()));
    country_.set_index(index_of(model.countries(), model.country()));
    category_.set_index(index_of(model.categories(), model.category()));
    language_.set_index(index_of(model.languages(), model.language()));
    if (quality_.active() != static_cast<int>(model.quality()))
        quality_.set_active(static_cast<int>(model.quality()), true);
    if (field_.text() != model.query())
        field_.set_text(model.query());
}

void SearchSheet::open(ui::Feedback &feedback, SearchType type)
{
    shared_.model.begin_search();
    types_.select(kTypeKeys[static_cast<int>(type)]);
    sources_.select(kAllSources);
    results_revision_ = ~0u; // the chips again, for this type
    sync();
    sync_results();
    zone_ = Zone::field;
    keyboard_.close();
    count_.snap(static_cast<float>(shared_.model.visible_count()));
    sheet_.open(feedback);
}

void SearchSheet::dismiss()
{
    shared_.model.end_search();
    country_.dismiss();
    category_.dismiss();
    language_.dismiss();
    keyboard_.close();
    sheet_.dismiss();
}

void SearchSheet::go(Zone zone, ui::Feedback &feedback)
{
    if (zone == zone_)
        return;
    zone_ = zone;
    feedback.play(audio::Cue::focus, 1.0f, 0.4f);
}

// The next zone up (-1) or down (1) that has something to choose.
void SearchSheet::step(int direction, ui::Feedback &feedback)
{
    static constexpr Zone order[] = {Zone::field,    Zone::country, Zone::category,
                                     Zone::language, Zone::quality, Zone::show};
    constexpr int count = static_cast<int>(std::size(order));
    int at = 0;
    const Zone here = zone_ == Zone::reset ? Zone::show : zone_;
    for (int i = 0; i < count; ++i)
        if (order[i] == here)
            at = i;
    for (int next = at + direction; next >= 0 && next < count; next += direction)
        if (usable(order[next]) || order[next] == Zone::show)
        {
            go(usable(order[next]) ? order[next] : Zone::reset, feedback);
            return;
        }
    // The end of the drawer answers softly.
    if (direction != 0)
        feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
}

void SearchSheet::reset(ui::Feedback &feedback)
{
    Model &model = shared_.model;
    if (!model.filtering())
    {
        feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
        return;
    }
    model.clear_filters();
    sync();
    feedback.play(audio::Cue::erase);
}

void SearchSheet::handle(const InputFrame &input, ui::Feedback &feedback)
{
    Model &model = shared_.model;
    // The keyboard answers between two frames: the field takes its text
    // before anything compares the two.
    if (model.revision() != seen_revision_)
        sync();

    sync_results();
    const bool listing = country_.is_open() || category_.is_open() || language_.is_open();
    // L1 and R1 go through the types, wherever the focus is (an open list keeps them); a type
    // with nothing is skipped. The type chips are the same route for a remote without them.
    if (!listing && (input.is_pressed(Action::page_prev) || input.is_pressed(Action::page_next)))
    {
        if (types_.cycle(input.is_pressed(Action::page_next) ? 1 : -1, interface_rtl()))
            chosen(feedback);
        else
            feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
        return;
    }
    if (zone_ == Zone::types || zone_ == Zone::sources)
    {
        // Chips choose as the focus moves, as Live TV's do.
        widgets::Chips &chips = zone_ == Zone::types ? types_ : sources_;
        if (input.is_pressed(Action::back) || input.is_pressed(Action::north))
            sheet_.close(feedback);
        else if (input.nav == Direction::left || input.nav == Direction::right)
        {
            if (chips.move(input.nav == Direction::right ? 1 : -1))
                chosen(feedback);
            else if (input.nav == Direction::right)
                go(keyboard_.is_open() ? Zone::keys : Zone::field, feedback);
            else
                feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
        }
        else if (input.nav == Direction::down && zone_ == Zone::types && !sources_.hidden())
        {
            sources_.focus(sources_.selected());
            go(Zone::sources, feedback);
        }
        else if ((input.nav == Direction::down || input.is_pressed(Action::confirm)) &&
                 !shown_.empty())
            go(Zone::results, feedback);
        else if (input.nav == Direction::up && zone_ == Zone::sources)
        {
            types_.focus(types_.selected());
            go(Zone::types, feedback);
        }
        else if ((input.nav != Direction::none && !input.nav_repeat) ||
                 input.is_pressed(Action::confirm))
            feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
        return;
    }
    if (zone_ == Zone::results)
    {
        const int last = std::max(0, static_cast<int>(shown_.size()) - 1);
        if (input.is_pressed(Action::back) || input.is_pressed(Action::north))
            sheet_.close(feedback);
        else if (input.nav == Direction::right)
            go(keyboard_.is_open() ? Zone::keys : Zone::field, feedback);
        else if (input.nav == Direction::up && result_focus_ == 0)
        {
            widgets::Chips &chips = sources_.hidden() ? types_ : sources_;
            chips.focus(chips.selected());
            go(sources_.hidden() ? Zone::types : Zone::sources, feedback);
        }
        else if (input.nav == Direction::up)
            result_focus_ = std::max(0, result_focus_ - 1);
        else if (input.nav == Direction::down)
            result_focus_ = std::min(last, result_focus_ + 1);
        else if (input.is_pressed(Action::jump_prev))
            result_focus_ = std::max(0, result_focus_ - rows());
        else if (input.is_pressed(Action::jump_next))
            result_focus_ = std::min(last, result_focus_ + rows());
        else if (input.is_pressed(Action::confirm) && !shown_.empty())
        {
            const auto result = results_[shown_[static_cast<std::size_t>(result_focus_)]];
            const bool accepted = model.activate_search_result(result);
            if (accepted && (result.kind == Model::SearchResult::Kind::show ||
                             result.kind == Model::SearchResult::Kind::programme))
                navigation_ = result;
            if (accepted)
                sheet_.close(feedback);
            else
                feedback.play(audio::Cue::error);
        }
        result_top_ = std::clamp(result_top_, std::max(0, result_focus_ - rows() + 1), result_focus_);
        return;
    }

    if (zone_ == Zone::keys)
    {
        handle_keys(input, feedback);
        return;
    }

    // ---- an open dropdown takes everything ----
    for (const Zone zone : {Zone::country, Zone::category, Zone::language})
    {
        ui::Select &select = select_of(zone);
        const bool wanted = zone_ == zone && input.is_pressed(Action::confirm);
        if (!select.is_open() && !wanted)
            continue;
        if (select.handle(input, feedback) == ui::Event::changed)
        {
            const int index = select.index();
            const auto pick = [&](std::span<const Facet> facets) {
                return index > 0 ? facets[static_cast<std::size_t>(index - 1)].value
                                 : std::string();
            };
            if (zone == Zone::country)
                model.set_country(pick(model.countries()));
            else if (zone == Zone::category)
                model.set_category(pick(model.categories()));
            else
                model.set_language(pick(model.languages()));
            seen_revision_ = model.revision();
        }
        return;
    }

    // Triangle opened the drawer and puts it away again.
    if (input.is_pressed(Action::north))
    {
        sheet_.close(feedback);
        return;
    }
    if (sheet_.handle(input, feedback) != ui::Event::none)
        return;
    if (input.is_pressed(Action::west))
    {
        reset(feedback);
        return;
    }

    const Direction nav = input.nav;
    switch (zone_)
    {
    case Zone::results:
    case Zone::types:
    case Zone::sources:
    case Zone::keys:
        break;
    case Zone::field:
    {
        // Cross types on the keyboard in the drawer; its More characters key asks the system's.
        if (input.is_pressed(Action::confirm) && !field_.has_pick())
        {
            if (!keyboard_.is_open())
            {
                keyboard_.open();
                keyboard_.focus_character('a');
                feedback.play(audio::Cue::open);
            }
            go(Zone::keys, feedback);
            break;
        }
        if (input.nav == Direction::down && keyboard_.is_open())
        {
            go(Zone::keys, feedback);
            break;
        }
        const ui::Event event = field_.handle(input, feedback);
        if (event == ui::Event::activated && !field_.has_pick())
            model.ask_query();
        if (field_.text() != model.query())
        {
            // The field's own clear button.
            model.set_query(field_.text());
            seen_revision_ = model.revision();
        }
        if (field_.exit() == Direction::down)
            step(1, feedback);
        else if (field_.exit() == Direction::left)
        {
            if (shown_.empty())
                types_.focus(types_.selected());
            go(shown_.empty() ? Zone::types : Zone::results, feedback);
        }
        break;
    }
    case Zone::country:
    case Zone::category:
    case Zone::language:
        if (nav == Direction::up)
            step(-1, feedback);
        else if (nav == Direction::down)
            step(1, feedback);
        break;
    case Zone::quality:
        if (nav == Direction::up)
        {
            step(-1, feedback);
        }
        else if (nav == Direction::down)
        {
            step(1, feedback);
        }
        else if (quality_.handle(input, feedback) == ui::Event::changed)
        {
            model.set_quality(static_cast<unsigned>(quality_.active()));
            seen_revision_ = model.revision();
        }
        break;
    case Zone::show:
    case Zone::reset:
        if (nav == Direction::up)
        {
            step(-1, feedback);
        }
        else if (nav == Direction::left || nav == Direction::right)
        {
            const Zone other = nav == Direction::right ? Zone::reset : Zone::show;
            if (other == zone_ || !usable(other))
                feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
            else
                go(other, feedback);
        }
        else if (nav == Direction::down)
        {
            feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f);
        }
        else if (input.is_pressed(Action::confirm))
        {
            if (zone_ == Zone::show && model.visible_count() == 0)
            {
                feedback.play(audio::Cue::error, 1.0f, 0.4f, 0.6f); // no channel to show
                break;
            }
            press_.trigger();
            if (zone_ == Zone::show)
            {
                feedback.play(audio::Cue::select, 1.0f, 0.4f);
                sheet_.close(feedback);
            }
            else
            {
                reset(feedback);
            }
        }
        break;
    }
}

void SearchSheet::update(float dt)
{
    const Model &model = shared_.model;
    const bool reduced = shared_.settings.reduced_motion;
    // The keyboard, a download or the list behind may have changed the answer.
    if (model.revision() != seen_revision_)
        sync();
    if (asked_more_ && model.query() != query_before_)
    {
        asked_more_ = false;
        keyboard_.close();
        zone_ = Zone::field;
    }
    if (zone_ == Zone::keys && !keyboard_.is_open())
        zone_ = Zone::field;
    if (!usable(zone_))
        zone_ = zone_ == Zone::show ? Zone::reset : Zone::field;

    const bool open = sheet_.is_open();
    if (open && !model.searching() && !model.refresh_running())
        shared_.model.begin_search();
    if (!open && model.searching())
        shared_.model.end_search();
    if (open)
        sync_results();
    field_.set_active(open && zone_ == Zone::field);
    country_.set_active(open && zone_ == Zone::country);
    category_.set_active(open && zone_ == Zone::category);
    language_.set_active(open && zone_ == Zone::language);
    // An open list holds the one ring; its field gives its own up meanwhile.
    for (ui::Select *select : {&country_, &category_, &language_})
        select->style.focus_ring = !select->is_open();
    quality_.set_focused(open && zone_ == Zone::quality);
    show_focus_.target = open && zone_ == Zone::show ? 1.0f : 0.0f;
    reset_focus_.target = open && zone_ == Zone::reset ? 1.0f : 0.0f;
    count_.target = static_cast<float>(model.visible_count());

    for (ui::ComponentStyle *style : {static_cast<ui::ComponentStyle *>(&sheet_.style),
                                      static_cast<ui::ComponentStyle *>(&field_.style),
                                      static_cast<ui::ComponentStyle *>(&country_.style),
                                      static_cast<ui::ComponentStyle *>(&category_.style),
                                      static_cast<ui::ComponentStyle *>(&language_.style),
                                      static_cast<ui::ComponentStyle *>(&quality_.style)})
        style->reduced_motion = reduced;

    sheet_.update(dt);
    field_.update(dt);
    country_.update(dt);
    category_.update(dt);
    language_.update(dt);
    quality_.update(dt);
    const float omega = reduced ? 60.0f : shared_.theme.omega;
    show_focus_.update(dt, omega);
    reset_focus_.update(dt, omega);
    press_.update(dt, 10.0f);
    count_.update(dt, reduced ? 60.0f : 10.0f);
    types_.update(dt, reduced);
    sources_.update(dt, reduced);
}

void SearchSheet::hints(widgets::HintBar &bar) const
{
    if (!sheet_.is_open())
        return;
    if (country_.is_open() || category_.is_open() || language_.is_open())
    {
        bar.add(ui::Button::cross, tr("Choose"));
        bar.add(ui::Button::circle, tr("Close the list"));
        return;
    }
    switch (zone_)
    {
    case Zone::results:
        if (!shown_.empty())
            bar.add(ui::Button::cross, tr("Open"));
        break;
    case Zone::types:
    case Zone::sources:
        bar.add(ui::Button::dpad, zone_ == Zone::types ? tr("Change type") : tr("Change source"));
        break;
    case Zone::field:
        bar.add(ui::Button::cross, tr("Type"));
        break;
    case Zone::keys:
    {
        // What Cross does on the focused key; Triangle and Square are always Space and Delete.
        using Key = widgets::Keyboard::Key;
        const Key key = keyboard_.key();
        bar.add(ui::Button::cross, key == Key::character ? tr("Type")
                                   : key == Key::space   ? tr("Space")
                                   : key == Key::erase   ? tr("keyboard key|Delete")
                                   : key == Key::clear   ? tr("keyboard key|Clear")
                                                         : tr("More characters"));
        // Once each: on Space or Delete, Cross already says it.
        if (key != Key::space)
            bar.add(ui::Button::triangle, tr("Space"));
        if (key != Key::erase)
            bar.add(ui::Button::square, tr("keyboard key|Delete"));
        break;
    }
    case Zone::country:
    case Zone::category:
    case Zone::language:
        bar.add(ui::Button::cross, tr("Open the list"));
        break;
    case Zone::quality:
        bar.add(ui::Button::dpad, tr("Change"));
        break;
    case Zone::show:
    case Zone::reset:
        bar.add(ui::Button::cross, tr("Choose"));
        break;
    }
    if (zone_ != Zone::types)
        bar.add(ui::Button::l1, tr("Change type"), ui::Button::r1);
    const bool chips = zone_ == Zone::results || zone_ == Zone::types || zone_ == Zone::sources;
    if (!chips && zone_ != Zone::keys && shared_.model.filtering())
        bar.add(ui::Button::square, tr("Reset"));
    // Back closes the keyboard first.
    bar.add(ui::Button::circle, on_keys() ? tr("Back") : tr("Close"));
}

void SearchSheet::draw_unlisted(ui::Canvas &canvas, const Rect &row, const char *label) const
{
    // A playlist that does not say where its channels are from offers nothing
    // to choose: the row says so instead of opening an empty list.
    gfx::DrawList &list = canvas.list;
    const ui::Theme &theme = shared_.theme;
    list.bordered_rect(row, 16.0f, kWhite.with_alpha(0.03f), 1.5f, kWhite.with_alpha(0.08f));
    ui::text(list, canvas.fonts.regular, label, row.x + 20.0f, baseline_for(row.cy(), 24.0f), 24.0f,
             theme.text_muted.with_alpha(0.6f));
    ui::text(list, canvas.fonts.regular, tr("Not listed by this source"), row.x + row.w - 20.0f,
             baseline_for(row.cy(), 22.0f), 22.0f, theme.text_muted.with_alpha(0.6f),
             gfx::Align::right);
}

void SearchSheet::draw_content(ui::Canvas &canvas, float) const
{
    gfx::DrawList &list = canvas.list;
    const ui::Fonts &fonts = canvas.fonts;
    const ui::Theme &theme = shared_.theme;
    const Model &model = shared_.model;
    ui::Painter paint(list, fonts, theme, canvas.glass);
    const Rect area = this->area();

    field_.draw(canvas);
    if (keyboard_.is_open() && zone_ == Zone::keys)
    {
        // The field's own caret shows only while it has the focus: the keys type at its end.
        const ui::SearchFieldStyle &style = field_.style;
        const bool lit = style.caret_period <= 0.0f || style.reduced_motion ||
                         std::fmod(canvas.time, style.caret_period) < style.caret_period * 0.5f;
        const Rect field = field_.bounds();
        const bool line = style.theme.underline_fields;
        const float text_x = field.x + (line ? 38.0f : 56.0f);
        const float end = std::min(paint.body_width(field_.text(), style.text_size),
                                   field.x + field.w - text_x - 24.0f);
        if (lit)
            list.rounded_rect({text_x + end + 3.0f, field.cy() - style.text_size * 0.62f, 2.5f,
                               style.text_size * 1.24f},
                              0.0f, line ? style.theme.primary : style.theme.accent);
    }
    if (keyboard_.is_open())
    {
        // In place of the filters until Back.
        keyboard_.draw(list, fonts, keys_area(), zone_ == Zone::keys,
                       shared_.focus_pop.value());
        return;
    }

    ui::text(list, fonts.semibold, tr("NARROW IT DOWN"), area.x, country_.bounds().y - 16.0f, 16.0f,
             theme.text_muted, gfx::Align::left, 3.0f);
    if (usable(Zone::country))
        country_.draw(canvas);
    else
        draw_unlisted(canvas, country_.bounds(), tr("Country"));
    if (usable(Zone::category))
        category_.draw(canvas);
    else
        draw_unlisted(canvas, category_.bounds(), tr("Category"));
    if (usable(Zone::language))
        language_.draw(canvas);
    else
        draw_unlisted(canvas, language_.bounds(), tr("Language"));

    ui::text(list, fonts.semibold, tr("PICTURE SIZE"), area.x, quality_.bounds().y - 16.0f, 16.0f,
             theme.text_muted, gfx::Align::left, 3.0f);
    quality_.draw(canvas);

    // ---- the answer ----
    const float answer = quality_.bounds().y + quality_.bounds().h + 78.0f;
    const unsigned shown = static_cast<unsigned>(std::lround(std::max(count_.value, 0.0f)));
    const float number =
        ui::text(list, fonts.mono, locale::number(shown), area.x, answer, 56.0f, theme.text);
    ui::text(list, fonts.regular,
             locale::count("channel matches", "channels match", shown), // as the number reads
             area.x + number + 18.0f, answer - 4.0f, 26.0f, theme.text_muted);

    // ---- what to do with it ----
    const float buttons = answer + 34.0f;
    const float gap = 16.0f;
    const float show_width = (area.w - gap) * 0.62f;
    const Rect show{area.x, buttons, show_width, 68.0f};
    const Rect reset{area.x + show_width + gap, buttons, area.w - show_width - gap, 68.0f};
    draw_focus(list, show, paint.control_radius(show), FocusKind::small, show_focus_.value);
    draw_focus(list, reset, paint.control_radius(reset), FocusKind::small, reset_focus_.value);
    paint.button(show, tr("Show the channels"), ui::ButtonKind::primary,
                 {show_focus_.value, zone_ == Zone::show ? press_.value : 0.0f,
                  model.visible_count() == 0});
    paint.button(
        reset, tr("Reset"), ui::ButtonKind::secondary,
        {reset_focus_.value, zone_ == Zone::reset ? press_.value : 0.0f, !model.filtering()});

    // The lists open over everything else in the drawer.
    country_.draw_popover(canvas);
    category_.draw_popover(canvas);
    language_.draw_popover(canvas);
}

void SearchSheet::draw(ui::Canvas &canvas) const
{
    sheet_.draw(canvas);
    if (sheet_.is_open())
        draw_results(canvas);
}

Rect SearchSheet::keys_area() const
{
    const Rect field = field_.bounds();
    return {field.x, field.y + field.h + 36.0f, widgets::Keyboard::width(),
            widgets::Keyboard::height()};
}

void SearchSheet::handle_keys(const InputFrame &input, ui::Feedback &feedback)
{
    Model &model = shared_.model;
    // Back on the keys after More characters: the system keyboard was cancelled.
    asked_more_ = false;
    // Triangle and Square are the keyboard's (Space and Delete) while it has the focus.
    std::string text = model.query();
    switch (keyboard_.handle(input, feedback, text, kSearchBytes - 1u))
    {
    case widgets::Keyboard::Result::typed:
        model.set_query(text);
        field_.set_text(model.query());
        seen_revision_ = model.revision();
        break;
    case widgets::Keyboard::Result::closed:
        zone_ = Zone::field; // Back: the field that opened it
        break;
    case widgets::Keyboard::Result::up:
        go(Zone::field, feedback);
        break;
    case widgets::Keyboard::Result::edge:
        if (shown_.empty())
            types_.focus(types_.selected());
        go(shown_.empty() ? Zone::types : Zone::results, feedback);
        break;
    case widgets::Keyboard::Result::more:
        // The system keyboard takes over. Cancelled, it leaves the keys as they were, on More
        // characters; its answer closes them and lands on the field (update()).
        if (model.ask_query())
        {
            asked_more_ = true;
            query_before_ = model.query();
        }
        break;
    default:
        break;
    }
}

std::optional<Model::SearchResult> SearchSheet::take_navigation()
{
    auto result = std::move(navigation_);
    navigation_.reset();
    return result;
}
void SearchSheet::sync_results()
{
    const auto &model = shared_.model;
    const bool same = results_revision_ == model.revision() &&
                      local_revision_ == model.local_search_revision() &&
                      results_query_ == model.query() &&
                      discovery_generation_ == model.discovery_generation();
    if (same && discovery_revision_ == model.discovery_revision())
        return;
    std::optional<Model::SearchResult> focused;
    if (!shown_.empty() && results_query_ == model.query())
        focused = results_[shown_[static_cast<std::size_t>(result_focus_)]];
    std::size_t next = 0;
    bool cut = false;
    auto more = model.discovery_results(model.query(), same ? discovery_next_ : 0, &next, &cut);
    if (!same)
    {
        // Another query, filter, list or round of the other sources: all of it again.
        results_ = model.local_search_results(model.query(), &truncated_);
        std::fill(std::begin(kind_counts_), std::end(kind_counts_), 0u);
        for (const auto &result : results_)
            ++kind_counts_[static_cast<unsigned>(result.kind)];
    }
    // A source that answers is added to what is held: nothing is searched again.
    for (auto &result : more)
        if (++kind_counts_[static_cast<unsigned>(result.kind)] <= Model::kSearchLimit)
            results_.push_back(std::move(result));
        else
            truncated_ = true;
    truncated_ = truncated_ || cut;
    discovery_next_ = next;
    results_query_ = model.query();
    results_revision_ = model.revision();
    local_revision_ = model.local_search_revision();
    discovery_revision_ = model.discovery_revision();
    discovery_generation_ = model.discovery_generation();
    refilter(focused);
}

// The chips and the rows they show, from the results held; the focused result stays.
void SearchSheet::refilter(const std::optional<Model::SearchResult> &focused)
{
    sync_chips();
    result_focus_ = 0;
    if (focused)
        for (unsigned i = 0; i < shown_.size(); ++i)
        {
            const auto &result = results_[shown_[i]];
            if (result.id == focused->id && result.kind == focused->kind &&
                result.programme_start == focused->programme_start &&
                result.source_id == focused->source_id &&
                result.saved_source_id == focused->saved_source_id)
                result_focus_ = static_cast<int>(i);
        }
    result_top_ = std::clamp(result_top_, std::max(0, result_focus_ - rows() + 1), result_focus_);
    if ((zone_ == Zone::sources && sources_.hidden()) ||
        (zone_ == Zone::results && shown_.empty()))
    {
        types_.focus(types_.selected());
        zone_ = Zone::types;
    }
}

// A chip chosen: the held results again under it, from the top.
void SearchSheet::chosen(ui::Feedback &feedback)
{
    feedback.play(audio::Cue::focus, 1.0f, 0.4f);
    refilter({});
    result_top_ = 0;
}

bool SearchSheet::shows(const Model::SearchResult &result) const
{
    const std::string &type = types_.selected();
    if (type != kTypeKeys[0] && type != kTypeKeys[static_cast<int>(type_of(result))])
        return false;
    return sources_.selected() == kAllSources || sources_.hidden() ||
           sources_.selected() == source_key(result);
}

void SearchSheet::sync_chips()
{
    // A source chip for each source with results of the chosen type, in source order.
    const Model &model = shared_.model;
    unsigned counts[4]{};
    // All sources turns while other sources are still to answer.
    std::vector<widgets::Chip> sources{
        {kAllSources, tr("All sources"),
         model.search_loading() ? widgets::ChipState::loading : widgets::ChipState::on}};
    const auto add_source = [&](std::int64_t id, const std::string &name, int kind)
    {
        const std::string key = std::to_string(id);
        for (const auto &chip : sources)
            if (chip.key == key)
                return;
        sources.push_back({key, source_display_name(id, kind, name)});
    };
    const std::string &type = types_.selected();
    for (const auto &source : model.saved_sources())
        for (const auto &result : results_)
            if (result.saved_source_id == source.id &&
                (type == kTypeKeys[0] || type == kTypeKeys[static_cast<int>(type_of(result))]))
            {
                add_source(source.id, source.name, source.kind);
                break;
            }
    for (const auto &result : results_)
        ++counts[static_cast<int>(type_of(result))];
    counts[0] = static_cast<unsigned>(results_.size());
    // The chosen source with nothing of this type: all of them again, never a neighbour (the
    // chips choose as the focus moves, so this comes before the chip goes).
    if (std::none_of(sources.begin(), sources.end(),
                     [&](const widgets::Chip &chip) { return chip.key == sources_.selected(); }))
        sources_.select(kAllSources);
    sources_.set(std::move(sources));

    // Before a query every type a source can hold stays open, for its own prompt; after one,
    // only the types with matches. Tuners hold no films or series.
    bool on_demand = false;
    for (const auto &source : model.saved_sources())
        on_demand = on_demand || (source.kind >= 1 && source.kind <= 3);
    const bool open = model.query().empty();
    std::vector<widgets::Chip> types;
    const char *names[] = {tr("All"), tr("Live TV"), tr("Movies"), tr("Series")};
    for (int i = 0; i < 4; ++i)
        types.push_back({kTypeKeys[i], names[i],
                         i == 0 || counts[i] > 0 || types_.selected() == kTypeKeys[i] ||
                                 (open && (i == 1 || on_demand))
                             ? widgets::ChipState::on
                             : widgets::ChipState::disabled});
    types_.set(std::move(types));

    shown_.clear();
    for (unsigned i = 0; i < results_.size(); ++i)
        if (shows(results_[i]))
            shown_.push_back(i);
}

std::string SearchSheet::empty_text() const
{
    const Model &model = shared_.model;
    if (!results_.empty())
        return tr("Nothing of this type. Other types have matches: choose one above, or press L1 "
                  "or R1.");
    if (model.query().empty())
    {
        // The prompt names the type Search is on.
        const std::string &type = types_.selected();
        if (type == kTypeKeys[1])
            return tr("Enter a channel or program name to search Live TV.");
        if (type == kTypeKeys[2])
            return tr("Enter a movie title to search Movies.");
        if (type == kTypeKeys[3])
            return tr("Enter a series title to search Series.");
    }
    return model.search_empty_text();
}

std::vector<Model::SearchResult> SearchSheet::shown_results() const
{
    std::vector<Model::SearchResult> out;
    for (const unsigned i : shown_)
        out.push_back(results_[i]);
    return out;
}

float SearchSheet::results_top() const
{
    // With two saved sources or more the source chips' row is kept, so the rows never jump.
    int saved = 0;
    for (const auto &source : shared_.model.saved_sources())
        saved += source.kind >= 1 && source.kind <= 5 ? 1 : 0;
    const bool row = !sources_.hidden() || saved > 1;
    return (row ? kSourcesY : kTypesY) + metric::chip_h * 0.5f + 18.0f;
}

int SearchSheet::rows() const
{
    return static_cast<int>((820.0f - results_top()) / kResultH);
}

namespace
{
ArtRole art_role(const Model::SearchResult &result)
{
    using Kind = Model::SearchResult::Kind;
    return result.kind == Kind::movie || result.kind == Kind::show ? ArtRole::poster
                                                                   : ArtRole::logo;
}
} // namespace

std::vector<ArtWant> SearchSheet::image_urls() const
{
    std::vector<ArtWant> urls;
    if (!is_open())
        return urls;
    const auto add = [&](int i, ArtPriority priority)
    {
        if (i < 0 || i >= static_cast<int>(shown_.size()))
            return;
        const auto &result = results_[shown_[static_cast<std::size_t>(i)]];
        if (!result.art.empty() &&
            std::none_of(urls.begin(), urls.end(),
                         [&](const ArtWant &want) { return want.url == result.art; }))
            urls.emplace_back(result.art, art_role(result), priority);
    };
    if (zone_ == Zone::results)
        add(result_focus_, ArtPriority::focused);
    for (int i = result_top_; i < result_top_ + rows(); ++i)
        add(i, ArtPriority::visible);
    for (int i = result_top_ + rows(); i < result_top_ + 2 * rows(); ++i)
        add(i, ArtPriority::prefetch);
    return urls;
}

void SearchSheet::draw_results(ui::Canvas &canvas) const
{
    const auto &theme = shared_.theme;
    gfx::DrawList &list = canvas.list;
    draw_glass(canvas, theme, kResults, 24);
    ui::text(list, canvas.fonts.semibold, tr("Search results"), kMargin + 24, 170, 32, theme.text);
    ui::text(list, canvas.fonts.regular,
             tr("All saved sources · Channel filters apply to live channels"), kMargin + 24, 205,
             20, theme.text_muted);
    types_.draw(list, canvas.fonts, zone_ == Zone::types, shared_.focus_pop.value(),
                shared_.clock);
    sources_.draw(list, canvas.fonts, zone_ == Zone::sources, shared_.focus_pop.value(),
                  shared_.clock);
    const char *kinds[] = {tr("Live"), tr("Movie"), tr("result tag|Series"), tr("Program")};
    const float top = results_top();
    for (int i = result_top_; i < static_cast<int>(shown_.size()) && i < result_top_ + rows(); ++i)
    {
        const auto &result = results_[shown_[static_cast<std::size_t>(i)]];
        const float y = top + static_cast<float>(i - result_top_) * kResultH;
        const bool focused = zone_ == Zone::results && i == result_focus_;
        if (focused)
            draw_focus(list, {kMargin + 12, y, 936, 78}, 12, FocusKind::stacked,
                       shared_.focus_pop.value());
        list.rounded_rect({kMargin + 12, y, 936, 78}, 12, kWhite.with_alpha(focused ? .15f : .03f));
        // The kind, its picture if it has one, then its words: no gap where none is.
        const char *kind = kinds[unsigned(result.kind)];
        ui::text(list, canvas.fonts.semibold, kind, kMargin + 26, y + 32, 18, tone::accent_text);
        float x = kMargin + 26 + std::max(canvas.fonts.semibold.measure(kind, 18), 64.0f) + 20;
        if (!result.art.empty())
        {
            const ArtRole role = art_role(result);
            const Rect thumb = role == ArtRole::poster ? Rect{x + 26, y + 7, 43, 64}
                                                       : Rect{x, y + 13, 96, 52};
            auto art = art_view(shared_, result.art, role, focused);
            art.title = result.title;
            widgets::draw_art(list, shared_, thumb, 8, art);
            x += 96 + 20;
        }
        const float room = kMargin + 12 + 936 - 24 - x;
        const auto &title = face_for(canvas.fonts, canvas.fonts.semibold, result.title);
        const auto description = search_result_line(result);
        const auto &detail = face_for(canvas.fonts, canvas.fonts.regular, description);
        ui::text(list, title, title.font->fit(readable(title, result.title), 26, room), x, y + 32,
                 26, theme.text);
        ui::text(list, detail, detail.font->fit(readable(detail, description), 19, room), x,
                 y + 61, 19, theme.text_muted);
    }
    const Model &model = shared_.model;
    const ModelStatus wait = model.query().empty() ? ModelStatus::search_prompt : model.search_empty();
    // A list still on its way names its source and what is missing.
    const auto *source = model.saved_source(model.selected_source_id());
    const std::string name = source ? source_display_name(*source) : std::string();
    widgets::InlineMessage partial;
    if (wait == ModelStatus::search_wait_channels)
        partial = Messages::partial(ListKind::channels, name);
    else if (wait == ModelStatus::search_wait_films)
        partial = Messages::partial(ListKind::movies, name);
    else if (wait == ModelStatus::search_wait_shows)
        partial = Messages::partial(ListKind::series, name);
    else if (wait == ModelStatus::search_wait_both)
        partial.text = locale::fill(tr("%s's movies and series aren't in yet"), {name});
    else if (wait == ModelStatus::search_wait_sources)
        partial.text = tr("Other saved sources aren't in yet");
    else if (wait == ModelStatus::search_wait_guide)
        partial.text = tr("The program guide isn't in yet");
    const bool none = results_.empty() && wait == ModelStatus::search_no_matches;
    if (none)
    {
        ListState state; // a search that came back with nothing: one of the five
        state.has_list = true;
        state.query = model.query();
        widgets::draw_empty(list, canvas.fonts, kMargin + 480, top + 120, 900,
                            shared_.messages.inline_for(state).empty, false);
    }
    else if (results_.empty() && !partial.text.empty()) // the wait is the body, said once
        widgets::draw_inline(list, canvas.fonts, kMargin + 24, top + 40, 912, partial);
    else if (shown_.empty())
        ui::paragraph(list, canvas.fonts.regular, empty_text(), kMargin + 24, top + 40, 27, 900,
                      38, theme.text, 3);
    // Under results still coming, the wait; otherwise the lists' status.
    if (!results_.empty() && !partial.text.empty())
        widgets::draw_inline(list, canvas.fonts, kMargin + 24, 862, 912, partial);
    else if (partial.text.empty())
        ui::paragraph(list, canvas.fonts.regular, model.search_status(), kMargin + 24, 850, 18,
                      900, 26, theme.text_muted, 3);
    // No count before a search, nor under "No results"; one that may still grow says so.
    const bool asked = !model.query().empty() && !none;
    const std::string footer =
        truncated_ ? std::string(tr("First 250 matches per kind. Narrow the search."))
        : !asked   ? std::string()
        : wait != ModelStatus::search_no_matches
            ? locale::count("%s result so far", "%s results so far", shown_.size())
            : locale::count("%s result", "%s results", shown_.size());
    ui::text(list, canvas.fonts.regular, footer, kMargin + 24, 951, 19, theme.text_muted);
}

} // namespace ptv
