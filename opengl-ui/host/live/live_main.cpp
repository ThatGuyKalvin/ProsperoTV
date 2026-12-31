// ProsperoTV - Live preview: the real interface on a PC, driven from a web page.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
//
// usage: tv_live --fonts DIR --playlist FILE --logo FILE --page DIR --data DIR [options]
//        (opengl-ui/tools/host-live.sh fills these in)
//
// Runs the same interface code as the console against the PC's stand-in keyboard and network, in
// real time, and sends its pictures to a page that sends the controller back. As on the console,
// the menu and the player take turns; the player here is a stand-in without video.

#include "live_demo.hpp"
#include "live_player.hpp"
#include "live_screen.hpp"
#include "live_server.hpp"

#include "host_platform.hpp"
#include "host_preview.hpp"
#include "tv/app.hpp"
#include "tv/art_store.hpp"
#include "tv/diag.hpp"
#include "tv/i18n.hpp"
#include "tv/platform.hpp"
#include "tv/workers.hpp"

#include <GL/glcorearb.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <optional>
#include <sys/file.h>
#include <unistd.h>

// jpeglib.h needs FILE and size_t declared before it.
#include <jpeglib.h>

namespace
{

using Clock = std::chrono::steady_clock;

volatile std::sig_atomic_t g_stop = 0;

void on_signal(int number)
{
    g_stop = 1;
    // A second one ends the program at once.
    std::signal(number, SIG_DFL);
}

struct Options
{
    live::ServerOptions server;
    std::string fonts, playlist, logo, data;
    int width = 1280, height = 720;
    bool reset = false, empty = false, preview = true, intro = false, large = false,
         slow_sources = false;
    live::ArtMode art = live::ArtMode::loaded;
};

// ---- pictures --------------------------------------------------------------

std::string encode(const std::vector<std::uint8_t> &pixels, int width, int height)
{
    jpeg_compress_struct state{};
    jpeg_error_mgr errors;
    state.err = jpeg_std_error(&errors);
    jpeg_create_compress(&state);
    unsigned char *data = nullptr;
    unsigned long size = 0;
    jpeg_mem_dest(&state, &data, &size);
    state.image_width = static_cast<JDIMENSION>(width);
    state.image_height = static_cast<JDIMENSION>(height);
    state.input_components = 4;
    state.in_color_space = JCS_EXT_RGBX;
    jpeg_set_defaults(&state);
    jpeg_set_quality(&state, 92, TRUE);
    // Full colour resolution: coloured text is what one looks at here.
    state.comp_info[0].h_samp_factor = state.comp_info[0].v_samp_factor = 1;
    state.dct_method = JDCT_IFAST;
    jpeg_start_compress(&state, TRUE);
    while (state.next_scanline < state.image_height)
    {
        const std::size_t row = state.image_height - 1 - state.next_scanline;
        auto *line =
            const_cast<JSAMPLE *>(pixels.data() + row * static_cast<std::size_t>(width) * 4);
        (void)jpeg_write_scanlines(&state, &line, 1);
    }
    jpeg_finish_compress(&state);
    std::string jpeg(reinterpret_cast<const char *>(data), size);
    jpeg_destroy_compress(&state);
    std::free(data);
    return jpeg;
}

// Compresses on a thread of its own, so that the interface can draw the next picture meanwhile.
class Encoder
{
  public:
    using Seen = std::vector<std::pair<unsigned, std::uint32_t>>;

    Encoder(live::Server &server, int width, int height)
        : server_(server), width_(width), height_(height), thread_([this] { run(); })
    {
    }
    Encoder(const Encoder &) = delete;
    Encoder &operator=(const Encoder &) = delete;
    ~Encoder()
    {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }
    // Takes the picture and gives a spent buffer back. One still waiting is replaced.
    void submit(std::vector<std::uint8_t> &pixels, Seen seen)
    {
        {
            const std::lock_guard lock(mutex_);
            waiting_.swap(pixels);
            seen_ = std::move(seen);
            has_picture_ = true;
        }
        ready_.notify_one();
    }

