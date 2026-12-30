// ProsperoTV - The one owner of the system keyboard, for an App's life.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/text_input.hpp"
#include "tv/diag.hpp"
#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/platform.hpp"
#include "tv/status_text.hpp"
#include "iptv_ime.h"

#include <algorithm>
#include <utility>

namespace ptv
{
static_assert(kKeyboardTitleUnits == IPTV_IME_TITLE_CHARACTERS);
static_assert(kKeyboardTextUnits == IPTV_IME_BUFFER_CHARACTERS);
static_assert(kSearchBytes == IPTV_IME_MAX_TEXT_BYTES);

namespace
{
// Busy this long with nothing open: the keyboard is not coming back.
constexpr std::uint64_t kStuckUs = 30'000'000;
} // namespace

TextInput::TextInput(Model &model) : model_(model)
{
    ready_ = iptv_ime_init();
    model_.set_keyboard_ready(ready_);
}

TextInput::~TextInput()
{
    open_.reply = nullptr; // the sheets have gone first
    cancel_all();
    if (ready_)
        iptv_ime_shutdown();
    model_.set_keyboard_ready(false);
}

bool TextInput::text_pending() const
{
    return open_.id != 0 || (ready_ && !stuck_ && iptv_ime_busy());
}

bool TextInput::start(const TextRequest &request, bool from_model, Reply reply)
{
    if (!ready_ || open_.id != 0 || iptv_ime_busy() || request.id == 0)
        return false;
    // The console opens nothing past its limits, and cuts a long title or placeholder.
    // A refusal names the field: "label: reason", or with no label "title — reason", or the
    // reason alone when that does not fit.
    std::string said = tr(request.title_key);
    if (request.problem)
    {
        Notice notice;
        notice.level = Level::error;
        notice.code = *request.problem;
        const std::string reason = notice_text(notice).title;
        if (request.label_key && *request.label_key)
            said = tr(request.label_key) + std::string(": ") + reason;
        else
        {
            said += " \xe2\x80\x94 " + reason;
            if (utf16_head(said, IPTV_IME_TITLE_CHARACTERS).size() != said.size())
                said = reason;
        }
    }
    const std::string title(utf16_head(said, IPTV_IME_TITLE_CHARACTERS));
    const std::string placeholder(
        utf16_head((request.flags & kLiteralPlaceholder) != 0
                       ? (request.placeholder_key ? request.placeholder_key : "")
                       : tr(request.placeholder_key),
                   IPTV_IME_PLACEHOLDER_CHARACTERS));
    const unsigned most = request.max_chars != 0
                              ? std::min(request.max_chars, IPTV_IME_BUFFER_CHARACTERS)
                              : IPTV_IME_BUFFER_CHARACTERS;
    if (request.password)
        iptv_ime_request_password(title.c_str(), placeholder.c_str(), most, &TextInput::typed,
                                  this);
    else
        iptv_ime_request_prompt(request.initial.c_str(), title.c_str(), placeholder.c_str(), most,
                                &TextInput::typed, this);
    if (!iptv_ime_busy())
        return false; // the keyboard refused it
    open_ = {request.id, request.field, from_model, request.password, std::move(reply)};
    answered_ = false;
    asked_ = true;
    return true;
}

std::uint32_t TextInput::ask(TextRequest request, Reply reply)
{
    if (request.id == 0)
        request.id = next_id_++;
    return start(request, false, std::move(reply)) ? request.id : 0;
}

void TextInput::typed(const char *text, void *self)
{
    auto &input = *static_cast<TextInput *>(self);
    if (input.open_.id == 0 || text == nullptr)
        return;
    input.answer_ = text;
    input.answered_ = true;
}

void TextInput::finish(const std::string *text)
{
    Open done = std::exchange(open_, {});
    answered_ = false;
    if (done.from_model)
    {
        if (text)
            model_.text_answered(done.id, *text);
        else
            model_.text_cancelled(done.id);
    }
    else if (done.reply)
        done.reply(text);
}

void TextInput::cancel(std::uint32_t id)
{
    if (id == 0 || open_.id != id)
        return;
    iptv_ime_cancel();
    open_ = {};
    answered_ = false;
    wipe_text(answer_);
}

void TextInput::cancel_all()
{
    if (ready_ && iptv_ime_busy())
        iptv_ime_cancel();
    wipe_text(answer_);
    if (open_.id != 0)
        finish(nullptr);
}

bool TextInput::answer(TextField field, std::string text)
{
    if (open_.id == 0 || open_.field != field)
        return false;
    iptv_ime_cancel();
    finish(&text);
    wipe_text(text);
    return true;
}

void TextInput::poll()
{
    if (!ready_)
        return;
    // The Model gave its request up (a cleared search, a closed menu).
    if (open_.id != 0 && open_.from_model && model_.text_open() != open_.id)
        cancel(open_.id);
    iptv_ime_poll();
    if (open_.id != 0 && answered_)
    {
        // Copied, not moved: a moved short string leaves its bytes behind, unwiped.
        std::string text = answer_;
        wipe_text(answer_);
        finish(&text);
        wipe_text(text);
    }
    else if (open_.id != 0 && !iptv_ime_busy())
        finish(nullptr); // the keyboard closed without an answer
    watch_busy();
}

void TextInput::watch_busy()
{
    if (!iptv_ime_busy())
    {
        asked_ = timing_ = stuck_ = false;
        return;
    }
    // Only a keyboard this asked, with nothing open, is timed.
    if (open_.id != 0 || !asked_ || stuck_)
    {
        timing_ = false;
        return;
    }
    const std::uint64_t now = platform::monotonic_us();
    if (!timing_)
    {
        timing_ = true;
        busy_since_ = now;
        return;
    }
    if (now - busy_since_ < kStuckUs)
        return;
    diag::log("keyboard still busy %llu s after its request ended: given up",
              static_cast<unsigned long long>((now - busy_since_) / 1'000'000));
    iptv_ime_cancel();
    stuck_ = true;
}

void TextInput::open_wanted()
{
    if (text_pending())
        return;
    auto wanted = model_.text_wanted();
    if (wanted && !start(*wanted, true, {}))
        model_.text_unavailable(wanted->id);
}

} // namespace ptv
