// ProsperoTV - Sources: where the channel list comes from, and how it is doing.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>

#include "tv/shared.hpp"
#include "tv/widgets/button.hpp"
#include "tv/widgets/load_timer.hpp"
#include "tv/widgets/progress.hpp"
#include "ui/components/list.hpp"
#include "ui/glyphs.hpp"

namespace ptv
{

class SourcesScreen
{
  public:
    explicit SourcesScreen(Shared &shared);

    // Replays the entrance, with the focus where it was.
    void enter();
    // Everything but Back, unless a panel or the source menu owns the input.
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void update(float dt);
    void draw(ui::Canvas &canvas) const;
    int hints(ui::Hint *out, int capacity) const;
    std::int64_t focused_id() const;
    // Remove's dialog was answered with Remove.
    void remove(std::int64_t id, ui::Feedback &feedback);
    bool choosing_user_agent() const
    {
        return http_source_ != 0;
    }
    bool choosing_timing() const
    {
        return timing_source_ != 0;
    }
    // Tests: the rows as drawn.
    const std::vector<ui::ListItem> &rows() const
    {
        return list_.items();
    }
    bool in_menu() const
    {
        return menu_source_ != 0;
    }
    int menu_row() const
    {
        return action_;
    }
    // The focused address's rows as the panel shows them (for tests).
    const widgets::ButtonGroup &host_buttons() const
    {
        return host_buttons_;
    }
    bool in_host_menu() const
    {
        return host_menu_;
    }
    bool in_addresses() const
    {
        return hosts_source_ != 0;
    }
    // A panel or menu that owns the controller, Circle and L1/R1 included.
    bool owns_input() const
    {
        return choosing_user_agent() || choosing_timing() || in_menu() || in_addresses();
    }
    bool at_top() const
    {
        return !owns_input() && list_.focus() <= 0;
    }

  private:
    enum class Act : std::uint8_t
    {
        edit,
        addresses,
        schedule,
        timing,
        guide,
        http,
        remove
    };

    void sync();
    void sync_timing();
    // The focused source's menu rows, in order.
    std::vector<Act> menu_rows() const;
    // Refused while an update runs (said on the verb); Cross on a failed source tries again.
    bool busy_act(Act act) const;
    bool try_again(std::int64_t id) const;
    std::string refusal_reason() const; // empty unless the focus is refused by an update
    void open_menu(std::int64_t id);
    void close_menu();
    void handle_menu(const InputFrame &input, ui::Feedback &feedback);
    void run(Act act, std::int64_t id, ui::Feedback &feedback);

    // The address sheet: one row per address, then Add, the provider's suggestion, Check.
    enum class HostAct : std::uint8_t
    {
        edit,
        up,
        down,
        toggle,
        check,
        remove
    };
    void open_addresses(std::int64_t id);
    void sync_hosts();
    // The focused address, or null on the rows after them.
    const SourceHost *focused_host() const;
    std::vector<HostAct> host_rows() const;
    // The rows' enabled and busy states, then the disable rule (widgets::ButtonGroup).
    void sync_host_buttons();
    // What sync_host_buttons reads: the focused address, the list's length, and the check.
    std::array<unsigned, 6> host_buttons_key() const;
    void handle_addresses(const InputFrame &input, ui::Feedback &feedback);
    void handle_host_menu(const InputFrame &input, ui::Feedback &feedback);
    void run_host(HostAct act, ui::Feedback &feedback);
    void draw_addresses(ui::Canvas &canvas) const;
    // What the sources list says about each account's addresses, to notice a change.
    std::string host_signature() const;

    Shared &shared_;
    ui::ListView list_;
    ui::ListView user_agents_;
    std::int64_t http_source_ = 0, timing_source_ = 0;
    // The source whose menu in the panel has the focus, and the focused row.
    std::int64_t menu_source_ = 0;
    int action_ = 0;
    unsigned seen_revision_ = 0;
    bool seen_busy_ = false;
    bool seen_long_ = false; // the refresh has run past 10 s: its row takes Cancel
    widgets::ProgressHold hold_;
    widgets::LoadStage refresh_stage() const;
    std::uint32_t seen_notes_ = 0;
    std::vector<std::int64_t> ids_;
    std::vector<std::string> usb_files_;
    std::uint64_t find_scan_ = 0; // "Find playlists on USB": the scan that answers it
    void scan_usb();
    ui::ListView addresses_;
    std::int64_t hosts_source_ = 0;
    // The sheet's live addresses as shown, and the provider's suggestion.
    std::vector<SourceHost> hosts_;
    std::string suggestion_;
    // The focused address's menu: open, its focused row, Remove waiting for a second Cross.
    bool host_menu_ = false;
    // Move up and Move down stay at the ends, disabled: the focus never slips to a neighbour.
    widgets::ButtonGroup host_buttons_;
    std::array<unsigned, 6> host_buttons_seen_{};
    bool confirm_remove_ = false;
    float host_clock_ = 0.0f;
    std::string seen_hosts_;
};

} // namespace ptv