  private:
    void run()
    {
        std::vector<std::uint8_t> pixels;
        for (std::uint64_t number = 1;; ++number)
        {
            auto picture = std::make_shared<live::Picture>();
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return stopping_ || has_picture_; });
                if (stopping_)
                    return;
                pixels.swap(waiting_);
                picture->seen = std::move(seen_);
                has_picture_ = false;
            }
            picture->number = number;
            picture->jpeg = encode(pixels, width_, height_);
            server_.show(std::move(picture));
        }
    }

    live::Server &server_;
    const int width_, height_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::vector<std::uint8_t> waiting_;
    Seen seen_;
    bool has_picture_ = false, stopping_ = false;
    std::thread thread_; // last: it uses the members above
};

// Tells one recorded frame from the next without drawing either.
class Signature
{
  public:
    void add(const void *data, std::size_t bytes)
    {
        const auto *at = static_cast<const unsigned char *>(data);
        for (; bytes >= 8; at += 8, bytes -= 8)
        {
            std::uint64_t word;
            std::memcpy(&word, at, 8);
            mix(word);
        }
        for (; bytes != 0; --bytes)
            mix(*at++);
    }
    void add(const hui::gfx::DrawList &list)
    {
        const auto &instances = list.instances();
        add(instances.data(), instances.size() * sizeof(instances[0]));
        const auto &vertices = list.mesh_vertices();
        add(vertices.data(), vertices.size() * sizeof(vertices[0]));
        for (const auto &run : list.runs())
        {
            const std::uint32_t parts[] = {run.first, run.count, run.texture,
                                           (run.clipped ? 1u : 0u) | (run.mesh ? 2u : 0u)};
            add(parts, sizeof(parts));
            add(&run.clip, sizeof(run.clip));
        }
    }
    std::uint64_t value() const
    {
        return value_;
    }

  private:
    void mix(std::uint64_t word)
    {
        value_ = (value_ ^ word) * 0x9e3779b97f4a7c15ull;
        value_ ^= value_ >> 29;
    }
    std::uint64_t value_ = 0xcbf29ce484222325ull;
};

// ---- the viewers' controllers and keyboards ----------------------------------

std::string json_text(std::string_view text)
{
    std::string out = "\"";
    for (const char c : text)
    {
        if (c == '"' || c == '\\')
            out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20)
            out += c;
        else
        {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
            out += escaped;
        }
    }
    return out + '"';
}

// At most this many characters of a line, as the console's keyboard gives it.
std::string typed_text(std::string_view text, unsigned max_characters)
{
    std::string out;
    unsigned characters = 0;
    for (const char c : text)
    {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7f)
            continue;
        if ((byte & 0xc0) != 0x80 && ++characters > max_characters)
            break;
        out += c;
    }
    return out;
}

// Every viewer has a controller; together they are one, as if passed from hand to hand. Each
// change is a sample of its own, so a tap shorter than a frame is still a press.
class Controllers
{
  public:
    void join(unsigned viewer)
    {
        pads_[viewer] = {};
    }
    void leave(unsigned viewer)
    {
        pads_.erase(viewer);
        sample();
    }
    bool message(unsigned viewer, const std::string &text)
    {
        unsigned number = 0, buttons = 0, axes[6]{};
        int end = 0;
        if (std::sscanf(text.c_str(), "pad %u %u %u %u %u %u %u %u%n", &number, &buttons, &axes[0],
                        &axes[1], &axes[2], &axes[3], &axes[4], &axes[5], &end) != 8 ||
            static_cast<std::size_t>(end) != text.size() ||
            std::any_of(std::begin(axes), std::end(axes), [](unsigned v) { return v > 255; }))
            return false;
        Pad &pad = pads_[viewer];
        pad.number = number;
        pad.heard = Clock::now();
        // The system's own bit is not the page's to set.
        pad.state.buttons = buttons & 0x0010ffffu;
        std::uint8_t *const targets[] = {&pad.state.l2,     &pad.state.r2,      &pad.state.left_x,
                                         &pad.state.left_y, &pad.state.right_x, &pad.state.right_y};
        for (std::size_t i = 0; i < std::size(targets); ++i)
            *targets[i] = static_cast<std::uint8_t>(axes[i]);
        sample();
        return true;
    }
    // The samples since the last frame. A page repeats what it holds: a button of one that has
    // gone quiet (a laptop closed, a lost connection) does not stay down.
    std::vector<hui::PadSample> take()
    {
        for (auto &[viewer, pad] : pads_)
            if (held(pad.state) && Clock::now() - pad.heard > std::chrono::seconds(2))
            {
                pad.state = {};
                sample();
            }
        return std::exchange(samples_, {});
    }
    // Says again what is down: the page speaks only when that changes.
    void repeat()
    {
        sample();
    }
    Encoder::Seen seen() const
    {
        Encoder::Seen seen;
        for (const auto &[viewer, pad] : pads_)
            seen.emplace_back(viewer, pad.number);
        return seen;
    }

