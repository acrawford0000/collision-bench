#include "graphics.hpp"
#include "nuklear_ui.h"
#include <shobjidl.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <stdexcept>

namespace {
using Clock = std::chrono::steady_clock;
double milliseconds(Clock::time_point at = Clock::now()) {
    return std::chrono::duration<double, std::milli>(at.time_since_epoch()).count();
}

constexpr auto Title = L"Bend Collision Bench | Nuklear";
constexpr int DrawValues[]{0, 1000, 6000, 20000, MaxBodies};
constexpr const char* DrawNames[]{"Off", "1,000", "6,000", "20,000", "All bodies"};
constexpr float WarmupMs = 5000, SampleMs = 10000, StallMs = 1000;
const nk_color Background = nk_rgb(12, 15, 20), Panel = nk_rgb(22, 28, 37),
    Text = nk_rgb(231, 238, 246), Muted = nk_rgb(150, 167, 185), Line = nk_rgb(52, 68, 87),
    Accent = nk_rgb(113, 225, 188), Violet = nk_rgb(168, 158, 250), Amber = nk_rgb(244, 179, 105);

std::string grouped(unsigned n) {
    auto value = std::to_string(n);
    for (int i = static_cast<int>(value.size()) - 3; i > 0; i -= 3) value.insert(i, 1, ',');
    return value;
}
std::string decimal(double number, int places = 1) {
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%.*f", places, number);
    return buffer;
}
double p95(std::vector<double> values) {
    if (values.empty()) return 0;
    const auto index = (values.size() * 95 + 99) / 100 - 1;
    std::nth_element(values.begin(), values.begin() + index, values.end());
    return values[index];
}

struct Options {
    int count = 4000, draw = 6000, arena = 0;
    std::filesystem::path trace, report;
};

Options arguments() {
    int argc{};
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) throw std::runtime_error("Could not read startup arguments.");
    Options options;
    try {
        auto integer = [](const std::wstring& value, int low, int high) {
            std::size_t end = 0;
            int number = std::stoi(value, &end);
            if (end != value.size() || number < low || number > high)
                throw std::runtime_error("Argument value out of range.");
            return number;
        };
        for (int i = 1; i < argc; ++i) {
            const std::wstring key = argv[i];
            if (++i == argc) throw std::runtime_error("A startup option is missing its value.");
            const std::wstring value = argv[i];
            if (key == L"--count") options.count = integer(value, 100, MaxBodies);
            else if (key == L"--draw") options.draw = integer(value, 0, MaxBodies);
            else if (key == L"--arena-px") options.arena = integer(value, 200, 2000);
            else if (key == L"--trace") options.trace = value;
            else if (key == L"--report") options.report = value;
            else throw std::runtime_error("Unknown startup option.");
        }
        if (!options.report.empty()) { options.count = 128000; options.draw = 20000; }
        if (!options.report.empty() && !options.arena) options.arena = 720;
    } catch (...) { LocalFree(argv); throw; }
    LocalFree(argv);
    return options;
}

struct Counts {
    std::uint64_t frames = 0, fresh = 0;
};

struct Timing {
    Counts start;
    double first = 0, last = 0;
    std::vector<double> intervals;
    void begin(double now, Counts counts) {
        first = now; last = 0; start = counts; intervals.clear();
    }
    void draw(double now) {
        if (last) intervals.push_back(now - last);
        last = now;
    }
};
struct Hud { double fps = 0, fpsP95 = 0, fresh = 0; };

class App {
public:
    App(HWND window, const Options& options, const std::filesystem::path& enginePath)
        : window_(window), options_(options), graphics_(window, width(), height()), engine_(enginePath),
          count_(options.count), target_(count_), limit_(options.draw) {
        if (!options_.trace.empty()) {
            trace_.open(options_.trace);
            if (!trace_) throw std::runtime_error("Could not open the interaction trace.");
        }
        if (!options_.report.empty()) {
            report_.open(options_.report);
            if (!report_) throw std::runtime_error("Could not open the measurement report.");
            setForeground();
        }
        layout();
        initGui();
        hudTiming_.begin(milliseconds(), counters_);
        if (!engine_.control({Reset, unsigned(count_), unsigned(limit_), 1}))
            throw std::runtime_error("Could not start the scene.");
        changing_ = true;
    }

    ~App() { nk_d3d11_shutdown(); }

    int loop() {
        bool occluded = false;
        const double deadline = milliseconds() + 60000;
        nk_input_begin(gui_);
        while (!exit_) {
            const bool hasFrame = !IsIconic(window_) && !benchmarkInFlight_ && !occluded &&
                                  (running_ || repaint_ || benchmarkPending_);
            const HANDLE waitables[]{engine_.event(), graphics_.pacing()};
            const DWORD timeout = occluded && !benchmarkInFlight_ ? 150 :
                report_.is_open() ? 500 : trace_.is_open() ? 100 : INFINITE;
            const DWORD wait = MsgWaitForMultipleObjectsEx(hasFrame ? 2 : 1, waitables, timeout,
                                                          QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (wait == WAIT_FAILED) throw std::runtime_error("The window wait failed.");
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) { exit_ = true; break; }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (exit_) break;
            update(engine_.status());
            if (report_.is_open() && milliseconds() > deadline && !success_)
                throw std::runtime_error("Measurement did not finish within one minute.");
            if (IsIconic(window_) || benchmarkInFlight_) continue;
            if (occluded) {
                occluded = !graphics_.visible();
                continue;
            }
            if (hasFrame && wait == WAIT_OBJECT_0 + 1) {
                repaint_ = false;
                nk_input_end(gui_);
                occluded = !paint();
                nk_input_begin(gui_);
            } else if (trace_.is_open() && snapshot_ && !running_ && milliseconds() - lastTrace_ > 95) {
                traceSample(milliseconds());
            }
        }
        return report_.is_open() && !success_ ? 2 : 0;
    }

