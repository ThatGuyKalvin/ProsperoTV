// ProsperoTV - Explicit send/receive flow for a temporary encrypted connection.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/shared.hpp"
#include "tv/share_tls.hpp"
#include "tv/backup.hpp"
#include "tv/text_input.hpp"
#include "tv/widgets/sheet.hpp"

namespace ptv
{
class ShareSheet
{
  public:
    ShareSheet(Shared &shared, TextInput &text)
        : shared_(shared), text_(text), tls_(&shared.model.jobs())
    {
    }
    ~ShareSheet();
    void open(std::string own_address);
    void dismiss();
    bool is_open() const
    {
        return open_;
    }
    void handle(const InputFrame &input, ui::Feedback &feedback);
    void update(float dt);
    void draw(ui::Canvas &canvas) const;
    void hints(widgets::HintBar &bar) const;
    StorageRequest take_request();

  private:
    enum class Page
    {
        choose,
        send_preview,
        address,
        fingerprint,
        transfer,
        receive_preview,
        result
    };
    void address_result(const std::string *text);
    void fingerprint_result(const std::string *text);
    Shared &shared_;
    TextInput &text_;
    std::uint32_t asked_ = 0; // the open keyboard request: never a second one
    ShareTls tls_;
    SharedLibrary library_;
    StorageRequest request_;
    std::string own_address_, address_, message_;
    Page page_ = Page::choose;
    bool open_ = false, receive_ = false;
    widgets::Panel panel_;
    unsigned choice_ = 0;
};
} // namespace ptv
