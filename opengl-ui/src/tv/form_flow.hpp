// ProsperoTV - A source's form: its steps in order, one keyboard request at a time.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/status_codes.hpp"
#include "tv/text_request.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ptv
{

enum class FormKind : std::uint8_t
{
    playlist,       // address
    xtream,         // server, user name, password
    portal,         // address, MAC code
    hdhomerun,      // address
    tvheadend,      // address, user name, password
    http,           // user agent, referrer, headers
    server_address, // one of an account's addresses
};

// Back leaves the form at once and keeps a draft; Cancel throws it away. A draft never holds a
// password, lives only in memory, and belongs to one profile: one per kind, source and target,
// the oldest dropped past four.
class FormFlow
{
  public:
    static constexpr unsigned kKinds = 7;
    static constexpr std::size_t kDrafts = 4;
    struct Draft
    {
        FormKind kind = FormKind::playlist;
        std::int64_t source = 0;
        std::string target; // what the form edits within the source (an address)
        unsigned step = 0;
        std::vector<std::string> values; // one per step
        std::string profile;
        std::optional<NoticeCode> error; // the last refusal
    };

    FormFlow() = default;
    FormFlow(const FormFlow &) = delete;
    FormFlow &operator=(const FormFlow &) = delete;
    ~FormFlow();

    // Drafts of another profile are dropped, and an open form closed.
    void set_profile(std::string profile);
    // Opens on the first step with these values, or resumes the draft of the same form where it
    // was left. Passwords are never given: they are always asked.
    void start(FormKind kind, std::int64_t source, std::vector<std::string> values,
               std::string target = {});
    bool open() const
    {
        return open_;
    }
    // Resumed from a draft and waiting: Type goes on at the step, a kept value can be fixed.
    bool resuming() const
    {
        return open_ && resuming_;
    }
    void resume();
    // Asks a step before this one again, then waits as resumed; unfix() is Back from it.
    void fix(unsigned step);
    void unfix();
    bool fixing() const
    {
        return open_ && fixing_from_.has_value();
    }
    bool same(FormKind kind, std::int64_t source, const std::string &target = {}) const;
    FormKind kind() const
    {
        return form_.kind;
    }
    std::int64_t source() const
    {
        return form_.source;
    }
    const std::string &target() const
    {
        return form_.target;
    }
    unsigned step() const
    {
        return form_.step;
    }
    unsigned steps() const
    {
        return static_cast<unsigned>(form_.values.size());
    }
    TextField field() const
    {
        return field(form_.kind, form_.step);
    }
    const std::string &value(unsigned step) const;
    // The step's keyboard request (its id is the asker's), or another step's.
    TextRequest request() const;
    TextRequest request(unsigned step) const;
    // Why the last answer was refused, until the step is answered.
    std::optional<NoticeCode> error() const
    {
        return error_;
    }
    // What was typed and refused (never a password).
    const std::string &refused() const
    {
        return typed_;
    }

    // The step's answer: true when another step follows (or a fixed step goes back).
    bool next(std::string value);
    // The step's value, staying on it (the headers, one at a time).
    void set(std::string value);
    // Stays on the step with the reason; typed text is kept for the next try, a password never.
    void refuse(std::string typed, NoticeCode why);
    // A save refused: back to that step, saying why.
    void refuse_at(unsigned step, NoticeCode why);
    // Back: closes, and keeps what was answered as the draft.
    void leave();
    // Cancel: closes, and the draft goes.
    void cancel()
    {
        clear();
    }
    // Saved: closes, nothing kept.
    void finish()
    {
        clear();
    }
    // The newest draft of a kind, or of one form; null when there is none.
    const Draft *draft(FormKind kind) const;
    const Draft *draft(FormKind kind, std::int64_t source, const std::string &target = {}) const;
    // The source changed or went another way: its drafts go.
    void drop(std::int64_t source);

    static TextField field(FormKind kind, unsigned step);
    static bool form_field(TextField field);
    static bool password(TextField field);
    // A field's short name, said before a refusal's reason, and every reason it can be refused
    // with: each pair fits the keyboard's title in every language.
    static const char *label(TextField field);
    static std::span<const NoticeCode> reasons(TextField field);

  private:
    void clear();
    void back_from_fix();
    static void wipe(Draft &draft);

    Draft form_;
    bool open_ = false;
    bool resuming_ = false;
    std::optional<unsigned> fixing_from_;  // the step to go back to once fixed
    std::optional<NoticeCode> held_error_; // that step's refusal, while another is fixed
    std::string held_typed_;
    std::optional<NoticeCode> error_;
    std::string typed_;         // the refused text
    bool touched_ = false;      // something was answered or refused since it opened
    std::vector<Draft> drafts_; // oldest first
    std::string profile_;
};

} // namespace ptv
