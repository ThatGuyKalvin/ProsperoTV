// ProsperoTV - The one owner of the system keyboard, for an App's life.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/text_request.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace ptv
{

class Model;

// Opens one request at a time. Model asks through text_wanted(); sheets call ask().
// Back on the keyboard cancels the open request before anything else hears it.
class TextInput
{
  public:
    // text is null when the request was cancelled.
    using Reply = std::function<void(const std::string *text)>;

    explicit TextInput(Model &model);
    ~TextInput();
    TextInput(const TextInput &) = delete;
    TextInput &operator=(const TextInput &) = delete;

    bool ready() const
    {
        return ready_;
    }
    // A request is open, or a form still on the keyboard directly (3g2) has it. False once
    // the keyboard is given up as stuck, so Back and the PS button reach the menu.
    bool text_pending() const;
    // The open request's id, or 0.
    std::uint32_t open_id() const
    {
        return open_.id;
    }
    bool password_open() const
    {
        return open_.id != 0 && open_.password;
    }

    // A sheet's own request; 0 when the keyboard is missing or busy.
    std::uint32_t ask(TextRequest request, Reply reply);
    // The owner gives its request up; no reply follows.
    void cancel(std::uint32_t id);
    // Back on the keyboard, and App teardown: the asker hears it was cancelled.
    void cancel_all();
    // Text typed elsewhere (the phone) answers the open request of that field.
    bool answer(TextField field, std::string text);

    // Once a frame, before Model::poll: the keyboard's answer or cancel.
    void poll();
    // Once a frame, after input: opens what the Model wants, when nothing is open.
    void open_wanted();

  private:
    struct Open
    {
        std::uint32_t id = 0;
        TextField field = TextField::channel_search;
        bool from_model = false;
        bool password = false;
        Reply reply;
    };
    static void typed(const char *text, void *self);
    bool start(const TextRequest &request, bool from_model, Reply reply);
    void finish(const std::string *text);
    void watch_busy();

    Model &model_;
    bool ready_ = false;
    Open open_;
    bool answered_ = false;
    std::string answer_;
    bool asked_ = false;  // the keyboard is busy with what this asked
    bool timing_ = false; // busy with nothing open since busy_since_
    std::uint64_t busy_since_ = 0;
    bool stuck_ = false;
    std::uint32_t next_id_ = 0x80000000u; // sheets' ids; the Model's count from 1
};

} // namespace ptv
