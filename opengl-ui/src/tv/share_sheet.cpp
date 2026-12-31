// ProsperoTV - Credentials leave only after certificate verification and local consent.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/share_sheet.hpp"
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/persisted_text.hpp"
#include "tv/widgets/focus.hpp"
#include <utility>

namespace ptv
{
ShareSheet::~ShareSheet()
{
    dismiss();
}
void ShareSheet::dismiss()
{
    text_.cancel(std::exchange(asked_, 0));
    tls_.cancel();
    library_ = {};
    open_ = false;
    panel_.dismiss();
}
void ShareSheet::open(std::string own_address)
{
    dismiss();
    if (!shared_.model.require_parent())
        return;
    own_address_ = std::move(own_address);
    if (own_address_.starts_with("http://"))
        own_address_.erase(0, 7);
    own_address_ = own_address_.substr(0, own_address_.find_first_of(":/"));
    open_ = true;
    panel_.open();
    choice_ = 0;
    page_ = Page::choose;
    message_.clear();
    request_ = {};
}
void ShareSheet::address_result(const std::string *text)
{
    asked_ = 0;
    if (!open_)
        return;
    if (!text)
    {
        page_ = Page::send_preview;
        return;
    }
    address_ = *text;
    page_ = Page::fingerprint;
}
void ShareSheet::fingerprint_result(const std::string *text)
{
    asked_ = 0;
    if (!open_)
        return;
    if (!text)
    {
        page_ = Page::send_preview;
        return;
    }
    std::string bytes;
    if (!shared_.model.require_parent() || !encode_shared_library(library_, bytes) ||
        !tls_.transmit(address_, 18127, *text, std::move(bytes)))
    {
        message_ = tr("Enter a local IPv4 address and the complete 64-digit fingerprint.");
        page_ = Page::send_preview;
        return;
    }
    receive_ = false;
    page_ = Page::transfer;
}
StorageRequest ShareSheet::take_request()
{
    return std::exchange(request_, {});
}
void ShareSheet::handle(const InputFrame &input, ui::Feedback &feedback)
{
    if (!open_)
        return;
    panel_.handle(input);
    const auto &parental = shared_.model.parental();
    if (parental.enabled() && !parental.unlocked())
    {
        dismiss();
        return;
    }
    if (input.is_pressed(Action::back))
    {
        dismiss();
        return;
    }
    if (page_ == Page::address || page_ == Page::fingerprint)
    {
        // The keyboard has the page; its answer or cancel moves it on.
        if (asked_ != 0 || text_.text_pending())
            return;
        if (page_ == Page::fingerprint)
            asked_ = text_.ask(
                text_request(TextField::share_fingerprint, "Receiver's full SHA-256 fingerprint",
                             "Copy all 64 hex digits from the receiving console", {}, 96),
                [this](const std::string *text) { fingerprint_result(text); });
        if (asked_ == 0)
            page_ = Page::send_preview;
        return;
    }
    if (page_ == Page::transfer)
    {
        const auto status = tls_.status();
        if (status.phase == SharePhase::approval && input.is_pressed(Action::confirm))
            tls_.approve();
        if (status.phase == SharePhase::ready)
        {
            if (!receive_)
            {
                message_ =
                    tr("Sent securely. The other console still needs to approve the import.");
                page_ = Page::result;
            }
            else if (decode_shared_library(tls_.take_payload(), library_))
                page_ = Page::receive_preview;
            else
            {
                message_ = tr("The shared library is invalid. No settings were changed.");
                page_ = Page::result;
            }
        }
        else if (status.phase == SharePhase::failed || status.phase == SharePhase::cancelled)
        {
            message_ = tr(
                "Sharing failed or expired. Check the address and full fingerprint, then retry.");
            page_ = Page::result;
        }
        return;
    }
    // Up and Down between the two choices, with the cues the focus pop follows.
    if (page_ == Page::choose && (input.nav == Direction::up || input.nav == Direction::down))
    {
        const unsigned next = input.nav == Direction::up ? 0u : 1u;
        if (next != choice_)
        {
            choice_ = next;
            feedback.play(audio::Cue::focus);
        }
        else if (!input.nav_repeat)
            feedback.play(audio::Cue::error, 1.0f, 0.0f, 0.6f);
    }
    if (!input.is_pressed(Action::confirm))
        return;
    if (page_ == Page::choose)
    {
        if (choice_ == 0)
        {
            if (shared_.model.export_shared_library(library_))
                page_ = Page::send_preview;
            else
            {
                message_ = tr("The library could not be prepared for sharing.");
                page_ = Page::result;
            }
        }
        else
        {
            receive_ = true;
            if (tls_.receive())
                page_ = Page::transfer;
            else
            {
                message_ = tr("Sharing could not start.");
                page_ = Page::result;
            }
        }
    }
    else if (page_ == Page::send_preview)
    {
        page_ = Page::address;
        asked_ =
            text_.ask(text_request(TextField::share_address, "Receiving console's IPv4 address",
                                   "192.168.4.40", {}, 15, kLiteralPlaceholder),
                      [this](const std::string *text) { address_result(text); });
    }
    else if (page_ == Page::receive_preview && shared_.model.require_parent())
    {
        request_ = {
            StorageAction::share_import, {}, std::make_shared<SharedLibrary>(std::move(library_))};
        dismiss();
    }
    else if (page_ == Page::result)
        dismiss();
}
void ShareSheet::draw(ui::Canvas &canvas) const
{
    if (!open_)
        return;
    auto &list = canvas.list;
    const auto &fonts = canvas.fonts;
    const auto &theme = shared_.theme;
    list.push_clip({0, 0, kWidth, kHeight});
    widgets::PanelLook look;
    look.scrim = 0.85f;
    look.radius = 24.0f;
    panel_.begin(canvas, theme, {220, 110, 1480, 860}, look);
    ui::text(list, fonts.semibold, tr("Share with another console"), 280, 184, 38, theme.text);
    float y = 245;
    const auto line = [&](std::string_view value, float size = 24)
    {
        ui::text(list, fonts.regular, fonts.regular.font->fit(value, size, 1360), 280, y, size,
                 theme.text);
        y += 42;
    };
    if (page_ == Page::choose)
    {
        line(tr("Sources include account passwords and HTTP credentials."));
        line(tr("Only share with a console you trust on your home network."));
        y += 30;
        // The one ring marks the choice; nothing above the sheet takes the focus.
        for (unsigned i = 0; i < 2; ++i)
        {
            if (choice_ == i)
                draw_focus(list, {262, y - 32, 1396, 44}, 10, FocusKind::stacked,
                           shared_.focus_pop.value());
            line(tr(i == 0 ? "Send sources, favorites and folders"
                           : "Receive from another console"));
        }
    }
    else if (page_ == Page::send_preview || page_ == Page::receive_preview)
    {
        line(locale::count("%s network source", "%s network sources", library_.sources.size()) +
             " · " + locale::count("%s favorite", "%s favorites", library_.favorites.size()) +
             " · " + locale::count("%s folder", "%s folders", library_.folders.size()));
        for (unsigned i = 0; i < library_.sources.size() && i < 5; ++i)
            line(source_display_name(library_.sources[i].source));
        line(locale::count("%s USB playlist skipped (not portable).",
                           "%s USB playlists skipped (not portable).", library_.skipped_local));
        line(tr("Existing accounts stay unchanged. Favorites and matching folders merge."), 22);
        line(tr("Parental controls, history, paired phones and settings stay on this console."),
             22);
        if (!message_.empty())
            line(message_, 20);
        line(page_ == Page::send_preview
                 ? tr("Confirm to enter the other console's address and fingerprint.")
                 : tr("Confirm to import into the current profile."),
             22);
    }
    else if (page_ == Page::transfer)
    {
        const auto status = tls_.status();
        if (receive_)
        {
            line(own_address_.empty() ? tr("Use this console's IPv4 address, port 18127.")
                                      : own_address_ + ":18127");
            line(tr("Full SHA-256 certificate fingerprint. Verify it on the sending console."), 22);
            line(status.fingerprint.substr(0, 32), 28);
            line(status.fingerprint.size() >= 32 ? status.fingerprint.substr(32) : "", 28);
        }
        line(tr("This temporary connection expires after three minutes."), 22);
        if (status.phase == SharePhase::approval)
        {
            line(locale::fill(tr("Connection from %s"), {status.peer}));
            line(tr("Confirm only if you started sending from that console."), 22);
            line(tr("No library is imported until you review it on this console."), 22);
        }
        else
            line(receive_ ? tr("Waiting for a secure transfer…")
                          : tr("Connecting securely; approve on the receiving console…"));
    }
    else if (page_ == Page::result)
        line(message_, 22);
    widgets::Panel::end(list);
    list.pop_clip();
}

void ShareSheet::update(float dt)
{
    panel_.update(dt, shared_.settings.reduced_motion);
}

void ShareSheet::hints(widgets::HintBar &bar) const
{
    // Cross names what it does on this page, and nothing while it does nothing.
    const bool approval = page_ == Page::transfer && tls_.status().phase == SharePhase::approval;
    switch (page_)
    {
    case Page::choose:
        bar.add(ui::Button::cross, tr("Choose"));
        break;
    case Page::send_preview:
        bar.add(ui::Button::cross, tr("Continue"));
        break;
    case Page::receive_preview:
        bar.add(ui::Button::cross, tr("Import"));
        break;
    case Page::transfer:
        if (approval)
            bar.add(ui::Button::cross, tr("Approve"));
        break;
    case Page::result:
        bar.add(ui::Button::cross, tr("Done"));
        break;
    case Page::address:
    case Page::fingerprint:
        break;
    }
    // Back ends a transfer: that is Cancel; elsewhere it only leaves.
    bar.add(ui::Button::circle, page_ == Page::transfer ? tr("Cancel") : tr("Back"));
}
} // namespace ptv