  private:
    struct Pad
    {
        hui::PadSample state;
        std::uint32_t number = 0;
        Clock::time_point heard;
    };
    static bool held(const hui::PadSample &pad)
    {
        return pad.buttons != 0 || pad.l2 != 0 || pad.r2 != 0 || pad.left_x != 128 ||
               pad.left_y != 128 || pad.right_x != 128 || pad.right_y != 128;
    }
    void sample()
    {
        hui::PadSample all;
        all.connected = true;
        const auto further = [](std::uint8_t &into, std::uint8_t from)
        {
            if (std::abs(from - 128) > std::abs(into - 128))
                into = from;
        };
        for (const auto &[viewer, pad] : pads_)
        {
            all.buttons |= pad.state.buttons;
            all.l2 = std::max(all.l2, pad.state.l2);
            all.r2 = std::max(all.r2, pad.state.r2);
            further(all.left_x, pad.state.left_x);
            further(all.left_y, pad.state.left_y);
            further(all.right_x, pad.state.right_x);
            further(all.right_y, pad.state.right_y);
        }
        samples_.push_back(all);
    }

    std::map<unsigned, Pad> pads_;
    std::vector<hui::PadSample> samples_;
};

// ---- the program ---------------------------------------------------------------

// Empty once the folder is set up; until then a start that failed is begun again.
constexpr char kMarker[] = ".prosperotv-live";

// The saved settings; TV_LANGUAGE_OVERRIDE picks the language, as in host-snapshots.sh.
ptv::Settings load_settings(const std::string &data)
{
    auto settings = ptv::load_settings(data);
    if (const char *value = std::getenv("TV_LANGUAGE_OVERRIDE"))
        settings.interface_language = std::clamp(std::atoi(value), 0, 9);
    return settings;
}

// One program at a time uses a data folder. Returns the lock, or -1 with the reason.
int open_data(const Options &options, bool *fresh, std::string *error)
{
    namespace fs = std::filesystem;
    std::error_code code;
    const fs::path folder = options.data;
    fs::create_directories(folder, code);
    const bool used = fs::exists(folder / kMarker, code);
    if (!used && !fs::is_empty(folder, code))
    {
        // Never take over, or later empty, a folder that is something else.
        *error = options.data + " is not empty and was not made by the live preview";
        return -1;
    }
    const int lock = open((folder / kMarker).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0)
    {
        *error = options.data + (lock < 0 ? " cannot be written"
                                          : " is in use by another live preview (--data DIR)");
        return -1;
    }
    char unfinished = 0;
    *fresh = !used || options.reset || pread(lock, &unfinished, 1, 0) == 1;
    if (*fresh && pwrite(lock, "1", 1, 0) != 1)
    {
        *error = options.data + " cannot be written";
        close(lock);
        return -1;
    }
    if (*fresh)
        for (const auto &entry : fs::directory_iterator(folder, code))
            if (entry.path().filename() != kMarker)
                fs::remove_all(entry.path(), code);
    // What the interface takes for a USB drive (Settings, Backup).
    fs::create_directories(folder / "usb/usb0", code);
    if (code)
    {
        *error = options.data + ": " + code.message();
        return -1;
    }
    return lock;
}

