// ProsperoTV - Sources: where the channel list comes from, and how it is doing.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/shared.hpp"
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
    bool choosing_user_agent() const
    {
        return http_source_ != 0;
    }
    bool choosing_timing() const
    {
        return timing_source_ != 0;
    }
    bool in_menu() const
    {
        return menu_source_ != 0;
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
    // The focused row of the open source menu, as shown; empty when it is closed. For tests.
    std::string menu_row() const;
    bool menu_row_available() const;
    // A source row's state line, as shown. For tests.
    std::string row_state(std::int64_t id) const;

  private:
    enum class Act : std::uint8_t
    {
        edit,
        addresses,
        toggle,
        up,
        down,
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
    void open_menu(std::int64_t id);
    void close_menu();
    void handle_menu(const InputFrame &input, ui::Feedback &feedback);
    std::pair<std::string, std::string> menu_label(Act act, const SavedSource &source) const;
    // Whether a row can be chosen now: Move up at the top cannot, nor Turn off for the source in
    // use. Its row stays, so the focus never jumps.
    bool available(Act act, std::int64_t id) const;
    void run(Act act, std::int64_t id, ui::Feedback &feedback);
    void remove(std::int64_t id, ui::Feedback &feedback);
    // Move up or down: the list and the menu stay on the source and the action.
    void move(Act act, std::int64_t id, ui::Feedback &feedback);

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
    void handle_addresses(const InputFrame &input, ui::Feedback &feedback);
    void handle_host_menu(const InputFrame &input, ui::Feedback &feedback);
    void run_host(HostAct act, ui::Feedback &feedback);
    void draw_addresses(ui::Canvas &canvas) const;
    // What the sources list says about each source's health and addresses, to notice a change.
    std::string host_signature() const;

    Shared &shared_;
    ui::ListView list_;
    ui::ListView user_agents_;
    std::int64_t http_source_ = 0, timing_source_ = 0;
    // The source whose menu in the panel has the focus, and the focused row.
    std::int64_t menu_source_ = 0;
    int action_ = 0;
    unsigned seen_revision_ = 0;
    std::pair<std::int64_t, bool> seen_choice_{}; // the source chosen, and whether it is opening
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
    int host_action_ = 0;
    bool confirm_remove_ = false;
    float host_clock_ = 0.0f;
    std::string seen_hosts_;
};

} // namespace ptv