    LRESULT message(UINT msg, WPARAM w, LPARAM l) {
        switch (msg) {
            case WM_PAINT:
                repaint_ = true;
                break;
            case WM_SIZE:
                if (w != SIZE_MINIMIZED) resize_ = repaint_ = true;
                return 0;
            case WM_DPICHANGED: {
                const auto* rect = reinterpret_cast<const RECT*>(l);
                SetWindowPos(window_, nullptr, rect->left, rect->top, rect->right - rect->left,
                             rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
                resize_ = repaint_ = true;
                return 0;
            }
            case WM_GETMINMAXINFO: {
                auto* info = reinterpret_cast<MINMAXINFO*>(l);
                info->ptMinTrackSize.x = 688;
                info->ptMinTrackSize.y = 510;
                return 0;
            }
            case WM_LBUTTONDOWN:
            case WM_MOUSEMOVE:
            case WM_LBUTTONUP:
                pointer(msg, GET_X_LPARAM(l), GET_Y_LPARAM(l));
                break;
            case WM_CAPTURECHANGED:
            case WM_CANCELMODE:
            case WM_KILLFOCUS:
                releaseDrag();
                break;
        }
        if (gui_ && nk_d3d11_handle_event(window_, msg, w, l)) {
            if (!benchmarkInFlight_) repaint_ = true;
            return 0;
        }
        return DefWindowProcW(window_, msg, w, l);
    }

private:
    unsigned width() const { RECT rect{}; GetClientRect(window_, &rect); return rect.right; }
    unsigned height() const { RECT rect{}; GetClientRect(window_, &rect); return rect.bottom; }
    void setForeground() {
        SetWindowPos(window_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(window_);
    }
    float px(float logical) const { return logical * scale_; }

    void layout() {
        width_ = float(width()); height_ = float(height());
        dpi_ = float(GetDpiForWindow(window_)) / 96;
        scale_ = std::max(0.65f, std::min({dpi_, width_ / 970, height_ / 710}));
        if (options_.arena) scale_ = std::min(scale_, 1.0f);
        const float padding = px(20);
        panelX_ = width_ - px(348);
        const float top = px(117), bottom = height_ - px(50);
        float side = std::max(1.0f, std::min(panelX_ - 2 * padding, bottom - top));
        if (options_.arena) side = std::min(side, float(options_.arena));
        arena_ = {std::floor((panelX_ - side) / 2), std::floor((top + bottom - side) / 2), std::floor(side)};
    }

    void initGui() {
        gui_ = nk_d3d11_init(graphics_.device(), int(width_), int(height_), 512 * 1024, 128 * 1024);
        struct nk_font_atlas* atlas;
        nk_d3d11_font_stash_begin(&atlas);
        wchar_t windows[MAX_PATH]{};
        GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
        const auto fonts = std::filesystem::path(windows) / L"Fonts";
        auto add = [&](const wchar_t* file, float size) {
            const auto path = (fonts / file).string();
            return nk_font_atlas_add_from_file(atlas, path.c_str(), size, nullptr);
        };
        const auto font = add(L"segoeui.ttf", px(15));
        const auto heading = add(L"seguisb.ttf", px(26));
        const auto metric = add(L"seguisb.ttf", px(21));
        nk_d3d11_font_stash_end();
        font_ = font ? &font->handle : gui_->style.font;
        heading_ = heading ? &heading->handle : font_;
        metric_ = metric ? &metric->handle : font_;
        nk_style_set_font(gui_, font_);
        nk_color colors[NK_COLOR_COUNT];
        std::fill(std::begin(colors), std::end(colors), Panel);
        colors[NK_COLOR_TEXT] = Text; colors[NK_COLOR_WINDOW] = Panel;
        colors[NK_COLOR_HEADER] = Panel; colors[NK_COLOR_BORDER] = Line;
        colors[NK_COLOR_BUTTON] = nk_rgb(31, 43, 57);
        colors[NK_COLOR_BUTTON_HOVER] = nk_rgb(48, 68, 85);
        colors[NK_COLOR_BUTTON_ACTIVE] = nk_rgb(53, 92, 86);
        colors[NK_COLOR_TOGGLE] = Line; colors[NK_COLOR_TOGGLE_HOVER] = Muted;
        colors[NK_COLOR_TOGGLE_CURSOR] = Accent; colors[NK_COLOR_SELECT] = colors[NK_COLOR_BUTTON];
        colors[NK_COLOR_SELECT_ACTIVE] = colors[NK_COLOR_BUTTON_ACTIVE];
        colors[NK_COLOR_PROPERTY] = colors[NK_COLOR_BUTTON]; colors[NK_COLOR_EDIT] = colors[NK_COLOR_BUTTON];
        colors[NK_COLOR_EDIT_CURSOR] = Accent; colors[NK_COLOR_COMBO] = colors[NK_COLOR_BUTTON];
        colors[NK_COLOR_SCROLLBAR] = Panel; colors[NK_COLOR_SCROLLBAR_CURSOR] = Line;
        colors[NK_COLOR_SCROLLBAR_CURSOR_HOVER] = Muted; colors[NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = Accent;
        nk_style_from_table(gui_, colors);
        gui_->style.window.border = 1;
        gui_->style.window.rounding = 8;
        gui_->style.window.padding = nk_vec2(14, 12);
        gui_->style.window.spacing = nk_vec2(7, 5);
        gui_->style.button.rounding = 4;
        gui_->style.button.border = 1;
    }

    void update(const Status& status) {
        if (!running_ && status.snapshot != state_.snapshot) repaint_ = true;
        state_ = status;
        if (!status.error.empty()) throw std::runtime_error(status.error);
        if (changing_ && !status.active) {
            changing_ = false;
            ready_ = repaint_ = true;
            refresh_ = true;
            if (trace_) trace_ << "{\"event\":\"control\",\"op\":" << status.completed
                               << ",\"running\":" << (running_ ? "true" : "false")
                               << ",\"tick\":" << status.header.physicsTick << "}" << std::endl;
        }
        if (benchmarkInFlight_ && !status.active && status.result) finishBenchmark(*status.result);
    }

    bool paint() {
        if (resize_) {
            layout();
            graphics_.resize(unsigned(width_), unsigned(height_));
            nk_d3d11_resize(graphics_.context(), int(width_), int(height_));
            resize_ = false;
        }
        const double now = milliseconds();
        const bool holding = stage_ == Stage::StallDrain || stage_ == Stage::Stall;
        if (ready_ && !changing_ && !holding && !benchmarkPending_ && (running_ || refresh_)) {
            engine_.poll(!running_);
            refresh_ = false;
        }
        const bool newSnapshot = !holding && !changing_ && state_.snapshot && state_.snapshot != snapshot_;
        if (newSnapshot) {
            if (snapshot_ && state_.snapshot->header.poseTick > snapshot_->header.poseTick)
                blendPeriod_ = blendPeriod_ * 0.75 + std::min(80.0, now - received_) * 0.25;
            snapshot_ = state_.snapshot;
            received_ = now;
        } else if (!state_.snapshot && !holding) {
            snapshot_.reset();
        }
        if (!running_) hud_ = {};
        const double hudMs = now - hudTiming_.first;
        if (running_ && hudMs >= 500) {
            hud_ = {(counters_.frames - hudTiming_.start.frames) * 1000.0 / hudMs,
                    p95(hudTiming_.intervals), (counters_.fresh - hudTiming_.start.fresh) * 1000.0 / hudMs};
            hudTiming_.begin(now, counters_);
        }

        buildChrome();
        if (!benchmarkPending_) controls();
        else benchmarkOverlay();
        graphics_.clear();
        const bool draw = !benchmarkPending_ && limit_ && snapshot_ && !snapshot_->poses.empty();
        if (draw) {
            const float interpolate = running_ ? float(std::clamp((now - received_) / blendPeriod_, 0.0, 1.0)) : 1;
            graphics_.bodies(*snapshot_, arena_, interpolate, report_.is_open() ? 1.0f : dpi_);
        }
        nk_d3d11_render(graphics_.context(), NK_ANTI_ALIASING_ON);
        const bool visible = graphics_.present();
        if (draw) ++drawCalls_;
        if (draw && visible) {
            ++counters_.frames;
            if (newSnapshot || !hasPresentedPose_) ++counters_.fresh;
            hasPresentedPose_ = true;
            if (running_) hudTiming_.draw(now);
            if (stage_ == Stage::Live) liveTiming_.draw(now);
        }
        if (trace_.is_open() && snapshot_ && now - lastTrace_ > 95) traceSample(now);
        if (report_.is_open()) measure(now);
        if (benchmarkPending_) sendBenchmark();
        return visible;
    }

    void staticText(struct nk_command_buffer* canvas, float x, float y, float w, float h,
                    const std::string& value, const struct nk_user_font* font, nk_color color) {
        nk_draw_text(canvas, nk_rect(x, y, w, h), value.c_str(), int(value.size()), font,
                     nk_rgba(0, 0, 0, 0), color);
    }

    void buildChrome() {
        nk_style_push_style_item(gui_, &gui_->style.window.fixed_background, nk_style_item_hide());
        if (nk_begin(gui_, "Window frame", nk_rect(0, 0, width_, height_),
                     NK_WINDOW_NO_INPUT | NK_WINDOW_NO_SCROLLBAR)) {
            auto* canvas = nk_window_get_canvas(gui_);
            const float x = px(20), header = px(25), card = px(140);
            nk_fill_rect(canvas, nk_rect(x, header + px(7), px(4), px(33)), px(2), Accent);
            staticText(canvas, x + px(15), header, px(292), px(32), "Bend Collision Bench", heading_, Text);
            staticText(canvas, x + px(16), header + px(35), px(275), px(24), "CUDA PHYSICS  /  DIRECT3D 11", font_, Muted);
            const char* names[]{"PHYSICS Hz", "SNAPSHOTS/s", "RENDER FPS", "P95 FRAME"};
            const std::string values[]{decimal(running_ ? state_.header.hz : 0, 0), decimal(hud_.fresh, 0),
                decimal(hud_.fps, 0), decimal(hud_.fpsP95, 2) + " ms"};
            const float start = width_ - px(20) - card * 4;
            for (int i = 0; i < 4; ++i) {
                const float left = start + i * card;
                nk_fill_rect(canvas, nk_rect(left, px(22), card - px(8), px(66)), px(7), Panel);
                staticText(canvas, left + px(12), px(28), card - px(20), px(19), names[i], font_, Muted);
                staticText(canvas, left + px(12), px(48), card - px(20), px(30), values[i], metric_, i == 0 ? Accent : Text);
            }
            nk_stroke_line(canvas, x, px(101), width_ - x, px(101), 1, Line);
            nk_stroke_rect(canvas, nk_rect(arena_.x - 1, arena_.y - 1, arena_.side + 2, arena_.side + 2), 2, 1, Line);
            const float foot = height_ - px(31);
            const char* labels[]{"Circle", "Box", "Triangle"};
            const nk_color colors[]{Accent, Violet, Amber};
            for (int i = 0; i < 3; ++i) {
                const float left = x + px(91 * i);
                const float cy = foot + px(10);
                if (i == 0) nk_fill_circle(canvas, nk_rect(left, cy - px(4), px(8), px(8)), colors[i]);
                if (i == 1) nk_fill_rect(canvas, nk_rect(left, cy - px(4), px(8), px(8)), px(1), colors[i]);
                if (i == 2) nk_fill_triangle(canvas, left, cy + px(4), left + px(4), cy - px(4),
                                            left + px(8), cy + px(4), colors[i]);
                staticText(canvas, left + px(14), foot, px(72), px(19), labels[i], font_, Muted);
            }
            std::string scene = grouped(count_) + " simulated  /  " +
                grouped(limit_ && snapshot_ && !benchmarkPending_ ? unsigned(snapshot_->poses.size()) : 0) + " drawn";
            staticText(canvas, std::max(px(278), panelX_ - px(265)), foot, px(250), px(19), scene, font_, Text);
            if (!snapshot_ || !limit_) {
                const char* empty = !ready_ ? "Starting the CUDA solver" :
                    !limit_ ? "Body drawing is off" : "Waiting for a completed snapshot";
                staticText(canvas, arena_.x + px(24), arena_.y + px(20), arena_.side - px(48), px(24), empty, font_, Muted);
            }
        }
        nk_end(gui_);
        nk_style_pop_style_item(gui_);
    }

    void row(float height = 25, int columns = 1) { nk_layout_row_dynamic(gui_, px(height), columns); }
    void label(const std::string& text, nk_color color = Text) { nk_label_colored(gui_, text.c_str(), NK_TEXT_LEFT, color); }
    bool button(const char* text, bool primary = false) {
        if (primary) {
            nk_style_push_style_item(gui_, &gui_->style.button.normal, nk_style_item_color(nk_rgb(31, 83, 72)));
            nk_style_push_style_item(gui_, &gui_->style.button.hover, nk_style_item_color(nk_rgb(44, 105, 90)));
        }
        const bool hit = nk_button_label(gui_, text);
        if (primary) { nk_style_pop_style_item(gui_); nk_style_pop_style_item(gui_); }
        return hit;
    }
    void traceWidget(const char* name) {
        if (!trace_ || wroteWidgets_) return;
        const auto box = nk_widget_bounds(gui_);
        trace_ << "{\"event\":\"widget\",\"name\":\"" << name << "\",\"x\":" << box.x
               << ",\"y\":" << box.y << ",\"w\":" << box.w << ",\"h\":" << box.h << "}" << std::endl;
    }

    void controls() {
        if (nk_begin(gui_, "Controls", nk_rect(panelX_, px(115), width_ - panelX_ - px(20), height_ - px(148)),
                     NK_WINDOW_BORDER)) {
            const bool locked = !ready_ || changing_;
            if (locked) nk_widget_disable_begin(gui_);
            row(32); nk_style_push_font(gui_, metric_); label("Scene"); nk_style_pop_font(gui_);
            row(34, 3);
            traceWidget("pause"); if (button(running_ ? "Pause" : "Resume", true)) configure(count_, limit_, !running_, false);
            const bool disableStep = running_ && !locked;
            if (disableStep) nk_widget_disable_begin(gui_);
            traceWidget("step"); if (button("Step")) step();
            if (disableStep) nk_widget_disable_end(gui_);
            if (button("Reset")) configure(count_, limit_, running_, true);
            row(20); label("Simulated bodies", Muted);
            row(30, 2);
            nk_property_int(gui_, "#Bodies", 100, &target_, MaxBodies, 100, 10);
            if (button("Apply") && target_ != count_) configure(target_, limit_, running_, false);
            row(27, 3);
            if (button("+1,000")) configure(std::min(int(MaxBodies), count_ + 1000), limit_, running_, false);
            if (button("+10,000")) configure(std::min(int(MaxBodies), count_ + 10000), limit_, running_, false);
            if (button("x2")) configure(std::min(int(MaxBodies), count_ * 2), limit_, running_, false);
            row(20); label("Draw limit", Muted);
            row(30);
            const auto selected = std::find(std::begin(DrawValues), std::end(DrawValues), limit_);
            if (selected != std::end(DrawValues)) {
                const int next = nk_combo(gui_, DrawNames, 5, int(selected - DrawValues), int(px(26)), nk_vec2(px(225), px(170)));
                if (DrawValues[next] != limit_) configure(count_, DrawValues[next], running_, false);
            } else {
                const char* custom[]{"Off", "1,000", "6,000", "20,000", "All bodies", "Custom"};
                const int next = nk_combo(gui_, custom, 6, 5, int(px(26)), nk_vec2(px(225), px(188)));
                if (next < 5) configure(count_, DrawValues[next], running_, false);
            }
            row(19); label("CUDA step " + decimal(state_.header.ms, 3) + " ms   /   p95 " +
                           decimal(state_.header.p95, 3) + " ms", Muted);
            row(39); nk_style_push_font(gui_, metric_); label("Isolated benchmark"); nk_style_pop_font(gui_);
            row(18, 2); label("Measured steps", Muted); label("Warm-up steps", Muted);
            row(30, 2);
            nk_property_int(gui_, "#Measured", 1, &steps_, 1000, 10, 1);
            nk_property_int(gui_, "#Warmup", 0, &warmup_, 120, 1, 1);
            row(34);
            traceWidget("benchmark"); if (button(("Benchmark " + grouped(count_) + " bodies").c_str(), true))
                startBenchmark(count_);
            row(18); label("Sweep ceiling", Muted);
            row(30, 2);
            nk_property_int(gui_, "#Ceiling", count_, &ceiling_, MaxBodies, 1000, 20);
            if (button("Sweep x2") && ceiling_ > count_) startBenchmark(ceiling_);
            if (locked) nk_widget_disable_end(gui_);
            row(34, 2); label("Latest result");
            if (results_.empty()) nk_widget_disable_begin(gui_);
            traceWidget("export"); if (button("Export CSV")) csv();
            if (results_.empty()) nk_widget_disable_end(gui_);
            if (!results_.empty()) {
                const auto& r = results_.back();
                row(20); label(grouped(unsigned(r[0])) + " bodies  /  " + grouped(unsigned(r[1])) + " steps", Accent);
                row(20); label("Host mean " + decimal(r[3], 3) + " ms  /  p95 " + decimal(r[5], 3) + " ms", Text);
                row(20); label("CUDA p50 " + decimal(r[8], 3) + " ms  /  p95 " + decimal(r[9], 3) + " ms", Muted);
            }
            if (!notice_.empty()) { row(24); label(notice_, Amber); }
        }
        nk_end(gui_);
        wroteWidgets_ = true;
    }

    void benchmarkOverlay() {
        if (nk_begin(gui_, "Benchmark in progress", nk_rect(panelX_, px(115), width_ - panelX_ - px(20), px(115)),
                     NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR | NK_WINDOW_NO_INPUT)) {
            row(32); nk_style_push_font(gui_, metric_); label("Measuring solver"); nk_style_pop_font(gui_);
            row(23); label(grouped(unsigned(benchCount_)) + " bodies  /  viewport suspended", Muted);
        }
        nk_end(gui_);
    }

    void configure(int count, int limit, bool running, bool reset) {
        if (changing_ || benchmarkPending_) return;
        const auto operation = reset ? Reset : count_ != count ? Resize : Config;
        if (!engine_.control({operation, unsigned(count), unsigned(limit), unsigned(running)})) return;
        releaseDrag();
        if (operation != Config || limit != limit_) {
            snapshot_.reset(); graphics_.resetPoses(); hasPresentedPose_ = false;
        }
        if (count_ != count || reset) target_ = count;
        if (running_ != running) hudTiming_.begin(milliseconds(), counters_);
        count_ = count; limit_ = limit; running_ = running;
        repaint_ = true;
        ceiling_ = std::max(ceiling_, count_);
        changing_ = true;
    }

    void step() {
        if (changing_ || running_ || benchmarkPending_) return;
        changing_ = engine_.control({Step});
    }

    void releaseDrag() {
        if (!held_) return;
        held_ = 0;
        engine_.drag({Drag});
        repaint_ = true;
        if (trace_) trace_ << "{\"event\":\"drag-release\"}" << std::endl;
        refresh_ = true;
    }

    void pointer(UINT msg, float x, float y) {
        if (msg == WM_LBUTTONUP) { releaseDrag(); return; }
        if (!snapshot_ || !limit_ || changing_ || benchmarkPending_ || benchmarkInFlight_) return;
        const float nx = (x - arena_.x) / arena_.side, ny = (y - arena_.y) / arena_.side;
        const float world = snapshot_->header.world;
        if (msg == WM_LBUTTONDOWN) {
            if (held_ || nx < 0 || nx >= 1 || ny < 0 || ny >= 1) return;
            const float tolerance = world * px(6) / arena_.side;
            float best = std::numeric_limits<float>::infinity();
            for (unsigned i = 0; i < snapshot_->poses.size(); ++i) {
                const auto& body = snapshot_->poses[i];
                const float dx = nx * world - body.x, dy = ny * world - body.y;
                const float d = dx * dx + dy * dy, radius = std::max(tolerance, body.radius);
                if (d < best && d <= radius * radius) {
                    best = d;
                    heldSlot_ = i;
                    held_ = unsigned(std::uint64_t(i) * unsigned(snapshot_->header.count) / snapshot_->poses.size()) + 1;
                }
            }
            if (held_ && trace_) trace_ << "{\"event\":\"drag-pick\",\"id\":" << held_
                                      << ",\"slot\":" << heldSlot_ << "}" << std::endl;
        }
        if (!held_) return;
        Request request{Drag};
        request.held = held_;
        request.x = std::clamp(nx, -0.1f, 1.1f) * world;
        request.y = std::clamp(ny, -0.1f, 1.1f) * world;
        engine_.drag(request);
        refresh_ = true;
    }

    void startBenchmark(int highest) {
        if (!ready_ || changing_ || benchmarkPending_ || benchmarkInFlight_) return;
        releaseDrag();
        engine_.holdFrames();
        benchCount_ = count_;
        benchCeiling_ = highest;
        benchmarkPending_ = true;
        if (trace_) trace_ << "{\"event\":\"benchmark-queued\"}" << std::endl;
        SetWindowTextW(window_, L"Bend Collision Bench | Measuring solver");
    }

    void sendBenchmark() {
        // Finish any frame already in the pipe before establishing the isolation counters.
        const auto status = engine_.status();
        if (status.queries != status.responses) return;
        benchQueries_ = status.queries;
        benchDraws_ = drawCalls_;
        benchmarkPending_ = false;
        benchmarkInFlight_ = engine_.control({Bench, unsigned(benchCount_), 0, unsigned(steps_), unsigned(warmup_)});
        if (!benchmarkInFlight_) throw std::runtime_error("Could not start the isolated benchmark.");
        if (trace_) trace_ << "{\"event\":\"benchmark-start\",\"requests\":" << benchQueries_
                           << ",\"draws\":" << benchDraws_ << "}" << std::endl;
    }

    void finishBenchmark(const BenchResult& result) {
        const auto queryDelta = state_.queries - benchQueries_, drawDelta = drawCalls_ - benchDraws_;
        benchmarkInFlight_ = false;
        repaint_ = true;
        // Preserve input releases in flight, and clear actions made while the controls were hidden.
        nk_input_begin(gui_);
        results_.push_back(result);
        if (trace_) trace_ << "{\"event\":\"benchmark-finish\",\"requestsDuring\":" << queryDelta
                            << ",\"drawsDuring\":" << drawDelta << ",\"count\":" << result[0]
                            << ",\"steps\":" << result[1] << ",\"meanMs\":" << result[3] << "}" << std::endl;
        if (benchCount_ < benchCeiling_) {
            benchCount_ = std::min(benchCeiling_, benchCount_ * 2);
            benchmarkPending_ = true;
        } else {
            SetWindowTextW(window_, Title);
            refresh_ = true;
            notice_.clear();
        }
        if (stage_ == Stage::Isolated) {
            report_ << "  \"isolated\": {\"entities\":" << result[0] << ",\"steps\":" << result[1]
                << ",\"warmup\":" << result[2] << ",\"meanMs\":" << result[3]
                << ",\"p50Ms\":" << result[4] << ",\"p95Ms\":" << result[5]
                << ",\"elapsedMs\":" << result[6] << ",\"updatesPerSec\":" << result[7]
                << ",\"gpuP50Ms\":" << result[8] << ",\"gpuP95Ms\":" << result[9]
                << ",\"requestsDuring\":" << queryDelta << ",\"bodyDrawsDuring\":" << drawDelta << "},\n";
            isolatedClean_ = !queryDelta && !drawDelta;
            afterBenchFresh_ = counters_.fresh;
            stage_ = Stage::BenchRecovery;
        }
    }

    void csv() {
        // The file picker owns mouse input once it opens, including the triggering button release.
        if (GetCapture() == window_) ReleaseCapture();
        const auto pointer = gui_->input.mouse.pos;
        nk_input_button(gui_, NK_BUTTON_LEFT, int(pointer.x), int(pointer.y), 0);
        if (trace_.is_open()) trace_ << "{\"event\":\"csv-open\"}" << std::endl;
        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::filesystem::path path;
        HRESULT result = initialized;
        if (SUCCEEDED(initialized)) {
            using Microsoft::WRL::ComPtr;
            {
                ComPtr<IFileSaveDialog> dialog;
                result = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
                if (SUCCEEDED(result)) {
                    const COMDLG_FILTERSPEC filters[]{{L"CSV files", L"*.csv"}};
                    dialog->SetFileTypes(ARRAYSIZE(filters), filters);
                    dialog->SetDefaultExtension(L"csv");
                    dialog->SetFileName(L"Bend benchmark.csv");
                    result = dialog->Show(window_);
                }
                if (SUCCEEDED(result)) {
                    ComPtr<IShellItem> item;
                    result = dialog->GetResult(&item);
                    if (SUCCEEDED(result)) {
                        PWSTR fileName = nullptr;
                        result = item->GetDisplayName(SIGDN_FILESYSPATH, &fileName);
                        if (SUCCEEDED(result)) path = fileName;
                        CoTaskMemFree(fileName);
                    }
                }
            }
            CoUninitialize();
        }
        if (FAILED(result)) {
            if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                notice_ = "Save dialog failed (" + std::to_string(result) + ")";
            if (trace_.is_open()) trace_ << "{\"event\":\"csv-close\",\"result\":" << result << "}" << std::endl;
            return;
        }
        std::ofstream file(path);
        file << "entities,steps,warmup,mean_ms,p50_ms,p95_ms,elapsed_ms,updates_per_sec,gpu_p50_ms,gpu_p95_ms\n";
        for (const auto& row : results_) {
            for (unsigned i = 0; i < row.size(); ++i) file << (i ? "," : "") << row[i];
            file << '\n';
        }
        file.close();
        notice_ = file ? "CSV saved" : "Could not save the CSV";
        if (trace_.is_open()) trace_ << "{\"event\":\"csv-save\",\"rows\":" << results_.size()
                                    << ",\"ok\":" << (file ? "true" : "false") << "}" << std::endl;
    }

    void traceSample(double now) {
        lastTrace_ = now;
        const auto& poses = snapshot_->poses;
        const unsigned slot = std::min(held_ ? heldSlot_ : lastPickedSlot_, unsigned(poses.size() - 1));
        if (held_) lastPickedSlot_ = heldSlot_;
        const auto& pose = poses[slot];
        const float scale = arena_.side / snapshot_->header.world;
        trace_ << "{\"event\":\"sample\",\"tick\":" << state_.header.physicsTick
               << ",\"snapshotTick\":" << snapshot_->header.poseTick << ",\"shown\":" << poses.size()
               << ",\"slot\":" << slot << ",\"poseX\":" << arena_.x + pose.x * scale
               << ",\"poseY\":" << arena_.y + pose.y * scale << ",\"shape\":" << pose.shape
               << ",\"held\":" << held_ << ",\"queries\":" << state_.queries
               << ",\"draws\":" << drawCalls_ << "}" << std::endl;
    }

    enum class Stage { Wait, Warm, Live, StallDrain, Stall, Recover, Isolated, BenchRecovery };
    void measure(double now) {
        switch (stage_) {
            case Stage::Wait:
                if (snapshot_ && snapshot_->poses.size() == 20000) {
                    if (int(arena_.side) != options_.arena)
                        throw std::runtime_error("The requested measurement arena does not fit the display.");
                    std::array<unsigned, 3> shapes{};
                    for (const auto& pose : snapshot_->poses) ++shapes[unsigned(pose.shape) % 3];
                    const auto& adapter = graphics_.adapter();
                    report_ << std::fixed << std::setprecision(6) << "{\n  \"adapter\":\""
                        << std::string(adapter.begin(), adapter.end()) << "\",\"renderApi\":\"Direct3D 11\","
                        << "\"widthPx\":" << width_ << ",\"heightPx\":" << height_ << ",\"arenaPx\":" << arena_.side
                        << ",\"dpiScale\":" << dpi_ << ",\"simulated\":128000,\"drawn\":20000,"
                        << "\"shapeCounts\":[" << shapes[0] << ',' << shapes[1] << ',' << shapes[2] << "],\n";
                    phaseAt_ = now;
                    stage_ = Stage::Warm;
                }
                break;
            case Stage::Warm:
                if (now - phaseAt_ >= WarmupMs) {
                    report_ << "  \"liveWarmupMs\":" << now - phaseAt_ << ",\n";
                    liveTiming_.begin(now, counters_);
                    tickBefore_ = state_.header.physicsTick;
                    stage_ = Stage::Live;
                }
                break;
            case Stage::Live:
                if (now - liveTiming_.first >= SampleMs) {
                    const double elapsed = now - liveTiming_.first, seconds = elapsed / 1000;
                    const auto frames = counters_.frames - liveTiming_.start.frames;
                    const auto fresh = counters_.fresh - liveTiming_.start.fresh;
                    const auto ticks = state_.header.physicsTick - tickBefore_;
                    report_ << "  \"live\":{\"elapsedMs\":" << elapsed << ",\"ticks\":" << ticks
                        << ",\"physicsHz\":" << ticks / seconds << ",\"fresh\":" << fresh
                        << ",\"freshPerSecond\":" << fresh / seconds << ",\"frames\":" << frames
                        << ",\"renderFps\":" << frames / seconds << ",\"p95FrameMs\":" << p95(liveTiming_.intervals) << "},\n";
                    engine_.holdFrames();
                    stage_ = Stage::StallDrain;
                }
                break;
            case Stage::StallDrain:
                if (state_.queries == state_.responses) {
                    queriesBefore_ = state_.queries;
                    stallRevision_ = state_.snapshot ? state_.snapshot->header.revision : ~0u;
                    tickBefore_ = state_.header.physicsTick;
                    stallCounters_ = counters_;
                    phaseAt_ = now;
                    stage_ = Stage::Stall;
                }
                break;
            case Stage::Stall:
                if (now - phaseAt_ >= StallMs) {
                    const auto requests = state_.queries - queriesBefore_;
                    const auto fresh = counters_.fresh - stallCounters_.fresh;
                    stallClean_ = !requests && !fresh;
                    report_ << "  \"stalledConsumer\":{\"heldMs\":" << now - phaseAt_
                        << ",\"requestsDuring\":" << requests << ",\"freshDuring\":" << fresh
                        << ",\"cachedFrames\":" << counters_.frames - stallCounters_.frames
                        << ",\"tickBefore\":" << tickBefore_ << ',';
                    refresh_ = true;
                    stage_ = Stage::Recover;
                }
                break;
            case Stage::Recover:
                if (state_.responses > queriesBefore_ && snapshot_ &&
                    snapshot_->header.revision != stallRevision_ && snapshot_->header.poseTick > tickBefore_) {
                    const auto ticks = state_.header.physicsTick - tickBefore_;
                    stallClean_ = stallClean_ && ticks > 0;
                    report_ << "\"tickAfter\":" << state_.header.physicsTick << ",\"solverTicks\":" << ticks
                        << ",\"tickBracketApproxMs\":" << now - phaseAt_ << ",\"freshRecovered\":true},\n";
                    steps_ = 600; warmup_ = 30;
                    stage_ = Stage::Isolated;
                    startBenchmark(count_);
                }
                break;
            case Stage::Isolated:
                break;
            case Stage::BenchRecovery:
                if (counters_.fresh > afterBenchFresh_) {
                    success_ = stallClean_ && isolatedClean_;
                    report_ << "  \"freshAfterIsolated\":true,\"passed\":" << (success_ ? "true" : "false") << "\n}\n";
                    report_.flush();
                    exit_ = true;
                }
                break;
        }
    }

    HWND window_;
    Options options_;
    Graphics graphics_;
    Engine engine_;
    struct nk_context* gui_ = nullptr;
    const struct nk_user_font *font_ = nullptr, *heading_ = nullptr, *metric_ = nullptr;
    std::shared_ptr<const Snapshot> snapshot_;
    Status state_;
    Arena arena_;
    float width_ = 0, height_ = 0, dpi_ = 1, scale_ = 1, panelX_ = 0;
    int count_, target_, limit_, steps_ = 60, warmup_ = 10, ceiling_ = 160000;
    int benchCount_ = 0, benchCeiling_ = 0;
    bool running_ = true, ready_ = false, changing_ = false, refresh_ = true, resize_ = false, exit_ = false;
    bool repaint_ = true, benchmarkPending_ = false, benchmarkInFlight_ = false, hasPresentedPose_ = false, wroteWidgets_ = false;
    unsigned held_ = 0, heldSlot_ = 0, lastPickedSlot_ = 0;
    std::uint64_t drawCalls_ = 0, benchQueries_ = 0, benchDraws_ = 0;
    double received_ = 0, blendPeriod_ = 12, lastTrace_ = 0;
    std::vector<BenchResult> results_;
    std::string notice_;
    Counts counters_, stallCounters_;
    Timing hudTiming_, liveTiming_;
    Hud hud_;
    std::ofstream trace_, report_;
    Stage stage_ = Stage::Wait;
    double phaseAt_ = 0;
    float tickBefore_ = 0;
    unsigned stallRevision_ = ~0u;
    std::uint64_t queriesBefore_ = 0, afterBenchFresh_ = 0;
    bool stallClean_ = false, isolatedClean_ = false, success_ = false;
};

LRESULT CALLBACK windowProcedure(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (app) return app->message(msg, w, l);
    return DefWindowProcW(window, msg, w, l);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    Options options;
    HWND window = nullptr;
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        options = arguments();
        WNDCLASSW cls{};
        cls.style = CS_DBLCLKS;
        cls.hInstance = instance;
        cls.lpszClassName = L"BendCollisionNuklear";
        cls.lpfnWndProc = windowProcedure;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (!RegisterClassW(&cls)) throw std::runtime_error("Could not register the benchmark window.");
        RECT workArea{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
        const int workWidth = workArea.right - workArea.left, workHeight = workArea.bottom - workArea.top;
        const float dpi = float(GetDpiForSystem()) / 96;
        const int desiredWidth = std::max(int(1190 * dpi), options.arena + 410);
        const int desiredHeight = std::max(int(885 * dpi), options.arena + 170);
        RECT bounds{0, 0, std::min(desiredWidth, workWidth - 30), std::min(desiredHeight, workHeight - 55)};
        const DWORD style = WS_OVERLAPPEDWINDOW;
        AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, GetDpiForSystem());
        const int winWidth = bounds.right - bounds.left, winHeight = bounds.bottom - bounds.top;
        window = CreateWindowW(cls.lpszClassName, Title, style, workArea.left + (workWidth - winWidth) / 2,
                               workArea.top + (workHeight - winHeight) / 2, winWidth, winHeight,
                               nullptr, nullptr, instance, nullptr);
        if (!window) throw std::runtime_error("Could not create the benchmark window.");
        wchar_t path[32768]{};
        const DWORD pathSize = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
        if (!pathSize || pathSize >= ARRAYSIZE(path)) throw std::runtime_error("Could not resolve the executable path.");
        auto exe = std::filesystem::path(path).parent_path() / L"bin" / L"BendPhysics.exe";
        ShowWindow(window, show ? show : SW_SHOWNORMAL);
        int rc;
        {
            App app(window, options, exe);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));
            try { rc = app.loop(); }
            catch (...) { SetWindowLongPtrW(window, GWLP_USERDATA, 0); throw; }
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        }
        if (IsWindow(window)) DestroyWindow(window);
        return rc;
    } catch (const std::exception& error) {
        if (window && IsWindow(window)) DestroyWindow(window);
        if (!options.report.empty()) {
            std::ofstream log{std::filesystem::path(options.report.wstring() + L".error.txt")};
            log << error.what() << '\n';
        } else {
            MessageBoxA(nullptr, error.what(), "Bend Collision Bench", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}