class Preview
{
  public:
    Preview(const Options &options, live::Server &server, live::Screen &screen)
        : options_(options), server_(server), screen_(screen),
          encoder_(server, screen.width(), screen.height()),
          model_(std::make_unique<ptv::Model>(options.data)), settings_(load_settings(options.data))
    {
        session_.art.set_port(std::make_shared<ptv::ArtStore>(options.data));
        pace();
    }

    // --slow-sources: other saved sources answer a search one by one.
    void pace()
    {
        if (options_.slow_sources)
            model_->set_discovery_pace(2'000'000);
    }

    bool run()
    {
        using namespace std::chrono_literals;
        if (!open_menu())
            return false;
        announce();
        auto next = Clock::now();
        auto before = next;
        while (g_stop == 0)
        {
            next += 16667us;
            std::this_thread::sleep_until(next);
            const auto now = Clock::now();
            // A picture that took longer than its time does not make the next ones hurry.
            if (now - next > 50ms)
                next = now;
            const float dt = std::min(0.05f, std::chrono::duration<float>(now - before).count());
            before = now;
            if (!frame(dt))
                return false;
        }
        close_menu();
        player_.reset();
        return true;
    }

  private:
    bool open_menu()
    {
        if (!loaded_ || larger_text_ != settings_.larger_text)
        {
            if (!screen_.load(options_.fonts, settings_.larger_text))
                return false;
            loaded_ = true;
            larger_text_ = settings_.larger_text;
        }
        (void)model_->open();
        ptv::set_interface_language(static_cast<unsigned>(settings_.interface_language));
        auto &renderer = screen_.renderer();
        app_ = std::make_unique<ptv::App>(*model_, session_, screen_.fonts(),
                                          renderer.glass_texture(), settings_, "live preview");
        app_->set_usb_root(options_.data + "/usb");
        app_->resume_art(
            [this, &renderer](const ptv::ImagePixels &pixels)
            {
                changed_ = true;
                return renderer.batch().create_texture(pixels.width, pixels.height,
                                                       pixels.rgba.data());
            },
            [](std::uint32_t texture) { glDeleteTextures(1, &texture); });
        app_->configure_preview(
            [this, &renderer](std::uint32_t texture, const ptv::ImagePixels &pixels)
            {
                moved_ = true;
                if (texture == 0)
                    return renderer.batch().create_texture(pixels.width, pixels.height,
                                                           pixels.rgba.data());
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pixels.width, pixels.height, GL_RGBA,
                                GL_UNSIGNED_BYTE, pixels.rgba.data());
                return texture;
            },
            [](std::uint32_t texture) { glDeleteTextures(1, &texture); });
        app_->storage_done(std::exchange(storage_, {}));
        changed_ = true;
        return true;
    }

    void close_menu()
    {
        if (!app_)
            return;
        app_->stop_preview();
        app_.reset();
        model_->close();
    }

    bool frame(float dt)
    {
        // The menu's frames, as on the console; the stand-in player's are not.
        const bool browsing = !player_;
        if (browsing)
            timer_.begin();
        read_viewers();
        std::vector<hui::PadSample> samples = controllers_.take();
        // While the keyboard is up the system has the controller, as on the console.
        host::KeyboardPrompt prompt;
        const bool typing = host::keyboard_prompt(&prompt);
        if (typing)
            for (auto &sample : samples)
                sample.buttons |= hui::pad_bits::kIntercepted;
        else if (typing_)
        {
            // The tracker skipped what came meanwhile, and still has the stick where it was.
            controllers_.repeat();
            samples = controllers_.take();
        }
        typing_ = typing;
        const std::uint64_t now = ptv::platform::monotonic_us();
        hui::InputFrame input = tracker_.update(samples, now);
        if (typing)
            input.nav = hui::Direction::none;
        if (input.held != 0 || input.released != 0 || input.nav != hui::Direction::none)
            touched_ = Clock::now();
        timer_.mark(ptv::diag::FramePhase::input);
        const bool ok = player_ ? play(input, samples, dt) : browse(input, dt);
        announce();
        if (browsing)
        {
            timer_.end(++frames_);
            timer_.discard(); // the wait for the next frame is the preview's own pacing
        }
        return ok;
    }

    void read_viewers()
    {
        for (const live::Event &event : server_.take_events())
        {
            if (event.kind == live::Event::Kind::joined)
            {
                controllers_.join(event.viewer);
                changed_ = true;
                if (options_.intro && app_ && !intro_played_)
                    app_->play_intro();
                intro_played_ = true;
            }
            else if (event.kind == live::Event::Kind::left)
                controllers_.leave(event.viewer);
            else if (!controllers_.message(event.viewer, event.text))
                read_keyboard(event.text);
        }
    }

    // "text <request> <what was typed>" or "cancel <request>".
    void read_keyboard(const std::string &text)
    {
        host::KeyboardPrompt prompt;
        if (!host::keyboard_prompt(&prompt))
            return;
        const std::string id = std::to_string(prompt.id), typed = "text " + id + " ";
        if (text == "cancel " + id)
            host::cancel_keyboard();
        else if (text.starts_with(typed))
            host::set_keyboard_text(
                typed_text(std::string_view(text).substr(typed.size()), prompt.max_characters));
    }

    // Tells the pages what they show besides the picture.
    void announce()
    {
        host::KeyboardPrompt prompt;
        const bool open = host::keyboard_prompt(&prompt);
        const int keyboard = open ? prompt.id : 0;
        if (keyboard == announced_)
            return;
        announced_ = keyboard;
        std::string json = "{\"width\":" + std::to_string(screen_.width()) +
                           ",\"height\":" + std::to_string(screen_.height()) + ",\"keyboard\":";
        if (open)
            json += "{\"id\":" + std::to_string(prompt.id) +
                    ",\"title\":" + json_text(prompt.title) +
                    ",\"placeholder\":" + json_text(prompt.placeholder) +
                    ",\"text\":" + json_text(prompt.initial) +
                    ",\"max\":" + std::to_string(prompt.max_characters) +
                    ",\"password\":" + (prompt.password ? "true" : "false") + "}";
        else
            json += "null";
        server_.announce(json + "}");
    }

    bool browse(const hui::InputFrame &input, float dt)
    {
        feedback_.clear();
        app_->update(input, dt, feedback_);
        timer_.mark(ptv::diag::FramePhase::update);
        if (app_->take_pair_phone_requested() || app_->take_forget_phones_requested())
            app_->blocking_notice("Phone remote unavailable",
                                  "The phone remote is not part of the live preview.");
        if (app_->take_settings_changed())
        {
            if (ptv::save_settings(options_.data, app_->settings()))
                settings_ = app_->settings();
            else
                app_->blocking_notice(ptv::tr("Couldn't save the settings"), ptv::tr("Try again."));
        }
        if (const auto request = app_->take_storage_request();
            request.action != ptv::StorageAction::none)
            return store(request);

        ptv::PlayRequest request;
        if (model_->take_play_request(&request))
        {
            start(std::move(request));
            return true;
        }
        timer_.mark(ptv::diag::FramePhase::other);
        app_->draw(frame_);
        draw(false);
        timer_.mark(ptv::diag::FramePhase::draw);
        return true;
    }

    // Draws and sends the recorded frame, unless it is the one the viewers have. A button shows
    // at once and what it moves is smooth. What moves by itself gets fewer pictures, to leave the
    // PC alone: the backdrop, which drifts too slowly to see, and once nobody has touched
    // anything for a while the focus' glow and the test picture of the live preview too.
    void draw(bool always)
    {
        using namespace std::chrono_literals;
        if (server_.viewers() == 0)
            return;
        Signature signature;
        signature.add(frame_.scene);
        signature.add(frame_.overlay);
        ptv::gfx::BackdropSpec still = frame_.backdrop;
        still.time = 0;
        signature.add(&still.mode, sizeof(still.mode));
        signature.add(still.colors, sizeof(still.colors));
        signature.add(still.params, sizeof(still.params));
        const auto now = Clock::now();
        const auto age = now - drawn_at_;
        const bool moving = moved_ || signature.value() != drawn_;
        const bool due = (moving && (age >= 50ms || now - touched_ < 5s)) ||
                         (frame_.backdrop.time != drawn_time_ && age >= 125ms);
        if (!always && !changed_ && !due)
            return;
        changed_ = moved_ = false;
        drawn_ = signature.value();
        drawn_time_ = frame_.backdrop.time;
        drawn_at_ = now;
        screen_.render(frame_, pixels_);
        encoder_.submit(pixels_, controllers_.seen());
    }

    // The console's hand-over: the tuning screen comes in, then the player opens behind it.
    void start(ptv::PlayRequest request)
    {
        timer_.discard(); // the hand-over takes its time on purpose
        app_->stop_preview();
        for (int step = 1; step <= 40 && g_stop == 0; ++step)
        {
            app_->draw_tuning(frame_, request.channel_id,
                              std::min(1.0f, static_cast<float>(step) / 22.0f),
                              std::max(0.0f, static_cast<float>(step - 22) / 18.0f));
            draw(true);
            // The controller is not read meanwhile: what is pressed now is not for the player.
            read_viewers();
            (void)tracker_.update(controllers_.take(), ptv::platform::monotonic_us());
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        close_menu();
        open_player(std::move(request));
    }

    void open_player(ptv::PlayRequest request)
    {
        request_ = std::move(request);
        ptv::Frame picture;
        auto &list = picture.scene;
        const auto &fonts = screen_.fonts();
        using ptv::Color;
        list.gradient_rect({0, 0, ptv::kWidth, ptv::kHeight}, 0, Color::rgb(0x1d2a3a),
                           Color::rgb(0x0b1017));
        ptv::ui::text(list, fonts.semibold, "The video plays here on the console", 960, 400, 48,
                      Color::rgb(0xffffff), ptv::gfx::Align::center);
        ptv::ui::text(list, fonts.regular,
                      "The live preview has no player: the controls are real, the stream is not.",
                      960, 460, 28, Color::rgb(0xa9b8c9), ptv::gfx::Align::center);
        screen_.render(picture, background_);
        changed_ = true;
        player_ = std::make_unique<live::Player>(*model_, request_, settings_, options_.fonts);
    }

    bool play(const hui::InputFrame &input, std::span<const hui::PadSample> samples, float dt)
    {
        played_ += dt;
        if (player_->update(input, samples, dt))
        {
            // Without a viewer the picture is kept up to date, but not sent.
            if (player_->compose(background_, screen_.width(), screen_.height(), video_))
                changed_ = true;
            if (changed_ && server_.viewers() > 0)
            {
                changed_ = false;
                pixels_ = video_;
                encoder_.submit(pixels_, controllers_.seen());
            }
            return true;
        }
        // As after the console's player: what was watched is kept, then the next video or the menu.
        if (player_->controls().copy_picture_settings(settings_))
            (void)ptv::save_settings(options_.data, settings_);
        (void)model_->viewing_tick(false);
        (void)model_->check_sleep_timer();
        if (played_ >= 10 && request_.record_channel_result)
            model_->report_watch(request_.channel_id);
        played_ = 0;
        const auto chosen = player_->controls().selected_channel();
        const bool next =
            (!request_.live && model_->finish_vod(request_, player_->position_us(),
                                                  player_->duration_us(), player_->completed())) ||
            (chosen && !model_->sleep_timer.sleeping() && model_->play(*chosen));
        player_.reset();
        ptv::PlayRequest request;
        if (next && model_->take_play_request(&request))
        {
            open_player(std::move(request));
            return true;
        }
        return open_menu();
    }

    // Backup and restore, into the data folder's own "USB drive".
    bool store(const ptv::StorageRequest &request)
    {
        timer_.discard(); // the console does this on a thread of its own
        const std::string archive = request.drive + "/ProsperoTV-backup.sqlite3";
        std::string error;
        model_->begin_storage();
        {
            const ptv::jobs::AllowBlocking wait("live storage"); // the console waits per frame
            while (!model_->poll_storage())
                ptv::platform::sleep_ms(10);
        }
        bool ok = model_->close_for_storage();
        if (!ok)
            error = "The USB operation could not start. No settings were changed.";
        else if (request.action == ptv::StorageAction::backup)
            ok = ptv::backup_settings(options_.data, archive, error);
        else if (request.action == ptv::StorageAction::restore)
            ok = ptv::restore_settings(options_.data, archive, error);
        else if (request.action == ptv::StorageAction::share_import && request.shared_library)
            ok = ptv::import_shared_library(options_.data, *request.shared_library, error);
        else
            ok = ptv::export_failure_report(options_.data,
                                            request.drive + "/ProsperoTV-failure.txt", error);
        app_->stop_preview();
        app_.reset();
        const auto sleep_timer = model_->sleep_timer;
        model_.reset();
        std::string recovered;
        if (!ptv::recover_settings(options_.data, recovered))
        {
            std::fprintf(stderr, "%s\n", recovered.c_str());
            return false;
        }
        model_ = std::make_unique<ptv::Model>(options_.data);
        session_.reset();     // as on the console: the restored library has its own items
        pace();
        model_->view.tab = 5; // back to Settings
        model_->sleep_timer = sleep_timer;
        model_->resume_last(false);
        settings_ = load_settings(options_.data);
        using ptv::StorageResult;
        storage_.result = !ok ? StorageResult::failed
                          : request.action == ptv::StorageAction::backup  ? StorageResult::backed_up
                          : request.action == ptv::StorageAction::restore ? StorageResult::restored
                          : request.action == ptv::StorageAction::share_import
                              ? StorageResult::imported
                              : StorageResult::report_saved;
        storage_.error = ok ? std::string{} : error;
        return open_menu();
    }

    const Options &options_;
    live::Server &server_;
    live::Screen &screen_;
    Encoder encoder_;
    std::unique_ptr<ptv::Model> model_;
    ptv::UiSession session_; // outlives each app_, as on the console
    ptv::Settings settings_;
    std::unique_ptr<ptv::App> app_;
    std::unique_ptr<live::Player> player_;
    ptv::PlayRequest request_;
    ptv::StorageOutcome storage_; // said by the next menu
    Controllers controllers_;
    hui::InputTracker tracker_;
    hui::ui::Feedback feedback_;
    ptv::Frame frame_;
    std::vector<std::uint8_t> pixels_, background_, video_;
    bool loaded_ = false, larger_text_ = false, intro_played_ = false;
    bool typing_ = false; // the last frame had the on-screen keyboard
    bool changed_ = true; // something the recorded frame does not say
    bool moved_ = false;  // the live preview's picture
    int announced_ = -1;
    float played_ = 0;
    std::uint64_t drawn_ = 0;
    float drawn_time_ = 0;
    Clock::time_point drawn_at_, touched_;
    ptv::diag::FrameTimer timer_{ptv::platform::monotonic_us};
    std::uint64_t frames_ = 0;
};

bool number(const char *text, int low, int high, int *value)
{
    char *end = nullptr;
    const long parsed = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || parsed < low || parsed > high)
        return false;
    *value = static_cast<int>(parsed);
    return true;
}

bool read_options(int argc, char **argv, Options *options)
{
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view name = argv[i];
        bool ok = true;
        if (name == "--reset")
            options->reset = true;
        else if (name == "--empty")
            options->empty = true;
        else if (name == "--no-video-preview")
            options->preview = false;
        else if (name == "--intro")
            options->intro = true;
        else if (name == "--large")
            options->large = true;
        else if (name == "--slow-sources")
            options->slow_sources = true;
        else if (i + 1 >= argc)
            ok = false;
        else if (name == "--art")
            ok = live::parse_art_mode(argv[++i], &options->art);
        else if (name == "--port")
            ok = number(argv[++i], 1, 65535, &options->server.port);
        else if (name == "--bind")
            options->server.address = argv[++i];
        else if (name == "--allow-host")
            options->server.hosts.emplace_back(argv[++i]);
        else if (name == "--page")
            options->server.page_dir = argv[++i];
        else if (name == "--fonts")
            options->fonts = argv[++i];
        else if (name == "--playlist")
            options->playlist = argv[++i];
        else if (name == "--logo")
            options->logo = argv[++i];
        else if (name == "--data")
            options->data = argv[++i];
        else if (name == "--size")
        {
            char x = 0, extra = 0;
            ok = std::sscanf(argv[++i], "%d%c%d%c", &options->width, &x, &options->height,
                             &extra) == 3 &&
                 x == 'x' && options->width >= 320 && options->width <= 3840 &&
                 options->height >= 180 && options->height <= 2160;
        }
        else
            ok = false;
        if (!ok)
        {
            std::fprintf(stderr, "not understood: %.*s (see tools/host-live.sh --help)\n",
                         static_cast<int>(name.size()), name.data());
            return false;
        }
    }
    if (options->fonts.empty() || options->playlist.empty() || options->logo.empty() ||
        options->data.empty() || options->server.page_dir.empty())
    {
        std::fprintf(stderr, "start this with tools/host-live.sh\n");
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    Options options;
    if (!read_options(argc, argv, &options))
        return 2;
    for (const int signal : {SIGINT, SIGTERM, SIGHUP})
        std::signal(signal, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    std::string error;
    bool fresh = false, port_in_use = false;
    // The port comes first: when it is taken, nothing else has happened yet.
    live::Server server;
    if (!server.start(options.server, &error, &port_in_use))
    {
        std::fprintf(stderr, "cannot listen on %s\n", error.c_str());
        if (port_in_use)
            std::fprintf(stderr,
                         "Another program (another live preview?) has port %d: stop it, or "
                         "choose a port: tools/host-live.sh %d\n",
                         options.server.port, options.server.port + 1);
        return port_in_use ? 3 : 1;
    }
    const int lock = open_data(options, &fresh, &error);
    if (lock < 0)
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    live::Screen screen;
    if (!screen.open(options.width, options.height))
    {
        std::fprintf(stderr, "no surfaceless EGL OpenGL 4.5 context (Mesa's EGL and llvmpipe)\n");
        return 1;
    }
    if (!live::prepare_demo(options.data + "/demo", options.playlist, options.logo,
                            options.large, options.art) ||
        (fresh && !options.empty && !live::add_demo_sources(options.data)) ||
        (options.slow_sources && !live::add_slow_sources(options.data, options.data + "/demo")) ||
        !ptv::recover_settings(options.data, error))
    {
        std::fprintf(stderr, "the data folder %s could not be prepared: %s\n", options.data.c_str(),
                     error.empty() ? "a write failed" : error.c_str());
        return 1;
    }
    if (ftruncate(lock, 0) != 0)
        std::fprintf(stderr, "%s: the next start will begin with new data\n", options.data.c_str());
    host::set_preview(options.preview);
    const char *language = std::getenv("TV_SYSTEM_LANGUAGE");
    if (language != nullptr)
        ptv::set_console_language(std::atoi(language));

    std::printf("\nProsperoTV live preview: http://localhost:%d/   (Ctrl-C stops it)\n"
                "Data: %s%s\n",
                options.server.port, options.data.c_str(), fresh ? " (new)" : "");
    if (options.server.address != "127.0.0.1")
        std::printf("Listening on %s. In a container, publish the port to the host's loopback "
                    "only: -p 127.0.0.1:%d:%d\n",
                    options.server.address.c_str(), options.server.port, options.server.port);
    std::fflush(stdout);
    // The lines the console keeps in its app log ([slow] frames, [stall]s).
    ptv::diag::set_log([](const char *line) { std::fprintf(stderr, "%s\n", line); });
    // A wait on the frame thread outside the known ones stops the preview.
    ptv::jobs::mark_ui_thread();
    ptv::jobs::set_mode(ptv::jobs::Mode::abort);

    bool ok = true;
    {
        Preview preview(options, server, screen);
        ok = preview.run();
    }
    server.stop();
    std::printf("\nLive preview stopped.\n");
    close(lock);
    return ok ? 0 : 1;
}
