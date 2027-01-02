// SPDX-License-Identifier: GPL-3.0-or-later
//
// ORBIT's native PS5 screen. Dark obsidian canvas with restrained cyan/blue
// accents, a geometric ORBIT core emblem reacting strictly to live runtime
// state, and eight dock pages: Home, Chat, Library, Models, Memory, Settings,
// Console, and API. All conversation, streaming, memory, game library, and
// tone state flows directly from OrbitApp; no second runtime or knowledge
// manager is created here.
#include "dashboard.hpp"
#include "orbit_ui_state.hpp"
#include "suggested.hpp"
#include "version.hpp"

#include "ui/glyphs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace ps5lm {

using hui::Action;
using hui::Direction;
using hui::gfx::Color;
using hui::gfx::Rect;
namespace gfx      = hui::gfx;
namespace ui       = hui::ui;
namespace tween    = hui::tween;
namespace orbit_ui = orbit::ps5::ui_state;
using Cue          = hui::audio::Cue;

namespace {

// ---- ORBIT design language ------------------------------------------------------

const Color kBase    = Color::rgb(orbit_ui::kOrbitBaseHex);
const Color kSurface = Color::rgb(orbit_ui::kOrbitSurfaceHex);
const Color kRaised  = Color::rgb(orbit_ui::kOrbitRaisedHex);
const Color kHair    = Color::rgb(orbit_ui::kOrbitHairHex);
const Color kInk     = Color::rgb(orbit_ui::kOrbitInkHex);
const Color kInk2    = Color::rgb(orbit_ui::kOrbitInk2Hex);
const Color kInk3    = Color::rgb(orbit_ui::kOrbitInk3Hex);
const Color kCyan    = Color::rgb(orbit_ui::kOrbitCyanHex);
const Color kBlue    = Color::rgb(orbit_ui::kOrbitBlueHex);
const Color kRed     = Color::rgb(orbit_ui::kOrbitRedHex);
const Color kAmber   = Color::rgb(orbit_ui::kOrbitAmberHex);
const Color kGreen   = Color::rgb(orbit_ui::kOrbitGreenHex);
const Color kBlack   = Color::rgb(0x000000);

constexpr float kLeft = 96.0f, kRight = 1824.0f;
constexpr float kTitleY = 182.0f;                 // page titles' baseline
constexpr float kDockY = 966.0f;                  // the dock's top edge
constexpr float kDockPitch = 156.0f;              // spacious 4-tab dock clear of bottom-right hints
constexpr float kRailW = 330.0f, kRailPitch = 76.0f, kRailH = 64.0f;
constexpr float kListX = 486.0f, kListY = 236.0f, kRowPitch = 92.0f, kRowH = 80.0f;
constexpr int   kVisibleRows = 7;
constexpr float kTau = 6.2831853f;
constexpr const char * kDash = "\xE2\x80\x93";  // an en dash: nothing to show

constexpr const char * kPageNames[Dashboard::kPages] = {
    "Home", "Chat", "Models", "Settings"
};
constexpr const char * kSectionNames[Dashboard::kSections] = {
    "On this PS5", "Suggested", "Search", "Downloads", "Game Library"
};

// The market's searches, switched with L2/R2: Hugging Face's most downloaded
// GGUF repositories, then the families the presets know.
constexpr const char * kMarketChips[] = { "Popular", "Qwen", "Gemma", "Llama", "Mistral", "Phi", "Granite" };
constexpr int          kMarketChipCount = 7;

// ---- Settings -------------------------------------------------------------------

enum class Setting : int { orbit_tone, orbit_spoiler, sounds, exit_hint,
                           obs_status, obs_frames, obs_timestamps, obs_interval, obs_start, obs_pause_resume, obs_stop,
                           auto_load, default_model, ctx_cap, kv_type, disk_cache, disk_cache_mib,
                           tools, scratch_limit, clear_scratch, download_dir, storage, orbit_storage,
                           orbit_provider_mode, remote_enabled, remote_host, remote_port,
                           remote_api_key, remote_model, remote_test_conn, remote_discover_models,
                           remote_status, orbit_endpoint, api_key, open_api,
                           introspect, debug_report, report_kernel_log, open_console, open_diagnostics };

struct SettingRow {
    Setting      id;
    const char * label;
    const char * help;
};

struct SettingCategory {
    const char * name;
    SettingRow   rows[12];
    int          count;
};

constexpr SettingCategory kCategories[] = {
    { "General",
      { { Setting::orbit_tone, "Personality tone", "Applies to ORBIT replies and saves to orbit_config.json" },
        { Setting::orbit_spoiler, "Spoiler filter", "Depends on pack spoiler metadata; applies to subsequent queries" },
        { Setting::sounds, "Event sounds", "Off by default. Navigation sounds are disabled; enables ready/complete cues only" },
        { Setting::exit_hint, "Exit shortcut", "Double-press Circle on Home to open the close ORBIT confirmation dialog" } },
      4 },
    { "Observation",
      { { Setting::obs_status, "Status", "Signal-only observation controller (no retail framebuffer capture)" },
        { Setting::obs_frames, "Frames", "Deduplication and coarse scene-change signal counters" },
        { Setting::obs_timestamps, "Timestamps", "Last received and last processed frame times (UTC)" },
        { Setting::obs_interval, "Sampling interval", "Experimental 1-2 FPS target; reduced under Elevated pressure" },
        { Setting::obs_start, "Start observation", "Begins accepting validated frames for background sampling" },
        { Setting::obs_pause_resume, "Pause / Resume", "Pauses or resumes without dropping existing chat" },
        { Setting::obs_stop, "Stop observation", "Stops background jobs and releases observation buffers" } },
      7 },
    { "Model",
      { { Setting::auto_load, "Load a model at launch", "Off: the app opens and waits for a choice" },
        { Setting::default_model, "Model to load", "One of the models on this PS5" },
        { Setting::ctx_cap, "Longest context", "The longest that fits, up to this; applies at the next load" },
        { Setting::kv_type, "Context cache", "Auto picks the best that fits; a fixed type trades length for quality" },
        { Setting::disk_cache, "Disk cache spillover", "Spill prompt cache to SSD and expand context when VRAM is tight" },
        { Setting::disk_cache_mib, "Disk cache limit", "SSD space reserved for saved prompt cache files (2 GB - 32 GB)" } },
      6 },
    { "Storage",
      { { Setting::tools, "File tools", "The browser chat may read and write files in /data/ORBIT/scratch" },
        { Setting::scratch_limit, "Warn above", "A notification when that folder grows past this" },
        { Setting::clear_scratch, "Clear the scratch folder", "Deletes everything the chat's tools wrote" },
        { Setting::download_dir, "Save downloads to", "Internal storage, or ORBIT/models on an M.2 or USB drive" },
        { Setting::storage, "Where ORBIT keeps its files", "Full storage, or its own while the HEN keeps /data closed" },
        { Setting::orbit_storage, "Memory backend", "Persistent local JSON storage for chat and memories" } },
      6 },
    { "Connectivity",
      { { Setting::orbit_provider_mode, "Inference provider", "Select Local PS5 runtime or Android Remote Host (no silent fallback)" },
        { Setting::remote_enabled, "Remote host enabled", "Must be enabled to send requests to ORBIT-Android-Host" },
        { Setting::remote_host, "Remote host / IP", "IPv4 or hostname only (no scheme, port, credentials, or path)" },
        { Setting::remote_port, "Remote port", "TCP port for ORBIT-Android-Host (default 8080)" },
        { Setting::remote_api_key, "Remote API key", "Stored in 0600 token file (never written to JSON or displayed)" },
        { Setting::remote_model, "Remote model", "Auto uses discovered model; or pick a specific model ID" },
        { Setting::remote_test_conn, "Test remote connection", "Checks /health then authenticated /v1/models" },
        { Setting::remote_discover_models, "Discover remote models", "Queries /v1/models on the configured remote host" },
        { Setting::remote_status, "Remote diagnostics", "Safe status, latency, tokens, and remote cancel limitation" },
        { Setting::orbit_endpoint, "Loopback runtime", "Internal llama-server endpoint owned by this application" },
        { Setting::api_key, "API key", "The chat page and every client must send it. A change restarts the model" },
        { Setting::open_api, "API endpoints & examples", "Open the full local API reference and curl examples" } },
      12 },
    { "Advanced",
      { { Setting::introspect, "Logits and activations API",
          "Off: /v1/introspect is closed. On: the raw numbers. A change restarts the model" },
        { Setting::debug_report, "Create a debug report", "One file to attach to a GitHub issue, with no keys or tokens in it" },
        { Setting::report_kernel_log, "Include the kernel log", "Its last 1 MiB, read from klogsrv; off unless you switch it on" },
        { Setting::open_console, "Console monitoring", "Open live temperature, power, GPU and CPU charts" },
        { Setting::open_diagnostics, "Diagnostics & logs", "Open app and llama-server logs with error filtering" } },
      5 },
};
constexpr int kCategoryCount = orbit_ui::kSettingsCategoryCount;  // 6 categories

constexpr uint32_t     kObsIntervalSteps[] = { 500, 1000, 2000, 5000 };
constexpr uint32_t     kCtxSteps[] = { 4096, 8192, 12288, 16384, 24576, 32768, 49152, 65536, 98304, 131072, 196608, 262144 };
constexpr const char * kKvSteps[] = { "auto", "f16", "q8_0", "q8_0/q4_0", "q4_0" };
constexpr const char * kDiskCacheSteps[] = { "off", "auto", "on" };
constexpr uint32_t     kDiskCacheMibSteps[] = { 2048, 4096, 8192, 16384, 32768 };
constexpr uint32_t     kScratchSteps[] = { 1, 2, 5, 10, 20 };

constexpr int   kLogLines = 20;
constexpr float kLogLineH = 29.0f;

// ---- small helpers ----------------------------------------------------------------

float put(gfx::DrawList & l, const ui::FontRef & f, std::string_view v, float x, float y, float size, Color c,
           gfx::Align a = gfx::Align::left) {
    return ui::text(l, f, v, x, y, size, c, a);
}

void sheet(gfx::DrawList & l, const Rect & r) {
    l.rounded_rect({ 0, 0, 1920, 1080 }, 0, kBlack.with_alpha(0.62f));
    l.shadow({ r.x, r.y + 16, r.w, r.h }, 24, 48, kBlack.with_alpha(0.5f));
    l.rounded_rect(r, 24, kSurface);
}

std::string format(const char * fmt, double v) {
    char t[48];
    std::snprintf(t, sizeof(t), fmt, v);
    return t;
}

// "9,120"
std::string thousands(uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = (int) s.size() - 3; i > 0; i -= 3) {
        s.insert((size_t) i, ",");
    }
    return s;
}

// Sizes as the console's own screens give them: binary gigabytes, called GB.
std::string gb(double gib) { return format("%.1f GB", gib); }
std::string gb_text(std::string s) {
    for (size_t at = s.find("GiB"); at != std::string::npos; at = s.find("GiB", at)) {
        s.replace(at, 3, "GB");
    }
    return s;
}

// "Qwen3.8-27B-UD-IQ2_XXS" -> "Qwen3.8 27B" and "UD-IQ2_XXS": the build starts
// at the first part that names a quantization.
bool quant_part(const std::string & p) {
    std::string u = p;
    std::transform(u.begin(), u.end(), u.begin(), [](unsigned char c) { return (char) std::toupper(c); });
    const auto starts = [&](const char * s) { return u.rfind(s, 0) == 0; };
    return u == "UD" || u == "BF16" || u == "F16" || u == "F32" || starts("MXFP") || u.find("_K") != std::string::npos ||
           (u.size() > 1 && (u[0] == 'Q' || starts("IQ") || starts("TQ") || starts("PQ")) &&
            std::isdigit((unsigned char) u[u[0] == 'Q' ? 1 : 2]));
}

void split_name(const std::string & label, std::string * name, std::string * build) {
    std::vector<std::string> parts;
    size_t at = 0;
    while (at <= label.size()) {
        const size_t dash = label.find('-', at);
        parts.push_back(label.substr(at, dash == std::string::npos ? std::string::npos : dash - at));
        if (dash == std::string::npos) {
            break;
        }
        at = dash + 1;
    }
    name->clear();
    build->clear();
    bool in_build = false;
    for (const auto & p : parts) {
        in_build = in_build || quant_part(p);
        std::string & to = in_build ? *build : *name;
        if (!in_build && (p == "it" || p == "Instruct" || p == "GGUF")) {
            continue;
        }
        to += (to.empty() ? "" : in_build ? "-" : " ") + p;
    }
    if (name->empty()) {
        *name = label;
    }
}

// A slim bar: the track, and the share filled.
void meter(gfx::DrawList & l, float x, float y, float w, float share, Color c) {
    l.rounded_rect({ x, y, w, 4 }, 2, kHair);
    if (share > 0.002f) {
        l.rounded_rect({ x, y, std::max(4.0f, w * tween::clamp01(share)), 4 }, 2, c);
    }
}

// The model's speed over the last two minutes as one line, newest on the
// right, on a faint floor; Tesla's energy graph, not a dashboard chart.
// A series of up to 120 points between lo and hi, newest at the right edge.
void plot(gfx::DrawList & l, const std::vector<float> & v, const Rect & g, Color c, float lo, float hi) {
    if (v.size() < 2 || hi <= lo) {
        return;
    }
    const float step = g.w / 119.0f;
    const auto at = [&](float x) { return g.y + g.h - tween::clamp01((x - lo) / (hi - lo)) * g.h; };
    float lx = 0, ly = 0;
    for (size_t age = 0; age < v.size(); ++age) {
        const float x = g.x + g.w - (float) age * step;
        const float y = at(v[v.size() - 1 - age]);
        if (age > 0) {
            l.line(lx, ly, x, y, 2.0f, c);
        }
        lx = x;
        ly = y;
    }
    l.circle(g.x + g.w, at(v.back()), 5, c);
}

void trace(gfx::DrawList & l, const std::vector<float> & v, const Rect & g, Color c) {
    l.line(g.x, g.y + g.h, g.x + g.w, g.y + g.h, 1.5f, kHair);
    float top = 1.0f;
    for (float x : v) {
        top = std::max(top, x);
    }
    plot(l, v, g, c, 0, top * 1.15f);
}

// Geometric ORBIT core emblem: concentric pulsing rings and three orbiting nodes.
// Color and motion speed strictly reflect real runtime state.
void draw_orbit_core(gfx::DrawList & l, float cx, float cy, float radius, float clock,
                     orbit_ui::RuntimeSeverity severity, bool busy, bool loading) {
    const Color accent = severity == orbit_ui::RuntimeSeverity::error   ? kRed
                       : severity == orbit_ui::RuntimeSeverity::offline ? kAmber
                       : severity == orbit_ui::RuntimeSeverity::ok      ? kCyan
                       : kBlue;
    const float speed = (busy || loading) ? 1.85f : (severity == orbit_ui::RuntimeSeverity::error ? 0.5f : 0.7f);
    const float pulse = 0.5f + 0.5f * std::sin(clock * (busy ? 5.0f : 1.9f));

    // Soft outer halo and subtle inner chamber.
    l.circle(cx, cy, radius * (1.22f + 0.08f * pulse), accent.with_alpha(busy ? 0.12f : 0.06f));
    l.circle(cx, cy, radius * 0.96f, kSurface.with_alpha(0.92f));
    l.ring(cx, cy, radius, 2.0f, kHair);
    l.ring(cx, cy, radius * 0.78f, 2.4f, accent.with_alpha(0.32f + 0.30f * pulse));
    l.ring(cx, cy, radius * 0.52f, 2.0f, gfx::mix(kBlue, accent, 0.65f).with_alpha(0.55f + 0.35f * pulse));

    // Three orbital nodes gliding along distinct radii.
    for (int i = 0; i < 3; ++i) {
        const float r = radius * (i == 0 ? 1.0f : i == 1 ? 0.78f : 0.52f);
        const float ang = clock * speed * (i == 1 ? -0.78f : i == 2 ? 1.25f : 0.55f) + (float) i * 2.0943951f;
        const float nx = cx + std::cos(ang) * r;
        const float ny = cy + std::sin(ang) * r;
        l.circle(nx, ny, i == 0 ? 4.5f : 3.5f, i == 2 ? kInk : accent);
    }

    // Core jewel.
    l.circle(cx, cy, radius * (0.20f + 0.03f * pulse), accent.with_alpha(0.28f));
    l.circle(cx, cy, radius * 0.14f, accent);
    l.circle(cx, cy, radius * 0.06f, kInk);
}

Color severity_color(orbit_ui::RuntimeSeverity s) {
    switch (s) {
        case orbit_ui::RuntimeSeverity::ok:      return kGreen;
        case orbit_ui::RuntimeSeverity::active:  return kCyan;
        case orbit_ui::RuntimeSeverity::loading: return kBlue;
        case orbit_ui::RuntimeSeverity::error:   return kRed;
        case orbit_ui::RuntimeSeverity::offline:
        default:                                 return kAmber;
    }
}

enum class HomeDest : int { chat, models, memory, library };
struct HomeTileSpec {
    const char * title;
    HomeDest     dest;
};
constexpr HomeTileSpec kHomeTiles[4] = {
    { "Chat",         HomeDest::chat },
    { "Models",       HomeDest::models },
    { "Memory",       HomeDest::memory },
    { "Game Library", HomeDest::library },
};

Rect home_tile_rect(int idx) {
    const float x0 = 1032.0f, y0 = 216.0f;
    const float gap = 24.0f;
    const float tw = (kRight - x0 - gap) * 0.5f;
    const float th = 196.0f;
    const int col = idx % 2;
    const int row = idx / 2;
    return { x0 + (tw + gap) * (float) col, y0 + (th + gap) * (float) row, tw, th };
}

void icon_memory(gfx::DrawList & l, float cx, float cy, Color c) {
    for (int i = 0; i < 3; ++i) {
        const float y = cy - 9 + 9.0f * (float) i;
        l.bordered_rect({ cx - 14, y - 3.5f, 28, 7 }, 3.5f, Color::rgb(0).with_alpha(0), 2.0f, c);
    }
}

void icon_library(gfx::DrawList & l, float cx, float cy, Color c) {
    l.bordered_rect({ cx - 14, cy - 13, 12, 26 }, 2.5f, Color::rgb(0).with_alpha(0), 2.2f, c);
    l.bordered_rect({ cx + 2, cy - 13, 12, 26 }, 2.5f, Color::rgb(0).with_alpha(0), 2.2f, c);
    l.line(cx - 2, cy - 9, cx + 2, cy - 9, 2.0f, c);
}

// The dock's line icons for the 4 primary tabs, drawn with clean strokes.
void icon(gfx::DrawList & l, int page, float cx, float cy, Color c) {
    const float w = 2.5f;
    switch (page) {
        case Dashboard::kHomePage:
            l.ring(cx, cy, 13, w, c);
            l.ring(cx, cy, 6.5f, 1.8f, c.with_alpha(0.7f));
            l.circle(cx, cy, 2.5f, c);
            break;
        case Dashboard::kChatPage:
            l.bordered_rect({ cx - 15, cy - 12, 30, 20 }, 6, Color::rgb(0).with_alpha(0), w, c);
            l.line(cx - 8, cy + 8, cx - 12, cy + 14, w, c);
            l.line(cx - 12, cy + 14, cx - 1, cy + 8, w, c);
            break;
        case Dashboard::kModelsPage: {
            const float r = 15, h = 13;
            const float px[] = { cx, cx + h, cx + h, cx, cx - h, cx - h };
            const float py[] = { cy - r, cy - r / 2, cy + r / 2, cy + r, cy + r / 2, cy - r / 2 };
            for (int i = 0; i < 6; ++i) {
                l.line(px[i], py[i], px[(i + 1) % 6], py[(i + 1) % 6], w, c);
            }
            l.line(cx, cy, cx - h, cy - r / 2, w, c);
            l.line(cx, cy, cx + h, cy - r / 2, w, c);
            l.line(cx, cy, cx, cy + r, w, c);
            break;
        }
        default: {
            const float knobs[] = { -6, 7, -1 };
            for (int i = 0; i < 3; ++i) {
                const float y = cy - 10 + 10.0f * (float) i;
                l.line(cx - 16, y, cx + 16, y, w, c);
                l.circle(cx + knobs[i], y, 5.5f, kBase);
                l.ring(cx + knobs[i], y, 5.0f, w, c);
            }
            break;
        }
    }
}

// A Tesla-style switch: a pill, blue and knob right when on.
void toggle_switch(gfx::DrawList & l, float right, float cy, bool on) {
    const Rect r{ right - 64, cy - 18, 64, 36 };
    l.rounded_rect(r, 18, on ? kBlue : kHair);
    l.circle(on ? r.x + r.w - 18 : r.x + 18, cy, 14, on ? kInk : kInk2);
}

// Greedy word wrap to `width`; a word longer than a line is cut.
std::vector<std::string> wrap(const ui::FontRef & f, const std::string & raw, float size, float width) {
    std::string text = raw;  // line breaks and tabs have no glyph: spaces
    std::replace_if(text.begin(), text.end(), [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
    std::vector<std::string> lines;
    std::string line;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(' ', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string word = text.substr(at, end - at);
        const std::string next = line.empty() ? word : line + " " + word;
        if (!line.empty() && f.measure(next, size) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = next;
        }
        at = end + 1;
    }
    if (!line.empty()) {
        lines.push_back(line);
    }
    for (auto & l : lines) {
        l = f.font->fit(l, size, width);
    }
    return lines;
}

int first_visible(int cursor, int rows) {
    return std::clamp(cursor - kVisibleRows / 2, 0, std::max(0, rows - kVisibleRows));
}

bool in_rect(float x, float y, const Rect & r) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

// Mirrors hui::ui::draw_hints() right-aligned layout.
int controller_hint_hit(float px, float py, const ui::Fonts & fonts, const ui::Hint * hints, int count, float right_x,
                        const ui::HintLayout & layout) {
    if (count <= 0 || py < layout.cy - 28.0f || py > layout.cy + 28.0f) {
        return -1;
    }
    const ui::FontRef & face   = layout.font ? *layout.font : fonts.regular;
    float               cursor = right_x - ui::measure_hints(fonts, hints, count, layout);
    for (int i = 0; i < count; ++i) {
        const ui::Hint & h = hints[i];
        float w = ui::button_width(h.button, layout.size);
        if (h.second != ui::Button::none) {
            w += 6.0f + ui::button_width(h.second, layout.size);
        }
        w += 12.0f + face.measure(h.label, layout.text_size);
        if (px >= cursor - 10.0f && px <= cursor + w + 10.0f) {
            return i;
        }
        cursor += w + layout.item_gap;
    }
    return -1;
}

const char * kbm_cap_label(const ui::Hint & h) {
    if (h.button == ui::Button::l1 && h.second == ui::Button::r1) {
        return "Tab";
    }
    if (h.button == ui::Button::l2 && h.second == ui::Button::r2) {
        return "Q / E";
    }
    switch (h.button) {
        case ui::Button::cross: return "Enter";
        case ui::Button::circle: return "Esc";
        case ui::Button::square: return "X";
        case ui::Button::triangle: return "T";
        case ui::Button::l1: return "[";
        case ui::Button::r1: return "]";
        case ui::Button::l2: return "Q";
        case ui::Button::r2: return "E";
        case ui::Button::dpad: return h.label && std::strcmp(h.label, "Scroll") == 0 ? "Wheel" : "Arrows";
        case ui::Button::options: return "F10";
        default: return "";
    }
}

void measure_kbm_item(const ui::Fonts & fonts, const ui::Hint & h, const ui::HintLayout & layout,
                      float * out_cap_w, float * out_label_w, float * out_total_w) {
    const ui::FontRef & face     = layout.font ? *layout.font : fonts.regular;
    const char *        cap_txt  = kbm_cap_label(h);
    const float         cap_size = layout.text_size * 0.85f;
    const float         cap_text = fonts.semibold.measure(cap_txt, cap_size);
    const float         cap_w    = cap_txt[0] == '\0' ? 0.0f : std::max(layout.size, cap_text + 22.0f);
    const float         lbl_w    = h.label ? face.measure(h.label, layout.text_size) : 0.0f;
    if (out_cap_w) *out_cap_w = cap_w;
    if (out_label_w) *out_label_w = lbl_w;
    if (out_total_w) *out_total_w = cap_w + (cap_w > 0.0f ? 10.0f : 0.0f) + lbl_w;
}

float measure_kbm_total(const ui::Fonts & fonts, const ui::Hint * hints, int count, const ui::HintLayout & layout) {
    float total = 0.0f;
    for (int i = 0; i < count; ++i) {
        float item_w = 0.0f;
        measure_kbm_item(fonts, hints[i], layout, nullptr, nullptr, &item_w);
        total += item_w;
        if (i + 1 < count) {
            total += layout.item_gap;
        }
    }
    return total;
}

// Mirrors Dashboard::draw_action_hints() KBM cap-and-label layout.
int kbm_hint_hit(float px, float py, const ui::Fonts & fonts, const ui::Hint * hints, int count, float right_x,
                 const ui::HintLayout & layout) {
    if (count <= 0 || py < layout.cy - 28.0f || py > layout.cy + 28.0f) {
        return -1;
    }
    float cursor = right_x - measure_kbm_total(fonts, hints, count, layout);
    for (int i = 0; i < count; ++i) {
        float item_w = 0.0f;
        measure_kbm_item(fonts, hints[i], layout, nullptr, nullptr, &item_w);
        if (px >= cursor - 10.0f && px <= cursor + item_w + 10.0f) {
            return i;
        }
        cursor += item_w + layout.item_gap;
    }
    return -1;
}

// 2 error, 1 warning, 0 neither. llama.cpp marks its lines " E " and " W ";
// the rest is matched by words, so "failures=0" is not an error.
int log_level(const std::string & line) {
    std::string low = line;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return (char) std::tolower(ch); });
    const auto has = [&](const char * w) { return low.find(w) != std::string::npos; };
    if (line.find(" E ") != std::string::npos || has("error") || has("failed") || has("exception") || has("fatal") ||
        has("abort")) {
        return 2;
    }
    if (line.find(" W ") != std::string::npos || has("warn")) {
        return 1;
    }
    return 0;
}

// "2.1 of 10.4 GB, 3.8 MB/s, 37 min left", or the note of one that waits.
std::string download_line(const Download & d) {
    char t[200];
    const double done = d.done / 1073741824.0, all = d.bytes / 1073741824.0;
    if (d.state == DownloadState::running && d.mbps > 0.05) {
        const double left_s = (double) (d.bytes - std::min(d.done, d.bytes)) / (d.mbps * 1e6);
        if (left_s >= 3600) {
            std::snprintf(t, sizeof(t), "%.1f of %.1f GB, %.1f MB/s, %.0f h %02.0f min left", done, all, d.mbps,
                          std::floor(left_s / 3600), std::fmod(left_s / 60, 60));
        } else {
            std::snprintf(t, sizeof(t), "%.1f of %.1f GB, %.1f MB/s, %.0f min left", done, all, d.mbps, std::ceil(left_s / 60));
        }
        return d.note.empty() ? std::string(t) : std::string(t) + ", " + d.note;  // the note: written without ftpsrv
    }
    std::snprintf(t, sizeof(t), "%.1f of %.1f GB", done, all);
    if (d.state == DownloadState::running) {
        // No speed: starting, or every piece is in and the note says the SHA-256 check's progress (#30).
        return std::string(t) + ", " + (d.note.empty() ? "starting" : d.note);
    }
    if (d.state == DownloadState::done) {
        return d.note;
    }
    if (!d.note.empty()) {
        return std::string(t) + ", " + d.note;
    }
    return d.state == DownloadState::queued ? std::string(t) + ", waiting its turn" : t;
}

// The value of a setting as its row shows it, and one step of it.
std::string setting_text(const Settings & s, Setting id, const std::vector<ModelRow> & models,
                         const std::vector<Drive> & drives) {
    switch (id) {
        case Setting::default_model: {
            if (s.default_model.empty()) {
                return "None";
            }
            for (const auto & m : models) {
                if (m.file == s.default_model) {
                    std::string name, build;
                    split_name(m.label, &name, &build);
                    return name + "  " + build;
                }
            }
            return "Missing";
        }
        case Setting::ctx_cap: return format("%.0fk tokens", s.ctx_cap / 1024.0);
        case Setting::kv_type: return s.kv_type == "auto" ? "Auto" : s.kv_type;
        case Setting::disk_cache:
            return s.disk_cache == "on" ? "Always on" : (s.disk_cache == "auto" ? "Auto (when near full)" : "Off");
        case Setting::disk_cache_mib: return format("%.0f GB", s.disk_cache_mib / 1024.0);
        case Setting::scratch_limit: return format("%.0f GB", (double) s.scratch_limit_gib);
        case Setting::api_key: return s.api_key.empty() ? "Off" : s.api_key;
        case Setting::download_dir: {
            for (const auto & d : drives) {
                if (d.models == s.download_dir) {
                    return d.name;
                }
            }
            return drive_name(s.download_dir) + ", not found";
        }
        default: return "";
    }
}

bool is_toggle(Setting id) {
    return id == Setting::auto_load || id == Setting::sounds || id == Setting::tools || id == Setting::introspect
        || id == Setting::report_kernel_log;
}

bool & toggle_ref(Settings & s, Setting id) {
    switch (id) {
        case Setting::auto_load:         return s.auto_load;
        case Setting::sounds:            return s.sounds;
        case Setting::introspect:        return s.introspect;
        case Setting::report_kernel_log: return s.report_kernel_log;
        default:                         return s.tools;
    }
}

bool toggle_value(const Settings & s, Setting id) {
    return is_toggle(id) && toggle_ref(const_cast<Settings &>(s), id);
}

// A row that does something when pressed, with no value of its own.
bool is_action(Setting id) {
    return id == Setting::clear_scratch || id == Setting::debug_report ||
           id == Setting::obs_start || id == Setting::obs_pause_resume || id == Setting::obs_stop ||
           id == Setting::remote_enabled || id == Setting::remote_host || id == Setting::remote_port ||
           id == Setting::remote_test_conn || id == Setting::remote_discover_models ||
           id == Setting::open_api || id == Setting::open_console || id == Setting::open_diagnostics;
}

// Read-only status rows under Settings.
bool is_info(Setting id) {
    return id == Setting::orbit_endpoint || id == Setting::orbit_storage ||
           id == Setting::remote_status ||
           id == Setting::obs_status || id == Setting::obs_frames || id == Setting::obs_timestamps ||
           id == Setting::exit_hint;
}

// Used and whole size of the app's storage, from its drive, as the row shows it.
std::string app_storage_text(const std::vector<Drive> & drives, double size_gib) {
    for (const auto & d : drives) {
        if (d.name == "App storage" && d.total > 0) {
            return format("App storage, %.1f", d.total - d.free) + format(" of %.0f GB used", d.total);
        }
    }
    return format("App storage, %.0f GB", size_gib);
}

// A row's choices, for the list X opens under it: each with the settings it
// would make, and whether it is the one set now.
struct Choice {
    std::string label, note;
    Settings    value;
    std::string orbit_tone;
    int         spoiler_level = -1;
    uint32_t    obs_interval_ms = 0;
    int         provider_mode = -1;
    int         remote_key_action = 0;  // 1 = set/replace, 2 = clear
    std::string remote_model_id;
    bool        current = false;
};

std::vector<Choice> choices_of(const Settings & s, Setting id, const std::vector<ModelRow> & models,
                               const std::vector<Drive> & drives, const orbit::ps5::OrbitUiSnapshot & orbit) {
    std::vector<Choice> out;
    const auto add = [&](std::string label, std::string note, bool current, auto set) {
        Choice c{ std::move(label), std::move(note), s, "", -1, 0, -1, 0, "", current };
        set(c.value);
        out.push_back(std::move(c));
    };
    switch (id) {
        case Setting::orbit_tone:
            for (const char * key : orbit_ui::kOrbitToneKeys) {
                Choice c{ orbit_ui::tone_display_label(key), orbit_ui::tone_description(key), s, key, -1, 0, -1, 0, "",
                          orbit.tone == key };
                out.push_back(std::move(c));
            }
            break;
        case Setting::orbit_spoiler: {
            const orbit::SpoilerLevel levels[] = {
                orbit::SpoilerLevel::None, orbit::SpoilerLevel::Mid, orbit::SpoilerLevel::Late
            };
            for (auto lvl : levels) {
                Choice c{ orbit_ui::spoiler_display_label(lvl), orbit_ui::spoiler_description(lvl), s, "",
                          static_cast<int>(lvl), 0, -1, 0, "", orbit.knowledge_spoiler_level == lvl };
                out.push_back(std::move(c));
            }
            break;
        }
        case Setting::obs_interval:
            for (uint32_t ms : kObsIntervalSteps) {
                const char * note = ms == 500 ? "Experimental 2 FPS target"
                                  : ms == 1000 ? "Experimental 1 FPS default"
                                  : ms == 2000 ? "Lower CPU / memory load (0.5 FPS)"
                                               : "Minimal polling (0.2 FPS)";
                Choice c{ format("%u ms", ms), note, s, "", -1, ms, -1, 0, "",
                          orbit.observation_configured_interval_ms == ms };
                out.push_back(std::move(c));
            }
            break;
        case Setting::orbit_provider_mode: {
            Choice local{ orbit_ui::provider_mode_display_label(orbit::ProviderTargetMode::LocalPs5),
                          "On-console llama-server loopback", s, "", -1, 0,
                          static_cast<int>(orbit::ProviderTargetMode::LocalPs5), 0, "",
                          orbit.active_provider_mode == orbit::ProviderTargetMode::LocalPs5 };
            Choice remote{ orbit_ui::provider_mode_display_label(orbit::ProviderTargetMode::RemoteLanHost),
                           "ORBIT-Android-Host over LAN (no fallback)", s, "", -1, 0,
                           static_cast<int>(orbit::ProviderTargetMode::RemoteLanHost), 0, "",
                           orbit.active_provider_mode == orbit::ProviderTargetMode::RemoteLanHost };
            out.push_back(std::move(local));
            out.push_back(std::move(remote));
            break;
        }
        case Setting::remote_api_key: {
            Choice set_key{ orbit.remote_api_key_configured ? "Replace API key" : "Set API key",
                            "Saved to 0600 token file (not shown)", s, "", -1, 0, -1, 1, "", false };
            out.push_back(std::move(set_key));
            if (orbit.remote_api_key_configured) {
                Choice clear_key{ "Clear saved API key",
                                  "Removes token file and in-memory key", s, "", -1, 0, -1, 2, "", false };
                out.push_back(std::move(clear_key));
            }
            break;
        }
        case Setting::remote_model: {
            Choice auto_choice{ "Auto",
                                orbit.remote_discovered_model.empty()
                                    ? "Use first discovered model"
                                    : ("Discovered: " + orbit.remote_discovered_model),
                                s, "", -1, 0, -1, 0, "", orbit.remote_model.empty() };
            out.push_back(std::move(auto_choice));
            bool seen_current = orbit.remote_model.empty();
            for (const auto & mid : orbit.remote_discovered_models) {
                const bool cur = (!orbit.remote_model.empty() && orbit.remote_model == mid);
                if (cur) seen_current = true;
                Choice c{ mid, "Discovered from /v1/models", s, "", -1, 0, -1, 0, mid, cur };
                out.push_back(std::move(c));
            }
            if (!seen_current && !orbit.remote_model.empty()) {
                Choice cur_override{ orbit.remote_model, "Configured override", s, "", -1, 0, -1, 0,
                                     orbit.remote_model, true };
                out.push_back(std::move(cur_override));
            }
            break;
        }
        case Setting::default_model:
            add("None", "Wait for a choice", s.default_model.empty(), [](Settings & v) { v.default_model.clear(); });
            for (const auto & m : models) {
                if (m.fits) {
                    std::string name, build;
                    split_name(m.label, &name, &build);
                    add(name + "  " + build, gb(m.size_gib), m.file == s.default_model,
                        [&](Settings & v) { v.default_model = m.file; });
                }
            }
            break;
        case Setting::ctx_cap:
            for (uint32_t c : kCtxSteps) {
                add(format("%.0fk tokens", c / 1024.0), "", s.ctx_cap == c, [c](Settings & v) { v.ctx_cap = c; });
            }
            break;
        case Setting::kv_type: {
            const char * notes[] = {
                "Best that fits",
                "Full quality, most VRAM",
                "Near full, half VRAM",
                "Q8 keys, Q4 values",
                "Smallest, quarter VRAM",
            };
            for (size_t i = 0; i < std::size(kKvSteps); ++i) {
                const std::string t = kKvSteps[i];
                add(i == 0 ? "Auto" : t, notes[i], s.kv_type == t, [&](Settings & v) { v.kv_type = t; });
            }
            break;
        }
        case Setting::disk_cache: {
            const char * labels[] = { "Off", "Auto (when near full)", "Always on" };
            const char * notes[] = {
                "RAM only, no spillover",
                "Spill when headroom low",
                "Always use SSD cache",
            };
            for (size_t i = 0; i < std::size(kDiskCacheSteps); ++i) {
                const std::string mode = kDiskCacheSteps[i];
                add(labels[i], notes[i], s.disk_cache == mode, [mode](Settings & v) { v.disk_cache = mode; });
            }
            break;
        }
        case Setting::disk_cache_mib:
            for (uint32_t m : kDiskCacheMibSteps) {
                add(format("%.0f GB", m / 1024.0), "", s.disk_cache_mib == m, [m](Settings & v) { v.disk_cache_mib = m; });
            }
            break;
        case Setting::scratch_limit:
            for (uint32_t g : kScratchSteps) {
                add(format("%.0f GB", (double) g), "", s.scratch_limit_gib == g, [g](Settings & v) { v.scratch_limit_gib = g; });
            }
            break;
        case Setting::api_key:
            add("Off", "Anyone on this network", s.api_key.empty(), [](Settings & v) { v.api_key.clear(); });
            if (!s.api_key.empty()) {
                add(s.api_key, "In use", true, [](Settings &) {});
            }
            add("Make a new key", s.api_key.empty() ? "" : "The old one stops working", false,
                [](Settings & v) { v.api_key = kMakeApiKey; });
            break;
        case Setting::download_dir:
            for (const auto & d : drives) {
                add(d.name, d.total > 0 ? gb(d.free) + " free" : "", d.models == s.download_dir,
                    [&](Settings & v) { v.download_dir = d.models; });
            }
            break;
        default: break;
    }
    return out;
}

// The base name a suggestion's model file has on the console.
const char * local_name(const SuggestedFile & f) { return f.save_as ? f.save_as : f.file; }

// Quick prompts sent from Chat when pressing Square.
constexpr const char * kOrbitQuickPrompts[] = {
    "Give me a brief status check on how you are set up right now.",
    "Summarize what you remember about my preferences.",
    "Suggest a short checklist for a focused gaming session.",
    "What is the simplest way to organize game notes?",
};
constexpr int kOrbitQuickCount = 4;

}  // namespace

// ---- state ------------------------------------------------------------------------

Dashboard::Dashboard(const ui::Fonts & fonts) : fonts_(fonts) {
    // Fallback text-entry modal styling (no custom keyboard layout overrides;
    // native PS5 SceIme SDK headers are not present in this workspace).
    ui::Theme & t = prompt_.style.theme;
    t.page = kBase;
    t.surface = kSurface;
    t.surface_high = kRaised;
    t.text = t.page_text = kInk;
    t.text_muted = t.page_text_muted = kInk2;
    t.primary = t.accent = kBlue;
    t.on_primary = t.on_secondary = kInk;
    t.secondary = kRaised;
    t.outline = kHair;
    t.focus = kBlue;
    t.heading = ui::FontRole::semibold;
    t.radius = 14;
    t.radius_card = 24;
    prompt_.style.frosted = false;
    prompt_.style.width = 1100;
    prompt_.style.max_length = 400;
}

void Dashboard::open_library() {
    page_from_ = page_;
    page_ = kModelsPage;
    page_age_ = 0;
    section_ = kLocal;
    in_list_ = true;
    local_cursor_ = 0;
    circle_back_.clear_pending();
    for (int i = 0; i < (int) live_.models.size(); ++i) {
        if (live_.models[(size_t) i].current) {
            local_cursor_ = i;
        }
    }
}

void Dashboard::open_game_library() {
    page_from_ = page_;
    page_ = kModelsPage;
    page_age_ = 0;
    section_ = kGameLibrary;
    in_list_ = false;
    lib_.confirm_delete = false;
    lib_.confirm_import = false;
    lib_.confirm_update = false;
    lib_.detail_open = false;
    circle_back_.clear_pending();
    request_ = { Request::orbit_lib_refresh, "" };
}

void Dashboard::open_memory_view() {
    page_from_ = page_;
    page_ = kChatPage;
    page_age_ = 0;
    chat_view_ = orbit_ui::ChatSubView::Memory;
    mem_.clear_confirm();
    mem_.detail_open = false;
    circle_back_.clear_pending();
    request_memory_refresh();
}

void Dashboard::show_downloads() {
    go_to(kModelsPage, nullptr);
    section_ = kDownloads;
    in_list_ = true;
}

bool Dashboard::wants_logs() const {
    return page_ == kSettingsPage && settings_view_ == orbit_ui::SettingsSubView::Diagnostics;
}

void Dashboard::go_to(int page, ui::Feedback * feedback) {
    (void) feedback;  // Phase 2.6E: navigation sounds disabled
    const int clamped = std::clamp(page, 0, kPages - 1);
    page_from_ = page_;
    page_ = clamped;
    page_age_ = 0;
    exit_dialog_ = false;
    circle_back_.clear_pending();
    lib_.confirm_delete = false;
    lib_.confirm_import = false;
    lib_.confirm_update = false;
    mem_.clear_confirm();
    if (clamped == kChatPage) {
        chat_view_ = orbit_ui::ChatSubView::Conversation;
    } else if (clamped == kSettingsPage) {
        settings_view_ = orbit_ui::SettingsSubView::None;
    }
}

bool Dashboard::has_nested_context() const {
    if (exit_dialog_ || storage_dialog_ || report_dialog_ || picker_ || market_confirm_ || market_space_) {
        return true;
    }
    if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Memory) {
        return true;
    }
    if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Conversation &&
        orbit_ui::has_voice_nested_context(orbit_.voice)) {
        return true;
    }
    if (page_ == kModelsPage) {
        return in_list_ || lib_.confirm_delete || lib_.confirm_import || lib_.confirm_update || lib_.detail_open;
    }
    if (page_ == kSettingsPage) {
        return settings_view_ != orbit_ui::SettingsSubView::None || in_rows_;
    }
    return false;
}

bool Dashboard::handle_circle_action(ui::Feedback & feedback) {
    (void) feedback;
    orbit_ui::CircleContext ctx;
    ctx.primary_tab = page_;
    ctx.keyboard_active = prompt_.is_open() || keyboard_host_.owns_circle_input();
    ctx.busy = busy();
    ctx.has_nested_context = has_nested_context();
    const auto action = circle_back_.on_circle_press(ctx, age_ms());
    if (action == orbit_ui::CircleAction::GoHome) {
        go_to(kHomePage, nullptr);
        return true;
    }
    if (action == orbit_ui::CircleAction::RequestExit) {
        exit_dialog_ = true;
        return true;
    }
    return action == orbit_ui::CircleAction::ConsumedByKeyboard || action == orbit_ui::CircleAction::ArmDoublePress;
}

void Dashboard::open_prompt(PromptTarget target, ui::Feedback & feedback) {
    if (prompt_.is_open() || !keyboard_host_.begin(static_cast<int>(target), 400, false)) {
        return;  // Prevent duplicate concurrent keyboard prompts.
    }
    circle_back_.clear_pending();
    prompt_target_ = target;
    if (target == PromptTarget::memory) {
        const bool is_game = (mem_.section == (int) orbit_ui::MemorySection::Personal &&
                              mem_.personal_tab == (int) orbit_ui::PersonalSubTab::Game &&
                              !orbit_.active_game_id.empty());
        prompt_.set_title(is_game ? ("Add memory for " + orbit_.active_game_title) : "Add general ORBIT memory");
        prompt_.field.set_placeholder(is_game ? "Note scoped strictly to the active game"
                                              : "A personal preference or note kept locally");
    } else if (target == PromptTarget::memory_edit) {
        prompt_.set_title(mem_edit_scope_ == orbit::MemoryScope::Game ? "Edit game memory" : "Edit general memory");
        prompt_.field.set_placeholder("Enter updated UTF-8 memory text (empty values rejected)");
    } else if (target == PromptTarget::memory_search) {
        prompt_.set_title("Search local memory");
        prompt_.field.set_placeholder("Search General, active Game, and current conversation");
    } else if (target == PromptTarget::voice_review) {
        prompt_.set_title("Edit recognized transcription");
        prompt_.field.set_placeholder(orbit_.voice.pending_transcription.empty()
                                          ? "Enter corrected text before sending"
                                          : orbit_.voice.pending_transcription);
    } else if (target == PromptTarget::remote_host) {
        prompt_.set_title("Android Remote Host / IPv4");
        prompt_.field.set_placeholder(orbit_.remote_host.empty()
                                          ? "e.g. 192.168.1.50 (host or IPv4 only)"
                                          : orbit_.remote_host);
    } else if (target == PromptTarget::remote_port) {
        prompt_.set_title("Android Remote Port");
        prompt_.field.set_placeholder(std::to_string(orbit_.remote_port > 0 ? orbit_.remote_port : 8080));
    } else if (target == PromptTarget::remote_api_key) {
        prompt_.set_title("Remote Host Bearer API Key");
        prompt_.field.set_placeholder("Enter Bearer API key (saved to 0600 token file)");
    } else {
        prompt_.set_title("Message ORBIT");
        const bool is_remote = (orbit_.active_provider_mode == orbit::ProviderTargetMode::RemoteLanHost);
        const char * ph = is_remote
                              ? (orbit_.remote_endpoint_state == orbit::EndpointState::Connected
                                     ? "Ask ORBIT (Android Remote Host)"
                                     : "Ask ORBIT (Remote Host disconnected - no fallback)")
                              : (orbit_.server_serving
                                     ? "Ask ORBIT (streams from local model)"
                                     : "Ask ORBIT (offline fallback active)");
        prompt_.field.set_placeholder(ph);
    }
    prompt_.open(feedback);
}

void Dashboard::submit_prompt_text(const std::string & text) {
    keyboard_host_.cancel();
    if (prompt_target_ == PromptTarget::memory) {
        const bool is_game = (mem_.section == (int) orbit_ui::MemorySection::Personal &&
                              mem_.personal_tab == (int) orbit_ui::PersonalSubTab::Game &&
                              !orbit_.active_game_id.empty());
        request_ = { Request::orbit_remember, text, is_game ? 1 : 0, -1, is_game ? orbit_.active_game_id : "" };
    } else if (prompt_target_ == PromptTarget::memory_edit) {
        request_ = { Request::orbit_mem_edit, text, (int) mem_edit_scope_, -1,
                     mem_edit_id_ + "|" + mem_edit_game_id_ };
        mem_.detail_open = false;
    } else if (prompt_target_ == PromptTarget::memory_search) {
        mem_.search_query = text;
        mem_.search_active = !text.empty();
        mem_.reset_pagination();
        mem_.in_list = true;
        request_ = { Request::orbit_mem_search, text, mem_.summary_filter_idx, -1,
                     orbit_ui::summary_category_filter_key(mem_.summary_filter_idx) };
    } else if (prompt_target_ == PromptTarget::voice_review) {
        request_ = { Request::orbit_voice_edit, text };
    } else if (prompt_target_ == PromptTarget::remote_host) {
        request_ = { Request::orbit_remote_host, text };
    } else if (prompt_target_ == PromptTarget::remote_port) {
        request_ = { Request::orbit_remote_port, text };
    } else if (prompt_target_ == PromptTarget::remote_api_key) {
        request_ = { Request::orbit_remote_api_key_set, text };
    } else {
        request_ = { Request::orbit_ask, text };
        chat_scroll_ = 0;
        if (page_ == kHomePage) {
            go_to(kChatPage, nullptr);
        }
    }
    prompt_target_ = PromptTarget::none;
}

void Dashboard::set_logs(std::vector<std::string> app, std::vector<std::string> llama) {
    app_log_ = std::move(app);
    llama_log_ = std::move(llama);
    refilter_logs();
}

void Dashboard::refilter_logs() {
    const auto keep = [&](const std::string & line) { return !log_errors_ || log_level(line) > 0; };
    app_view_.clear();
    llama_view_.clear();
    std::copy_if(app_log_.begin(), app_log_.end(), std::back_inserter(app_view_), keep);
    std::copy_if(llama_log_.begin(), llama_log_.end(), std::back_inserter(llama_view_), keep);
    log_scroll_ = std::min(log_scroll_, std::max(0, (int) log_view().size() - kLogLines));
}

// ---- input ------------------------------------------------------------------------

void Dashboard::update(const hui::InputFrame & raw, float dt, ui::Feedback & feedback,
                       const TextInput & text, const PointerInput & pointer, const InputActivity & activity) {
    pointer_ = pointer;
    if (activity.pad_active) {
        input_mode_ = InputMode::controller;
    } else if (activity.usb_active) {
        input_mode_ = InputMode::keyboard_mouse;
    } else if (!activity.pad_connected && activity.usb_connected) {
        input_mode_ = InputMode::keyboard_mouse;
    }
    // Phase 2.6E: custom keyboard binding glyph styling removed.

    const hui::InputFrame none{};
    const bool dialog = exit_dialog_ || market_confirm_ || market_space_ || picker_ || report_dialog_ || storage_dialog_ ||
                        lib_.confirm_delete || lib_.confirm_import || lib_.confirm_update || mem_.confirm_delete;
    hui::InputFrame input = busy() ? none : raw;  // busy: the screen says so, buttons wait
    age_ += dt;
    clock_ += dt;
    page_age_ += dt;
    circle_back_.tick(age_ms());

    // The load's share moves on every frame, not once a second as it is measured.
    const float load = live_.state == ServerState::loading ? std::max(0.0f, live_.load_progress) : 0.0f;
    load_shown_ = load < load_shown_ ? load : load_shown_ + (load - load_shown_) * std::min(1.0f, dt * 2.5f);

    // Optional non-navigation event cues (gated behind Settings::sounds, OFF by default).
    const bool serving = live_.state == ServerState::ready || live_.state == ServerState::generating;
    if (serving && !was_serving_ && orbit_ui::SoundPolicy::allow_event_cue(settings_.sounds)) {
        feedback.play(Cue::notify);
    }
    was_serving_ = serving;
    std::vector<std::string> unfinished;
    for (const auto & d : market_.downloads) {
        if (d.state != DownloadState::done) {
            unfinished.push_back(d.file);
        } else if (std::find(unfinished_.begin(), unfinished_.end(), d.file) != unfinished_.end() &&
                   orbit_ui::SoundPolicy::allow_event_cue(settings_.sounds)) {
            feedback.play(Cue::complete);
        }
    }
    unfinished_ = std::move(unfinished);

    if (!busy()) {
        if (prompt_.is_open() && !text.empty()) {
            update_prompt_text(text, feedback);
        }
        handle_pointer(pointer, &input, feedback);
    }

    // L1/R1 walk the 4 primary tabs when no modal/keyboard owns input.
    const int step = input.is_pressed(Action::page_next) ? 1 : input.is_pressed(Action::page_prev) ? -1 : 0;
    const bool circle_pressed = input.is_pressed(Action::back);
    if (exit_dialog_) {
        if (input.is_pressed(Action::confirm)) {
            exit_dialog_ = false;
            circle_back_.clear_pending();
            request_ = { Request::exit_app, "" };
        } else if (circle_pressed) {
            exit_dialog_ = false;
            circle_back_.clear_pending();
        }
    } else if (storage_dialog_) {
        update_storage_dialog(input, feedback);
    } else if (prompt_.is_open()) {
        // Keyboard owns input (Circle cancels prompt, never navigates/exits app).
        if (prompt_.handle(input, feedback) == ui::Event::activated) {
            submit_prompt_text(prompt_.text());
        } else if (!prompt_.is_open()) {
            prompt_target_ = PromptTarget::none;
            keyboard_host_.cancel();
        }
    } else if (circle_pressed && !has_nested_context() && handle_circle_action(feedback)) {
        // Handled by CircleBackController (armed double-press, returned Home, or opened exit dialog).
    } else if (step != 0 && !dialog) {
        if (input_mode_ == InputMode::keyboard_mouse) {
            go_to((page_ + step + kPages) % kPages, &feedback);
        } else {
            const int next = page_ + step;
            if (next >= 0 && next < kPages) {
                go_to(next, &feedback);
            }
        }
    } else {
        if (input.nav != Direction::none || input.is_pressed(Action::confirm) ||
            input.is_pressed(Action::west) || input.is_pressed(Action::north)) {
            circle_back_.clear_pending();
        }
        if (page_ == kHomePage) {
        update_home(input, feedback);
    } else if (page_ == kChatPage) {
        if (chat_view_ == orbit_ui::ChatSubView::Memory) {
            if (!mem_.confirm_delete && !mem_.detail_open && !mem_.search_active && !mem_.in_list &&
                input.is_pressed(Action::back)) {
                chat_view_ = orbit_ui::ChatSubView::Conversation;
                circle_back_.clear_pending();
            } else {
                update_memory(input, feedback);
            }
        } else {
            update_chat(input, feedback);
        }
    } else if (page_ == kModelsPage) {
        if (section_ == kGameLibrary && in_list_) {
            if (!lib_.confirm_delete && !lib_.confirm_import && !lib_.confirm_update && !lib_.detail_open &&
                !lib_.in_list && (input.is_pressed(Action::back) || input.nav == Direction::left)) {
                in_list_ = false;
                circle_back_.clear_pending();
            } else {
                update_library(input, feedback);
            }
        } else {
            update_models(input, feedback);
        }
    } else if (page_ == kSettingsPage) {
        if (settings_view_ == orbit_ui::SettingsSubView::Diagnostics) {
            if (input.is_pressed(Action::back)) {
                settings_view_ = orbit_ui::SettingsSubView::None;
                circle_back_.clear_pending();
            } else {
                update_logs(input, feedback);
            }
        } else if (settings_view_ == orbit_ui::SettingsSubView::ConsoleMonitor) {
            if (input.is_pressed(Action::back)) {
                settings_view_ = orbit_ui::SettingsSubView::None;
                circle_back_.clear_pending();
            } else {
                const int to = input.is_pressed(Action::jump_next) ? 1 : input.is_pressed(Action::jump_prev) ? 0 : -1;
                if (to >= 0) {
                    console_hour_ = (to == 1);
                }
            }
        } else if (settings_view_ == orbit_ui::SettingsSubView::ApiReference) {
            if (input.is_pressed(Action::back)) {
                settings_view_ = orbit_ui::SettingsSubView::None;
                circle_back_.clear_pending();
            }
        } else {
            update_settings(input, feedback);
        }
        }
    }
    if (prompt_.is_open()) {
        prompt_.field.set_helper(
            input_mode_ == InputMode::keyboard_mouse
                ? "Type on your USB keyboard  \xC2\xB7  Enter to send  \xC2\xB7  Esc to cancel"
                : "");
    }
    prompt_.update(dt);

    // Highlight position for Models, Memory (under Chat), and Settings rails/lists.
    float target = kListY;
    if (page_ == kModelsPage) {
        if (section_ == kGameLibrary && in_list_) {
            if (lib_.in_list && !lib_.detail_open) {
                const int count = lib_.section == 0 ? (int) orbit_.library_games.size() : (int) orbit_.inbox_packs.size();
                const int cursor = lib_.section == 0 ? lib_.game_cursor : lib_.inbox_cursor;
                const int first = orbit_ui::LibraryCursorState::first_visible(cursor, count, kVisibleRows);
                target = kListY + (lib_.section == 1 ? 64.0f : 0.0f) + (float) std::max(0, cursor - first) * kRowPitch;
            } else if (lib_.detail_open) {
                target = kListY + 356.0f + (float) lib_detail_action_ * 64.0f;
            } else {
                target = kListY + (float) lib_.section * kRailPitch;
            }
        } else {
            int row = section_;
            if (in_list_) {
                const int cursor = section_ == kLocal ? local_cursor_ : section_ == kSuggested ? suggested_cursor_
                                 : section_ == kDownloads ? dl_cursor_ : market_files_ ? market_file_ : market_repo_;
                const int count = section_ == kLocal ? (int) live_.models.size() : section_ == kSuggested ? kSuggestionCount
                                : section_ == kDownloads ? (int) market_.downloads.size()
                                : market_files_ && market_.open >= 0 && market_.open < (int) market_.repos.size()
                                    ? (int) market_.repos[(size_t) market_.open].files.size() : (int) market_.repos.size();
                row = cursor - first_visible(cursor, count);
                target = kListY + (section_ == kSearch ? 72.0f : 0.0f) + (float) row * kRowPitch;
            } else {
                target = kListY + (float) row * kRailPitch;
            }
        }
    } else if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Memory) {
        if (!mem_.in_list) {
            target = kListY + (float) mem_.section * kRailPitch;
        } else if (mem_.section == (int) orbit_ui::MemorySection::Overview) {
            target = kListY + 340.0f;
        } else if (mem_.detail_open) {
            target = kListY + 370.0f + (float) mem_detail_action_ * 64.0f;
        } else {
            const int count = current_memory_item_count();
            const int first = orbit_ui::MemoryUiCursorState::first_visible(mem_.cursor, count, kVisibleRows);
            const float header_off = (mem_.section == (int) orbit_ui::MemorySection::Personal ||
                                      mem_.section == (int) orbit_ui::MemorySection::Episodic)
                                         ? 64.0f
                                         : 0.0f;
            target = kListY + header_off + (float) std::max(0, mem_.cursor - first) * kRowPitch;
        }
    } else if (page_ == kSettingsPage) {
        const int ccount = kCategories[setting_category_].count;
        const int first = first_visible(setting_row_, ccount);
        target = in_rows_ ? kListY + (float) std::max(0, setting_row_ - first) * kRowPitch
                          : kListY + (float) setting_category_ * kRailPitch;
    }
    if (age_ <= dt) {
        rows_y_.snap(target);
    }
    rows_y_.target = target;
    rows_y_.update(dt, 22.0f);
    dock_x_.target = (float) page_;
    dock_x_.update(dt, 18.0f);
}

void Dashboard::update_home(const hui::InputFrame & input, ui::Feedback & feedback) {
    if (input.nav == Direction::left || input.nav == Direction::right ||
        input.nav == Direction::up || input.nav == Direction::down) {
        int col = home_tile_ % 2;
        int row = home_tile_ / 2;
        if (input.nav == Direction::left) col = std::max(0, col - 1);
        else if (input.nav == Direction::right) col = std::min(1, col + 1);
        else if (input.nav == Direction::up) row = std::max(0, row - 1);
        else if (input.nav == Direction::down) row = std::min(1, row + 1);
        home_tile_ = row * 2 + col;
        circle_back_.clear_pending();
    }
    if (input.is_pressed(Action::confirm)) {
        circle_back_.clear_pending();
        switch (kHomeTiles[home_tile_].dest) {
            case HomeDest::chat:    go_to(kChatPage, &feedback); break;
            case HomeDest::models:  open_library(); break;
            case HomeDest::memory:  open_memory_view(); break;
            case HomeDest::library: open_game_library(); break;
        }
    } else if (input.is_pressed(Action::north)) {
        open_prompt(PromptTarget::chat, feedback);
    } else if (input.is_pressed(Action::west)) {
        // Quick toggle observation start/stop from Home.
        if (orbit_.observation_state == orbit::ObservationState::Observing ||
            orbit_.observation_state == orbit::ObservationState::Processing) {
            request_ = { Request::orbit_obs_stop, "" };
        } else {
            request_ = { Request::orbit_obs_start, "" };
        }
    }
}

void Dashboard::update_chat(const hui::InputFrame & input, ui::Feedback & feedback) {
    const auto vs = orbit_.voice.state;
    // Active/review voice states consume Circle locally so Back cancels/discards
    // voice instead of navigating Home or exiting ORBIT.
    if (vs == orbit::voice::VoiceUiState::ReviewTranscription) {
        if (input.is_pressed(Action::back)) {
            request_ = { Request::orbit_voice_discard, "" };
        } else if (input.is_pressed(Action::confirm)) {
            request_ = { Request::orbit_voice_submit, "" };
            chat_scroll_ = 0;
        } else if (input.is_pressed(Action::west)) {
            open_prompt(PromptTarget::voice_review, feedback);
        } else if (input.is_pressed(Action::jump_prev)) {
            request_ = { Request::orbit_voice_tts_toggle, "" };
        }
        return;
    }
    if (vs == orbit::voice::VoiceUiState::Listening) {
        if (input.is_pressed(Action::back)) {
            request_ = { Request::orbit_voice_cancel, "" };
        } else if (input.is_pressed(Action::jump_next) || input.is_pressed(Action::confirm)) {
            request_ = { Request::orbit_voice_ptt_release, "" };
        }
        return;
    }
    if (vs == orbit::voice::VoiceUiState::Processing) {
        if (input.is_pressed(Action::back)) {
            request_ = { Request::orbit_voice_cancel, "" };
        }
        return;
    }
    if (vs == orbit::voice::VoiceUiState::Speaking) {
        if (input.is_pressed(Action::back)) {
            request_ = { Request::orbit_voice_tts_stop, "" };
        } else if (input.is_pressed(Action::jump_prev)) {
            request_ = { Request::orbit_voice_tts_toggle, "" };
        }
        return;
    }

    if (input.nav == Direction::up) {
        const int max_scroll = std::max(0, (int) orbit_.visible_messages.size() * 4);
        chat_scroll_ = std::min(max_scroll, chat_scroll_ + 2);
    } else if (input.nav == Direction::down) {
        chat_scroll_ = std::max(0, chat_scroll_ - 2);
    }
    if (input.is_pressed(Action::jump_next)) {
        // Explicit Push-to-Talk trigger (edge-based; InputFrame exposes is_pressed only).
        request_ = { Request::orbit_voice_ptt_start, "" };
    } else if (input.is_pressed(Action::jump_prev)) {
        request_ = { Request::orbit_voice_tts_toggle, "" };
    } else if (input.is_pressed(Action::confirm)) {
        if (orbit_.initialized && !orbit_.busy) {
            open_prompt(PromptTarget::chat, feedback);
        }
    } else if (input.is_pressed(Action::north)) {
        // Open Memory secondary screen directly from Chat.
        open_memory_view();
    } else if (input.is_pressed(Action::west)) {
        if (orbit_.initialized && !orbit_.busy) {
            request_ = { Request::orbit_ask, kOrbitQuickPrompts[demo_++ % kOrbitQuickCount] };
            chat_scroll_ = 0;
        }
    }
}

void Dashboard::update_library(const hui::InputFrame & input, ui::Feedback & feedback) {
    (void) feedback;
    const int game_count = (int) orbit_.library_games.size();
    const int inbox_count = (int) orbit_.inbox_packs.size();
    lib_.clamp(game_count, inbox_count);

    const bool import_active = orbit_.knowledge_import.phase == orbit::ps5::KnowledgeImportUiPhase::Importing ||
                               orbit_.knowledge_import.phase == orbit::ps5::KnowledgeImportUiPhase::Validating ||
                               orbit_.knowledge_import.phase == orbit::ps5::KnowledgeImportUiPhase::Cancelling;

    // Explicit delete confirmation modal.
    if (lib_.confirm_delete) {
        if (input.is_pressed(Action::confirm) && game_count > 0) {
            const auto & g = orbit_.library_games[(size_t) lib_.game_cursor];
            request_ = { Request::orbit_lib_remove, g.game_id, 1, -1 };
            lib_.confirm_delete = false;
            lib_.detail_open = false;
        } else if (input.is_pressed(Action::back)) {
            lib_.confirm_delete = false;
        }
        return;
    }

    // Explicit import / update confirmation modal.
    if (lib_.confirm_import || lib_.confirm_update) {
        if (input.is_pressed(Action::confirm) && inbox_count > 0) {
            const auto & p = orbit_.inbox_packs[(size_t) lib_.inbox_cursor];
            const int allow_update = lib_.confirm_update ? 1 : 0;
            request_ = { Request::orbit_lib_import, p.filename, allow_update, -1 };
            lib_.confirm_import = false;
            lib_.confirm_update = false;
        } else if (input.is_pressed(Action::back)) {
            lib_.confirm_import = false;
            lib_.confirm_update = false;
        }
        return;
    }

    // Cancel active import with Triangle when in Inbox.
    if (import_active && lib_.section == 1 && input.is_pressed(Action::north)) {
        request_ = { Request::orbit_lib_cancel_import, "" };
        return;
    }

    // Per-game details view.
    if (lib_.detail_open) {
        if (input.is_pressed(Action::back)) {
            lib_.detail_open = false;
            return;
        }
        if (input.nav == Direction::up || input.nav == Direction::down) {
            const int next = std::clamp(lib_detail_action_ + (input.nav == Direction::down ? 1 : -1), 0, 3);
            if (next != lib_detail_action_) {
                lib_detail_action_ = next;
            }
        }
        if (input.is_pressed(Action::confirm) && game_count > 0) {
            const auto & g = orbit_.library_games[(size_t) lib_.game_cursor];
            if (lib_detail_action_ == 0) {
                if (g.is_active) {
                    request_ = { Request::orbit_lib_clear_active, "" };
                } else {
                    request_ = { Request::orbit_lib_activate, g.game_id };
                }
            } else if (lib_detail_action_ == 1) {
                request_ = { Request::orbit_lib_rebuild_index, g.game_id };
            } else if (lib_detail_action_ == 2) {
                request_ = { Request::orbit_lib_inspect, g.game_id };
            } else {
                lib_.confirm_delete = true;
            }
        }
        return;
    }

    // Refresh library / inbox with Square.
    if (input.is_pressed(Action::west)) {
        request_ = { Request::orbit_lib_refresh, "" };
        return;
    }

    // Section rail focus (0 = Games, 1 = Inbox).
    if (!lib_.in_list) {
        if (input.nav == Direction::up || input.nav == Direction::down) {
            if (input.nav == Direction::up) lib_.move_up(game_count, inbox_count);
            else lib_.move_down(game_count, inbox_count);
        } else if (input.nav == Direction::right || input.is_pressed(Action::confirm)) {
            lib_.in_list = true;
        }
        return;
    }

    if (input.is_pressed(Action::back) || input.nav == Direction::left) {
        lib_.go_back();
        return;
    }

    if (input.nav == Direction::up || input.nav == Direction::down) {
        if (input.nav == Direction::up) lib_.move_up(game_count, inbox_count);
        else lib_.move_down(game_count, inbox_count);
        return;
    }

    if (lib_.section == 0) {
        if (game_count <= 0) return;
        const auto & g = orbit_.library_games[(size_t) lib_.game_cursor];
        if (input.is_pressed(Action::confirm)) {
            lib_.detail_open = true;
            lib_detail_action_ = 0;
            request_ = { Request::orbit_lib_inspect, g.game_id };
        } else if (input.is_pressed(Action::north)) {
            if (g.is_active) {
                request_ = { Request::orbit_lib_clear_active, "" };
            } else {
                request_ = { Request::orbit_lib_activate, g.game_id };
            }
        }
    } else {
        if (inbox_count <= 0) return;
        const auto & p = orbit_.inbox_packs[(size_t) lib_.inbox_cursor];
        if (input.is_pressed(Action::confirm)) {
            if (import_active) {
                return;
            }
            const auto & v = orbit_.inbox_validation;
            if (v.has_result && v.filename == p.filename) {
                if (v.status == orbit::ps5::InboxPackStatus::Valid) {
                    lib_.confirm_import = true;
                    return;
                }
                if (v.status == orbit::ps5::InboxPackStatus::UpdateAvailable) {
                    lib_.confirm_update = true;
                    return;
                }
                if (v.status == orbit::ps5::InboxPackStatus::DuplicatePack) {
                    return;
                }
            }
            request_ = { Request::orbit_lib_validate, p.filename };
        }
    }
}

void Dashboard::request_memory_refresh() {
    const int offset = (int) mem_.page_offset;
    const int tab = mem_.section == (int) orbit_ui::MemorySection::Personal ? mem_.personal_tab
                  : mem_.section == (int) orbit_ui::MemorySection::Episodic ? mem_.episodic_tab
                                                                            : 0;
    request_ = { Request::orbit_mem_refresh,
                 orbit_ui::summary_category_filter_key(mem_.summary_filter_idx),
                 mem_.section, tab, std::to_string(offset) };
}

int Dashboard::current_memory_item_count() const {
    if (mem_.search_active) return (int) mem_search_result_.hits.size();
    if (mem_.section == (int) orbit_ui::MemorySection::Personal) return (int) mem_personal_page_.items.size();
    if (mem_.section == (int) orbit_ui::MemorySection::Episodic) {
        return mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries
                   ? (int) mem_summaries_page_.items.size()
                   : (int) mem_episodic_page_.items.size();
    }
    return 0;
}

std::size_t Dashboard::current_memory_total_count() const {
    if (mem_.search_active) return mem_search_result_.hits.size();
    if (mem_.section == (int) orbit_ui::MemorySection::Personal) return mem_personal_page_.total_count;
    if (mem_.section == (int) orbit_ui::MemorySection::Episodic) {
        return mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries
                   ? mem_summaries_page_.total_count
                   : mem_episodic_page_.total_count;
    }
    return 0;
}

void Dashboard::update_memory(const hui::InputFrame & input, ui::Feedback & feedback) {
    if (mem_.op_in_progress) {
        if (input.is_pressed(Action::confirm) || input.is_pressed(Action::west) ||
            input.is_pressed(Action::north)) {
        }
        return;
    }

    const int count = current_memory_item_count();
    const std::size_t total = current_memory_total_count();
    mem_.clamp(count, total);

    // Confirmation modal strictly validates bound record identity before deleting.
    if (mem_.confirm_delete) {
        if (input.is_pressed(Action::back)) {
            mem_.clear_confirm();
            return;
        }
        if (input.is_pressed(Action::confirm)) {
            switch (mem_.confirm_kind) {
                case orbit_ui::MemoryDeleteTargetKind::GeneralRecord:
                case orbit_ui::MemoryDeleteTargetKind::GameRecord:
                    request_ = { Request::orbit_mem_delete_record, mem_.confirm_target_id,
                                 (int) mem_.confirm_scope, 1, mem_.confirm_game_id };
                    break;
                case orbit_ui::MemoryDeleteTargetKind::EpisodicSummary:
                    request_ = { Request::orbit_mem_delete_summary, mem_.confirm_target_id, 1, -1,
                                 mem_.confirm_conversation_id };
                    break;
                case orbit_ui::MemoryDeleteTargetKind::EpisodicMessage:
                    request_ = { Request::orbit_mem_delete_message, mem_.confirm_target_id, 1, -1,
                                 mem_.confirm_conversation_id };
                    break;
                case orbit_ui::MemoryDeleteTargetKind::ConversationUnsupported:
                    request_ = { Request::orbit_mem_delete_conversation_unavailable,
                                 mem_.confirm_conversation_id, 0, -1, "" };
                    break;
                default:
                    break;
            }
            mem_.clear_confirm();
            mem_.detail_open = false;
        }
        return;
    }

    // Detail inspector modal inside right panel.
    if (mem_.detail_open) {
        if (input.is_pressed(Action::back)) {
            mem_.detail_open = false;
            return;
        }
        const int max_act =
            mem_.section == (int) orbit_ui::MemorySection::Personal ? 3
            : (mem_.section == (int) orbit_ui::MemorySection::Episodic &&
               mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries)
                  ? 2
                  : 1;
        if (input.nav == Direction::up || input.nav == Direction::down) {
            const int next = std::clamp(mem_detail_action_ + (input.nav == Direction::down ? 1 : -1), 0, max_act);
            if (next != mem_detail_action_) {
                mem_detail_action_ = next;
            }
            return;
        }
        if (input.is_pressed(Action::confirm)) {
            if (mem_.section == (int) orbit_ui::MemorySection::Personal &&
                mem_.cursor < (int) mem_personal_page_.items.size()) {
                const auto & r = mem_personal_page_.items[(size_t) mem_.cursor];
                if (mem_detail_action_ == 0) {
                    mem_edit_id_ = r.id;
                    mem_edit_scope_ = r.scope;
                    mem_edit_game_id_ = r.game_id;
                    open_prompt(PromptTarget::memory_edit, feedback);
                } else if (mem_detail_action_ == 1) {
                    request_ = { Request::orbit_mem_pin, r.id, (int) r.scope, r.pinned ? 0 : 1, r.game_id };
                } else if (mem_detail_action_ == 2) {
                    open_prompt(PromptTarget::memory, feedback);
                } else {
                    const auto kind = r.scope == orbit::MemoryScope::Game
                                          ? orbit_ui::MemoryDeleteTargetKind::GameRecord
                                          : orbit_ui::MemoryDeleteTargetKind::GeneralRecord;
                    mem_.begin_confirm(kind, r.id, r.scope, r.game_id, r.conversation_id,
                                       orbit_ui::single_line_preview(r.text, 72));
                }
            } else if (mem_.section == (int) orbit_ui::MemorySection::Episodic &&
                       mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries &&
                       mem_.cursor < (int) mem_summaries_page_.items.size()) {
                const auto & s = mem_summaries_page_.items[(size_t) mem_.cursor];
                if (mem_detail_action_ == 0) {
                    mem_.begin_confirm(orbit_ui::MemoryDeleteTargetKind::EpisodicSummary, s.id,
                                       orbit::MemoryScope::Episodic, s.game_id, s.conversation_id,
                                       orbit_ui::single_line_preview(s.text, 72));
                } else if (mem_detail_action_ == 1) {
                    if (mem_.cycle_summary_filter(1)) request_memory_refresh();
                    mem_.detail_open = false;
                } else {
                    mem_.begin_confirm(orbit_ui::MemoryDeleteTargetKind::ConversationUnsupported, "",
                                       orbit::MemoryScope::Episodic, "", s.conversation_id,
                                       "Conversation: " + s.conversation_id);
                }
            } else if (mem_.section == (int) orbit_ui::MemorySection::Episodic &&
                       mem_.cursor < (int) mem_episodic_page_.items.size()) {
                const auto & m = mem_episodic_page_.items[(size_t) mem_.cursor];
                if (mem_detail_action_ == 0) {
                    mem_.begin_confirm(orbit_ui::MemoryDeleteTargetKind::EpisodicMessage, m.message_id,
                                       orbit::MemoryScope::Episodic, m.game_id, m.conversation_id,
                                       orbit_ui::single_line_preview(m.content, 72));
                } else {
                    mem_.begin_confirm(orbit_ui::MemoryDeleteTargetKind::ConversationUnsupported, "",
                                       orbit::MemoryScope::Episodic, "", m.conversation_id,
                                       "Conversation: " + m.conversation_id);
                }
            }
        }
        return;
    }

    // Left section rail (Overview, Personal, Episodic, Diagnostics).
    if (!mem_.in_list) {
        if (input.nav == Direction::up || input.nav == Direction::down) {
            const int prev = mem_.section;
            if (input.nav == Direction::up) mem_.move_up(0);
            else mem_.move_down(0);
            if (mem_.section != prev) {
                mem_.search_active = false;
                mem_.search_query.clear();
                request_memory_refresh();
            }
        } else if (input.nav == Direction::right || input.is_pressed(Action::confirm)) {
            mem_.in_list = true;
            request_memory_refresh();
        } else if (input.is_pressed(Action::west)) {
            if (orbit_.initialized) open_prompt(PromptTarget::memory, feedback);
        } else if (input.is_pressed(Action::north)) {
            if (orbit_.initialized) open_prompt(PromptTarget::memory_search, feedback);
        }
        return;
    }

    // L2/R2 switch sub-tabs (Personal: General/Game, Episodic: Active/Archive/Summaries)
    // without interfering with global L1/R1 dock page switching.
    if (input.is_pressed(Action::jump_prev) || input.is_pressed(Action::jump_next)) {
        const int delta = input.is_pressed(Action::jump_next) ? 1 : -1;
        if (mem_.search_active) {
            mem_.search_active = false;
            mem_.search_query.clear();
        }
        if (mem_.cycle_subtab(delta)) {
            request_memory_refresh();
        }
        return;
    }

    // Circle unwinds search -> rail.
    if (input.is_pressed(Action::back)) {
        const bool was_search = mem_.search_active;
        if (mem_.go_back()) {
            if (was_search) request_memory_refresh();
        }
        return;
    }

    // Overview actions (Consolidate now, Refresh).
    if (mem_.section == (int) orbit_ui::MemorySection::Overview) {
        if (input.nav == Direction::left) {
            mem_.in_list = false;
        } else if (input.nav == Direction::up || input.nav == Direction::down) {
            mem_overview_action_ = (mem_overview_action_ == 0) ? 1 : 0;
        } else if (input.is_pressed(Action::confirm)) {
            if (mem_overview_action_ == 0) {
                request_ = { Request::orbit_mem_consolidate, "" };
            } else {
                request_memory_refresh();
            }
        } else if (input.is_pressed(Action::west)) {
            request_memory_refresh();
        } else if (input.is_pressed(Action::north)) {
            open_prompt(PromptTarget::memory_search, feedback);
        }
        return;
    }

    // Diagnostics pane (read-only + Refresh).
    if (mem_.section == (int) orbit_ui::MemorySection::Diagnostics) {
        if (input.nav == Direction::left) {
            mem_.in_list = false;
        } else if (input.is_pressed(Action::west) || input.is_pressed(Action::confirm)) {
            request_memory_refresh();
        }
        return;
    }

    // Personal / Episodic / Search list navigation and bounded pagination.
    if (input.nav == Direction::up || input.nav == Direction::down) {
        if (input.nav == Direction::up) mem_.move_up(count);
        else mem_.move_down(count);
        return;
    }
    if (input.nav == Direction::left) {
        if (mem_.prev_page()) {
            request_memory_refresh();
        } else {
            mem_.in_list = false;
        }
        return;
    }
    if (input.nav == Direction::right) {
        if (!mem_.search_active && mem_.next_page(total)) {
            request_memory_refresh();
        }
        return;
    }

    if (mem_.search_active) {
        if (input.is_pressed(Action::north)) {
            open_prompt(PromptTarget::memory_search, feedback);
        } else if (input.is_pressed(Action::west)) {
            mem_.search_active = false;
            mem_.search_query.clear();
            request_memory_refresh();
        }
        return;
    }

    if (mem_.section == (int) orbit_ui::MemorySection::Personal) {
        if (input.is_pressed(Action::confirm) && count > 0) {
            mem_.detail_open = true;
            mem_detail_action_ = 0;
        } else if (input.is_pressed(Action::north) && count > 0) {
            const auto & r = mem_personal_page_.items[(size_t) mem_.cursor];
            request_ = { Request::orbit_mem_pin, r.id, (int) r.scope, r.pinned ? 0 : 1, r.game_id };
        } else if (input.is_pressed(Action::west)) {
            if (count > 0) {
                const auto & r = mem_personal_page_.items[(size_t) mem_.cursor];
                const auto kind = r.scope == orbit::MemoryScope::Game
                                      ? orbit_ui::MemoryDeleteTargetKind::GameRecord
                                      : orbit_ui::MemoryDeleteTargetKind::GeneralRecord;
                mem_.begin_confirm(kind, r.id, r.scope, r.game_id, r.conversation_id,
                                   orbit_ui::single_line_preview(r.text, 72));
            } else {
                open_prompt(PromptTarget::memory, feedback);
            }
        }
    } else if (mem_.section == (int) orbit_ui::MemorySection::Episodic) {
        if (input.is_pressed(Action::north) &&
            mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries) {
            if (mem_.cycle_summary_filter(1)) {
                request_memory_refresh();
            }
        } else if (input.is_pressed(Action::north)) {
            open_prompt(PromptTarget::memory_search, feedback);
        } else if (input.is_pressed(Action::confirm) && count > 0) {
            mem_.detail_open = true;
            mem_detail_action_ = 0;
        } else if (input.is_pressed(Action::west) && count > 0) {
            if (mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries) {
                const auto & s = mem_summaries_page_.items[(size_t) mem_.cursor];
                mem_.begin_confirm(orbit_ui::MemoryDeleteTargetKind::EpisodicSummary, s.id,
                                   orbit::MemoryScope::Episodic, s.game_id, s.conversation_id,
                                   orbit_ui::single_line_preview(s.text, 72));
            } else {
                const auto & m = mem_episodic_page_.items[(size_t) mem_.cursor];
                mem_.begin_confirm(orbit_ui::MemoryDeleteTargetKind::EpisodicMessage, m.message_id,
                                   orbit::MemoryScope::Episodic, m.game_id, m.conversation_id,
                                   orbit_ui::single_line_preview(m.content, 72));
            }
        }
    }
}

void Dashboard::update_models(const hui::InputFrame & input, ui::Feedback & feedback) {
    if (market_confirm_ || market_space_) {
        update_market(input, feedback);
        return;
    }
    if (!in_list_) {
        if (input.nav == Direction::up || input.nav == Direction::down) {
            const int next = section_ + (input.nav == Direction::down ? 1 : -1);
            if (next >= 0 && next < kSections) {
                section_ = next;
                if (section_ == kSearch && !market_searched_) {
                    market_searched_ = true;
                    request_ = { Request::market_search, "" };
                } else if (section_ == kGameLibrary) {
                    request_ = { Request::orbit_lib_refresh, "" };
                }
            }
        }
        if (input.nav == Direction::right || input.is_pressed(Action::confirm)) {
            in_list_ = true;
            if (section_ == kGameLibrary) {
                lib_.in_list = false;
                request_ = { Request::orbit_lib_refresh, "" };
            }
        }
        return;
    }
    // Left from a list's top level, or Circle there, goes back to the sections.
    const bool top = !(section_ == kSearch && market_files_) && section_ != kGameLibrary;
    if (top && (input.nav == Direction::left || input.is_pressed(Action::back))) {
        in_list_ = false;
        dl_confirm_ = -1;
        return;
    }
    switch (section_) {
        case kLocal: update_local(input, feedback); break;
        case kSuggested: update_suggested(input, feedback); break;
        case kSearch: update_market(input, feedback); break;
        case kGameLibrary: update_library(input, feedback); break;
        default: update_downloads(input, feedback); break;
    }
}

namespace {

// Up and down through a list: true when the cursor moved.
bool walk(const hui::InputFrame & input, int & cursor, int count, ui::Feedback & feedback) {
    (void) feedback;
    if (input.nav != Direction::up && input.nav != Direction::down) {
        return false;
    }
    const int next = cursor + (input.nav == Direction::down ? 1 : -1);
    if (next >= 0 && next < count) {
        cursor = next;
        return true;
    }
    return false;
}

}  // namespace

void Dashboard::update_local(const hui::InputFrame & input, ui::Feedback & feedback) {
    const int rows = (int) live_.models.size();
    local_cursor_ = std::clamp(local_cursor_, 0, std::max(0, rows - 1));
    walk(input, local_cursor_, rows, feedback);
    if (input.is_pressed(Action::confirm) && rows > 0) {
        const ModelRow & m = live_.models[(size_t) local_cursor_];
        if (m.current) {
            request_ = { Request::unload, m.file };
        } else if (m.fits) {
            request_ = { Request::load, m.file };
        }
    }
}

void Dashboard::update_suggested(const hui::InputFrame & input, ui::Feedback & feedback) {
    walk(input, suggested_cursor_, kSuggestionCount, feedback);
    if (input.is_pressed(Action::confirm)) {
        const Suggestion & s = kSuggestions[suggested_cursor_];
        bool here = false;
        for (const auto & m : live_.models) {
            here = here || m.label + ".gguf" == local_name(s.model);
        }
        if (!here) {
            request_ = { Request::suggested_download, settings_.download_dir, suggested_cursor_ };
        }
    }
}

// After the space check: ask about a loaded model first, or start.
void Dashboard::start_download(ui::Feedback & feedback) {
    (void) feedback;
    if (!live_.model_label.empty() && live_.free_gib < 2.0) {
        market_confirm_ = true;  // a model holds the memory: ask first
    } else {
        request_ = { Request::market_download, market_dir_, market_.open, market_file_ };
    }
}

void Dashboard::update_market(const hui::InputFrame & input, ui::Feedback & feedback) {
    // The download does not fit where it would go.
    if (market_space_) {
        if (input.is_pressed(Action::confirm) && !market_dir_.empty()) {
            market_space_ = false;
            start_download(feedback);
        } else if (input.is_pressed(Action::back)) {
            market_space_ = false;
        }
        return;
    }
    // The question before a download while a model holds the memory.
    if (market_confirm_) {
        if (input.is_pressed(Action::north)) {
            request_ = { Request::market_download_unload, market_dir_, market_.open, market_file_ };
            market_confirm_ = false;
        } else if (input.is_pressed(Action::confirm)) {
            request_ = { Request::market_download, market_dir_, market_.open, market_file_ };
            market_confirm_ = false;
        } else if (input.is_pressed(Action::back)) {
            market_confirm_ = false;
        }
        return;
    }
    const int chip = input.is_pressed(Action::jump_next) ? 1 : input.is_pressed(Action::jump_prev) ? -1 : 0;
    if (chip != 0) {
        const int next = market_chip_ + chip;
        if (next >= 0 && next < kMarketChipCount) {
            market_chip_ = next;
            market_repo_ = 0;
            market_files_ = false;
            request_ = { Request::market_search, next == 0 ? std::string() : std::string(kMarketChips[next]) };
        }
        return;
    }
    const int repos = (int) market_.repos.size();
    const MarketRepo * open = market_.open >= 0 && market_.open < repos ? &market_.repos[(size_t) market_.open] : nullptr;
    const int files = open ? (int) open->files.size() : 0;
    int & cursor = market_files_ ? market_file_ : market_repo_;
    if (walk(input, cursor, market_files_ ? files : repos, feedback) && market_files_) {
        request_ = { Request::market_plan, "", market_.open, cursor };
    }
    if (input.is_pressed(Action::confirm)) {
        if (!market_files_ && cursor < repos) {
            request_ = { Request::market_open, "", cursor, -1 };
            market_files_ = true;
            market_file_ = 0;
        } else if (market_files_ && open && cursor < files) {
            const MarketFile & f = open->files[(size_t) cursor];
            const double need = (f.total_bytes ? f.total_bytes : f.bytes) / 1073741824.0 + 1.0;  // and 1 GiB spare, as Market::download wants
            const Drive * to = nullptr;
            const Drive * other = nullptr;  // the roomiest other drive it fits on
            for (const auto & d : live_.drives) {
                if (d.models == settings_.download_dir) {
                    to = &d;
                } else if (d.free >= need && (!other || d.free > other->free)) {
                    other = &d;
                }
            }
            market_dir_.clear();
            if (f.fits != 0) {
                if (!to || (to->total > 0 && to->free < need)) {  // unknown space (no exporter) does not block
                    market_space_ = true;
                    market_dir_ = other ? other->models : "";
                } else {
                    start_download(feedback);
                }
            }
        }
    }
    // Square: read this file's header now and say whether it fits.
    if (input.is_pressed(Action::west) && market_files_ && open && cursor < files) {
        const MarketFile & f = open->files[(size_t) cursor];
        if (f.fits == -1 || f.fits == -2) {
            request_ = { Request::market_plan, "", market_.open, cursor };
        }
    }
    if (input.is_pressed(Action::back) && market_files_) {
        market_files_ = false;
    }
    // The first file of a freshly opened repository gets planned too.
    if (request_.kind == Request::none && market_files_ && files > 0 && market_file_ == 0 && open->files[0].fits == -1 &&
        !open->files[0].checking && !market_.busy) {
        request_ = { Request::market_plan, "", market_.open, 0 };
    }
}

void Dashboard::update_downloads(const hui::InputFrame & input, ui::Feedback & feedback) {
    const int rows = (int) market_.downloads.size();
    dl_cursor_ = std::clamp(dl_cursor_, 0, std::max(0, rows - 1));
    if (walk(input, dl_cursor_, rows, feedback)) {
        dl_confirm_ = -1;
    }
    if (rows == 0) {
        return;
    }
    const Download & d = market_.downloads[(size_t) dl_cursor_];
    if (input.is_pressed(Action::confirm)) {
        if (d.state == DownloadState::running || d.state == DownloadState::retrying || d.state == DownloadState::queued) {
            request_ = { Request::download_pause, "", dl_cursor_ };
        } else if (d.state == DownloadState::paused || d.state == DownloadState::failed) {
            request_ = { Request::download_resume, "", dl_cursor_ };
        }
    }
    // Square: a finished one leaves the list; any other is cancelled and its
    // partial file deleted, after a second press.
    if (input.is_pressed(Action::west)) {
        if (d.state == DownloadState::done || dl_confirm_ == dl_cursor_) {
            request_ = { Request::download_remove, "", dl_cursor_ };
            dl_confirm_ = -1;
        } else {
            dl_confirm_ = dl_cursor_;
        }
    }
}

void Dashboard::update_settings(const hui::InputFrame & input, ui::Feedback & feedback) {
    if (picker_) {
        update_picker(input, feedback);
        return;
    }
    // What a debug report holds, before the first one.
    if (report_dialog_) {
        if (input.is_pressed(Action::confirm)) {
            report_dialog_ = false;
            request_ = { Request::debug_report, "" };
        } else if (input.is_pressed(Action::back)) {
            report_dialog_ = false;
        }
        return;
    }
    if (!in_rows_) {
        if (input.nav == Direction::up || input.nav == Direction::down) {
            const int next = setting_category_ + (input.nav == Direction::down ? 1 : -1);
            if (next >= 0 && next < kCategoryCount) {
                setting_category_ = next;
                setting_row_ = 0;
                log_scroll_ = 0;
            }
        }
        if (input.nav == Direction::right || input.is_pressed(Action::confirm)) {
            in_rows_ = true;
        }
        return;
    }
    if (input.is_pressed(Action::back) || input.nav == Direction::left) {
        in_rows_ = false;
        return;
    }
    const SettingCategory & c = kCategories[setting_category_];
    walk(input, setting_row_, c.count, feedback);
    const Setting id = c.rows[setting_row_].id;
    if (!input.is_pressed(Action::confirm)) {
        return;
    }
    if (is_info(id)) {
        return;
    }
    // Cross runs secondary screens, clears, flips switches, or opens choices.
    if (id == Setting::open_api) {
        settings_view_ = orbit_ui::SettingsSubView::ApiReference;
        circle_back_.clear_pending();
    } else if (id == Setting::open_console) {
        settings_view_ = orbit_ui::SettingsSubView::ConsoleMonitor;
        circle_back_.clear_pending();
    } else if (id == Setting::open_diagnostics) {
        settings_view_ = orbit_ui::SettingsSubView::Diagnostics;
        log_scroll_ = 0;
        circle_back_.clear_pending();
    } else if (id == Setting::obs_start) {
        request_ = { Request::orbit_obs_start, "" };
    } else if (id == Setting::obs_pause_resume) {
        if (orbit_.observation_state == orbit::ObservationState::Paused) {
            request_ = { Request::orbit_obs_resume, "" };
        } else if (orbit_.observation_state != orbit::ObservationState::Disabled) {
            request_ = { Request::orbit_obs_pause, "" };
        }
    } else if (id == Setting::obs_stop) {
        request_ = { Request::orbit_obs_stop, "" };
    } else if (id == Setting::remote_enabled) {
        request_ = { Request::orbit_remote_toggle, "" };
    } else if (id == Setting::remote_host) {
        open_prompt(PromptTarget::remote_host, feedback);
    } else if (id == Setting::remote_port) {
        open_prompt(PromptTarget::remote_port, feedback);
    } else if (id == Setting::remote_test_conn) {
        request_ = { Request::orbit_remote_test_conn, "" };
    } else if (id == Setting::remote_discover_models) {
        request_ = { Request::orbit_remote_discover_models, "" };
    } else if (id == Setting::clear_scratch) {
        request_ = { Request::clear_scratch, "" };
    } else if (id == Setting::storage) {
        if (!full_storage_) {
            storage_dialog_ = true;
            storage_howto_ = false;
        }
    } else if (id == Setting::debug_report) {
        if (!report_busy_) {
            if (!settings_.report_explained) {
                report_dialog_ = true;
            } else {
                request_ = { Request::debug_report, "" };
            }
        }
    } else if (is_toggle(id)) {
        bool & on = toggle_ref(settings_, id);
        on = !on;
        request_ = { Request::settings, "" };
    } else {
        const auto all = choices_of(settings_, id, live_.models, live_.drives, orbit_);
        picker_ = true;
        picker_cursor_ = 0;
        for (int i = 0; i < (int) all.size(); ++i) {
            picker_cursor_ = all[(size_t) i].current ? i : picker_cursor_;
        }
    }
}

void Dashboard::update_picker(const hui::InputFrame & input, ui::Feedback & feedback) {
    const Setting id = kCategories[setting_category_].rows[setting_row_].id;
    const auto all = choices_of(settings_, id, live_.models, live_.drives, orbit_);
    picker_cursor_ = std::clamp(picker_cursor_, 0, std::max(0, (int) all.size() - 1));
    walk(input, picker_cursor_, (int) all.size(), feedback);
    if (input.is_pressed(Action::confirm) && !all.empty()) {
        const Choice & picked = all[(size_t) picker_cursor_];
        if (id == Setting::orbit_tone) {
            request_ = { Request::orbit_tone, picked.orbit_tone };
        } else if (id == Setting::orbit_spoiler) {
            request_ = { Request::orbit_spoiler, "", picked.spoiler_level };
        } else if (id == Setting::obs_interval) {
            request_ = { Request::orbit_obs_interval, "", (int) picked.obs_interval_ms };
        } else if (id == Setting::orbit_provider_mode) {
            request_ = { Request::orbit_provider_mode, "", picked.provider_mode };
        } else if (id == Setting::remote_api_key) {
            picker_ = false;
            if (picked.remote_key_action == 1) {
                open_prompt(PromptTarget::remote_api_key, feedback);
            } else if (picked.remote_key_action == 2) {
                request_ = { Request::orbit_remote_api_key_clear, "" };
            }
            return;
        } else if (id == Setting::remote_model) {
            request_ = { Request::orbit_remote_model, picked.remote_model_id };
        } else {
            settings_ = picked.value;
            request_ = { Request::settings, "" };
        }
        picker_ = false;
    } else if (input.is_pressed(Action::back)) {
        picker_ = false;
    }
}

void Dashboard::update_logs(const hui::InputFrame & input, ui::Feedback & feedback) {
    (void) feedback;
    const int most = std::max(0, (int) log_view().size() - kLogLines);
    if (input.nav == Direction::up || input.nav == Direction::down) {
        log_scroll_ = std::clamp(log_scroll_ + (input.nav == Direction::up ? 3 : -3), 0, most);
    }
    if (input.is_pressed(Action::west)) {
        log_llama_ = !log_llama_;
        log_scroll_ = 0;
    }
    if (input.is_pressed(Action::north)) {
        log_errors_ = !log_errors_;
        refilter_logs();
        log_scroll_ = 0;
    }
    if (input.is_pressed(Action::confirm)) {
        log_scroll_ = 0;  // back to the newest
    }
}

// ---- drawing: the frame ---------------------------------------------------------------

void Dashboard::draw(DashboardFrame & frame) const {
    frame.backdrop.mode = gfx::BackdropMode::gradient;
    frame.backdrop.colors[0] = Color::rgb(0x0B101B);
    frame.backdrop.colors[1] = kBase;
    frame.backdrop.colors[2] = kBase;
    frame.backdrop.time = clock_;

    gfx::DrawList & scene = frame.scene;
    const float in = tween::cubic_out(tween::clamp01(page_age_ / 0.28f));
    scene.push_transform(1.0f, 960, 540, 0, 14.0f * (1.0f - in));
    scene.push_opacity(in);
    switch (page_) {
        case kHomePage: draw_home(scene); break;
        case kChatPage:
            if (chat_view_ == orbit_ui::ChatSubView::Memory) draw_memory(scene);
            else draw_chat(scene);
            break;
        case kModelsPage: draw_models(scene); break;
        default:
            if (settings_view_ == orbit_ui::SettingsSubView::ApiReference) draw_api(scene);
            else if (settings_view_ == orbit_ui::SettingsSubView::ConsoleMonitor) draw_console(scene);
            else draw_settings(scene);
            break;
    }
    scene.pop_opacity();
    scene.pop_transform();
    draw_status(scene);
    draw_dock(scene);
    draw_hints(scene);
    draw_dialogs(frame.overlay);
    if (picker_ && page_ == kSettingsPage) {
        draw_picker(frame.overlay);
    }
    if (prompt_.visible()) {
        ui::Canvas canvas{ frame.overlay, fonts_, 0, clock_ };
        prompt_.draw(canvas);
    }
    if (busy()) {
        draw_busy(frame.overlay);
    } else if (pointer_.visible) {
        draw_cursor(frame.overlay);
    }
}

void Dashboard::draw_status(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const float y = 72;
    const bool server_loading = live_.state == ServerState::loading;
    const bool server_failed = live_.state == ServerState::failed;
    const bool server_serving = live_.state == ServerState::ready || live_.state == ServerState::generating;
    const auto rv = orbit_ui::derive_runtime_status(server_loading, server_failed, server_serving,
                                                    !live_.model_label.empty(), live_.model_label, live_.phase, orbit_);
    const Color dot = severity_color(rv.severity);

    // Compact ORBIT ring emblem + wordmark + live state label.
    l.ring(kLeft + 11, y - 9, 10.5f, 2.2f, kCyan);
    l.circle(kLeft + 11, y - 9, 3.6f, dot);
    const float ow = put(l, f.semibold, "ORBIT", kLeft + 32, y, 28, kInk);
    const float tw = put(l, f.regular, rv.title, kLeft + 32 + ow + 22, y - 1, 20, dot);
    const auto vv = orbit_ui::derive_visual_status(orbit_);
    const Color vc = vv.is_error ? kRed : (vv.is_warning ? kAmber : (vv.is_active ? kCyan : kInk3));
    put(l, f.regular, vv.badge, kLeft + 32 + ow + 22 + tw + 28, y - 1, 18, vc);

    // Right to left: temperature, power, uptime, version.
    std::vector<std::string> items;
    if (live_.soc_temp > -100) {
        items.push_back(format("%.0f\xC2\xB0" "C", live_.soc_temp));
    }
    if (live_.soc_power_w > 0) {
        items.push_back(format("%.0f W", live_.soc_power_w));
    }
    if (live_.uptime_s > 0) {
        const double m = live_.uptime_s / 60.0;
        items.push_back(m < 60 ? format("Up %.0f min", std::floor(m)) : format("Up %.1f h", m / 60.0));
    }
    float x = kRight;
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        x -= put(l, f.regular, *it, x, y, 22, kInk2, gfx::Align::right) + 40;
    }
    put(l, f.regular, "v" ORBIT_VERSION, x, y, 22, kInk3, gfx::Align::right);
}

void Dashboard::draw_dock(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    l.line(kLeft, kDockY, kRight, kDockY, 1.5f, kHair);
    for (int i = 0; i < kPages; ++i) {
        const float cx = kLeft + 44 + kDockPitch * (float) i;
        const float lit = tween::clamp01(1.0f - std::fabs(dock_x_.value - (float) i));
        const Color c = gfx::mix(kInk3, kInk, lit);
        icon(l, i, cx, 1004, gfx::mix(kInk3, kCyan, lit * 0.85f));
        put(l, f.regular, kPageNames[i], cx, 1054, 19, c, gfx::Align::center);
    }
    const float mx = kLeft + 44 + kDockPitch * dock_x_.value;
    l.rounded_rect({ mx - 18, 1066, 36, 4 }, 2, kCyan);
}

std::vector<Dashboard::ActionHint> Dashboard::current_hints() const {
    if (exit_dialog_ || market_confirm_ || market_space_ || report_dialog_ || storage_dialog_ ||
        lib_.confirm_delete || lib_.confirm_import || lib_.confirm_update ||
        mem_.confirm_delete || prompt_.visible()) {
        return {};
    }
    std::vector<ActionHint> h;
    if (picker_ && page_ == kSettingsPage) {
        h = { { { ui::Button::circle, "Cancel" }, Action::back },
              { { ui::Button::cross, "Choose" }, Action::confirm } };
    } else if (page_ == kHomePage) {
        h = { { { ui::Button::l1, "Tabs", ui::Button::r1 }, Action::page_next },
              { { ui::Button::dpad, "Select" }, Action::count },
              { { ui::Button::square,
                  (orbit_.observation_state == orbit::ObservationState::Observing ||
                   orbit_.observation_state == orbit::ObservationState::Processing)
                      ? "Stop obs"
                      : "Start obs" },
                Action::west },
              { { ui::Button::triangle, "Ask ORBIT" }, Action::north },
              { { ui::Button::cross, "Open" }, Action::confirm } };
    } else if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Conversation) {
        const auto vs = orbit_.voice.state;
        if (vs == orbit::voice::VoiceUiState::ReviewTranscription) {
            h = { { { ui::Button::circle, "Discard" }, Action::back },
                  { { ui::Button::square, "Edit" }, Action::west },
                  { { ui::Button::cross, "Send" }, Action::confirm } };
        } else if (vs == orbit::voice::VoiceUiState::Listening) {
            h = { { { ui::Button::circle, "Cancel" }, Action::back },
                  { { ui::Button::r2, "Finish" }, Action::jump_next } };
        } else if (vs == orbit::voice::VoiceUiState::Processing) {
            h = { { { ui::Button::circle, "Cancel" }, Action::back } };
        } else if (vs == orbit::voice::VoiceUiState::Speaking) {
            h = { { { ui::Button::circle, "Stop speech" }, Action::back },
                  { { ui::Button::l2, "TTS Off" }, Action::jump_prev } };
        } else {
            h = { { { ui::Button::l1, "Tabs", ui::Button::r1 }, Action::page_next },
                  { { ui::Button::l2, orbit_.voice.voice_output_enabled ? "TTS Off" : "TTS On" }, Action::jump_prev },
                  { { ui::Button::r2, "PTT" }, Action::jump_next },
                  { { ui::Button::triangle, "Memory" }, Action::north },
                  { { ui::Button::square, "Quick ask" }, Action::west },
                  { { ui::Button::cross, "Message" }, Action::confirm } };
        }
    } else if (page_ == kModelsPage && section_ == kGameLibrary && in_list_) {
        const bool import_active = orbit_.knowledge_import.phase == orbit::ps5::KnowledgeImportUiPhase::Importing ||
                                   orbit_.knowledge_import.phase == orbit::ps5::KnowledgeImportUiPhase::Validating;
        if (lib_.detail_open) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::dpad, "Select" }, Action::count },
                  { { ui::Button::cross, "Run" }, Action::confirm } };
        } else if (!lib_.in_list) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::square, "Refresh" }, Action::west },
                  { { ui::Button::cross, "Open" }, Action::confirm } };
        } else if (lib_.section == 0) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::square, "Refresh" }, Action::west } };
            if (!orbit_.library_games.empty()) {
                const bool act = orbit_.library_games[(size_t) std::clamp(lib_.game_cursor, 0,
                                     (int) orbit_.library_games.size() - 1)].is_active;
                h.push_back({ { ui::Button::triangle, act ? "Clear active" : "Set active" }, Action::north });
                h.push_back({ { ui::Button::cross, "Details" }, Action::confirm });
            }
        } else {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::square, "Rescan" }, Action::west } };
            if (import_active) {
                h.push_back({ { ui::Button::triangle, "Cancel import" }, Action::north });
            } else if (!orbit_.inbox_packs.empty()) {
                const auto & p = orbit_.inbox_packs[(size_t) std::clamp(lib_.inbox_cursor, 0,
                                    (int) orbit_.inbox_packs.size() - 1)];
                const auto & v = orbit_.inbox_validation;
                const char * lbl = (v.has_result && v.filename == p.filename &&
                                    v.status == orbit::ps5::InboxPackStatus::Valid) ? "Import"
                                 : (v.has_result && v.filename == p.filename &&
                                    v.status == orbit::ps5::InboxPackStatus::UpdateAvailable) ? "Update"
                                 : "Validate";
                h.push_back({ { ui::Button::cross, lbl }, Action::confirm });
            }
        }
    } else if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Memory) {
        if (mem_.detail_open) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::dpad, "Select" }, Action::count },
                  { { ui::Button::cross, "Run" }, Action::confirm } };
        } else if (!mem_.in_list) {
            h = { { { ui::Button::circle, "Chat" }, Action::back },
                  { { ui::Button::triangle, "Search" }, Action::north },
                  { { ui::Button::square, "Add" }, Action::west },
                  { { ui::Button::cross, "Open" }, Action::confirm } };
        } else if (mem_.search_active) {
            h = { { { ui::Button::circle, "Clear" }, Action::back },
                  { { ui::Button::triangle, "New search" }, Action::north } };
        } else if (mem_.section == (int) orbit_ui::MemorySection::Personal) {
            h = { { { ui::Button::l2, "Scope", ui::Button::r2 }, Action::jump_next },
                  { { ui::Button::circle, "Back" }, Action::back } };
            if (!mem_personal_page_.items.empty()) {
                h.push_back({ { ui::Button::triangle, "Pin" }, Action::north });
                h.push_back({ { ui::Button::square, "Delete" }, Action::west });
                h.push_back({ { ui::Button::cross, "Inspect" }, Action::confirm });
            } else {
                h.push_back({ { ui::Button::square, "Add" }, Action::west });
            }
        } else if (mem_.section == (int) orbit_ui::MemorySection::Episodic) {
            h = { { { ui::Button::l2, "View", ui::Button::r2 }, Action::jump_next },
                  { { ui::Button::circle, "Back" }, Action::back } };
            if (mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries) {
                h.push_back({ { ui::Button::triangle, "Filter" }, Action::north });
            } else {
                h.push_back({ { ui::Button::triangle, "Search" }, Action::north });
            }
            if (current_memory_item_count() > 0) {
                h.push_back({ { ui::Button::square, "Delete" }, Action::west });
                h.push_back({ { ui::Button::cross, "Inspect" }, Action::confirm });
            }
        } else if (mem_.section == (int) orbit_ui::MemorySection::Overview) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::triangle, "Search" }, Action::north },
                  { { ui::Button::cross, "Run" }, Action::confirm } };
        } else {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::square, "Refresh" }, Action::west } };
        }
    } else if (page_ == kModelsPage) {
        if (!in_list_) {
            h.push_back({ { ui::Button::l1, "Tabs", ui::Button::r1 }, Action::page_next });
            h.push_back({ { ui::Button::dpad, "Choose" }, Action::count });
            h.push_back({ { ui::Button::cross, "Open" }, Action::confirm });
        } else if (section_ == kLocal) {
            const ModelRow * m =
                local_cursor_ < (int) live_.models.size() ? &live_.models[(size_t) local_cursor_] : nullptr;
            h = { { { ui::Button::circle, "Back" }, Action::back } };
            if (m && (m->current || m->fits)) {
                h.push_back({ { ui::Button::cross, m->current ? "Unload" : "Load" }, Action::confirm });
            }
        } else if (section_ == kSuggested) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Download" }, Action::confirm } };
        } else if (section_ == kSearch) {
            if (market_files_) {
                h = { { { ui::Button::circle, "Back" }, Action::back },
                      { { ui::Button::square, "Check fit" }, Action::west },
                      { { ui::Button::cross, "Download" }, Action::confirm } };
            } else {
                h = { { { ui::Button::l2, "Search", ui::Button::r2 }, Action::jump_next },
                      { { ui::Button::circle, "Back" }, Action::back },
                      { { ui::Button::cross, "Open" }, Action::confirm } };
            }
        } else {
            const Download * d =
                dl_cursor_ < (int) market_.downloads.size() ? &market_.downloads[(size_t) dl_cursor_] : nullptr;
            h = { { { ui::Button::circle, "Back" }, Action::back } };
            if (d) {
                const bool runs = d->state == DownloadState::running || d->state == DownloadState::retrying ||
                                  d->state == DownloadState::queued;
                h.push_back({ { ui::Button::square, d->state == DownloadState::done   ? "Clear"
                                                  : dl_confirm_ == dl_cursor_ ? "Yes, delete it"
                                                                              : "Cancel" },
                              Action::west });
                if (d->state != DownloadState::done) {
                    h.push_back({ { ui::Button::cross, runs                        ? "Pause"
                                                     : d->state == DownloadState::failed ? "Try again"
                                                                                       : "Resume" },
                                  Action::confirm });
                }
            }
        }
    } else if (settings_view_ == orbit_ui::SettingsSubView::ApiReference) {
        h = { { { ui::Button::circle, "Back" }, Action::back } };
    } else if (settings_view_ == orbit_ui::SettingsSubView::ConsoleMonitor) {
        h = { { { ui::Button::circle, "Back" }, Action::back },
              { { ui::Button::l2, "Range", ui::Button::r2 }, console_hour_ ? Action::jump_prev : Action::jump_next } };
    } else if (settings_view_ == orbit_ui::SettingsSubView::Diagnostics) {
        h = { { { ui::Button::circle, "Back" }, Action::back },
              { { ui::Button::dpad, "Scroll" }, Action::count },
              { { ui::Button::square, log_llama_ ? "App log" : "Server log" }, Action::west },
              { { ui::Button::triangle, log_errors_ ? "All lines" : "Errors only" }, Action::north } };
    } else if (!in_rows_) {
        h.push_back({ { ui::Button::l1, "Tabs", ui::Button::r1 }, Action::page_next });
        h.push_back({ { ui::Button::dpad, "Choose" }, Action::count });
        h.push_back({ { ui::Button::cross, "Open" }, Action::confirm });
    } else {
        const Setting id = kCategories[setting_category_].rows[setting_row_].id;
        if (id == Setting::open_api || id == Setting::open_console || id == Setting::open_diagnostics) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Open" }, Action::confirm } };
        } else if (id == Setting::obs_start) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Start" }, Action::confirm } };
        } else if (id == Setting::obs_pause_resume) {
            const char * lbl = orbit_.observation_state == orbit::ObservationState::Paused ? "Resume" : "Pause";
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, lbl }, Action::confirm } };
        } else if (id == Setting::obs_stop) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Stop" }, Action::confirm } };
        } else if (id == Setting::clear_scratch) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Clear" }, Action::confirm } };
        } else if (id == Setting::debug_report) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, report_busy_ ? "Writing it" : "Create" }, Action::confirm } };
        } else if (is_info(id)) {
            h = { { { ui::Button::circle, "Back" }, Action::back } };
        } else if (id == Setting::storage) {
            h = { { { ui::Button::circle, "Back" }, Action::back } };
            if (!full_storage_) {
                h.push_back({ { ui::Button::cross, "Options" }, Action::confirm });
            }
        } else if (is_toggle(id)) {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Switch" }, Action::confirm } };
        } else {
            h = { { { ui::Button::circle, "Back" }, Action::back },
                  { { ui::Button::cross, "Change" }, Action::confirm } };
        }
    }
    return h;
}

void Dashboard::draw_action_hints(gfx::DrawList & l, const ui::Hint * hints, int count, float right_x,
                                  const ui::HintLayout & layout) const {
    if (count <= 0) {
        return;
    }
    if (input_mode_ == InputMode::controller) {
        ui::GlyphStyle style = ui::GlyphStyle::dark();
        style.label          = kInk2;
        ui::draw_hints(l, fonts_, style, hints, count, right_x, true, layout);
        return;
    }

    const ui::FontRef & face     = layout.font ? *layout.font : fonts_.regular;
    const float         cap_size = layout.text_size * 0.85f;
    const float         kh       = layout.size * 0.88f;
    float               cursor   = right_x - measure_kbm_total(fonts_, hints, count, layout);
    for (int i = 0; i < count; ++i) {
        const ui::Hint & h      = hints[i];
        float            cap_w  = 0.0f;
        float            lbl_w  = 0.0f;
        float            item_w = 0.0f;
        measure_kbm_item(fonts_, h, layout, &cap_w, &lbl_w, &item_w);
        const bool hovered = pointer_.visible && !busy() && pointer_.y >= layout.cy - 28.0f &&
                             pointer_.y <= layout.cy + 28.0f && pointer_.x >= cursor - 10.0f &&
                             pointer_.x <= cursor + item_w + 10.0f;
        if (cap_w > 0.0f) {
            const Rect cap{ cursor, layout.cy - kh * 0.5f, cap_w, kh };
            l.bordered_rect(cap, 7.0f, kRaised, 1.5f, hovered ? kInk3 : kHair);
            put(l, fonts_.semibold, kbm_cap_label(h), cap.cx(), layout.cy + cap_size * 0.35f, cap_size, kInk,
                gfx::Align::center);
            cursor += cap_w + 10.0f;
        }
        put(l, face, h.label, cursor, layout.cy + layout.text_size * 0.35f, layout.text_size, hovered ? kInk : kInk2);
        cursor += lbl_w + layout.item_gap;
    }
}

int Dashboard::hit_action_hints(float px, float py, const ui::Hint * hints, int count, float right_x,
                                const ui::HintLayout & layout) const {
    if (input_mode_ == InputMode::controller) {
        return controller_hint_hit(px, py, fonts_, hints, count, right_x, layout);
    }
    return kbm_hint_hit(px, py, fonts_, hints, count, right_x, layout);
}

void Dashboard::draw_hints(gfx::DrawList & l) const {
    const auto items = current_hints();
    if (items.empty()) {
        return;
    }
    std::vector<ui::Hint> raw;
    raw.reserve(items.size());
    for (const ActionHint & it : items) {
        raw.push_back(it.hint);
    }
    ui::HintLayout layout;
    layout.size      = 32;
    layout.text_size = 20;
    layout.cy        = 1018;
    layout.item_gap  = 36;
    draw_action_hints(l, raw.data(), (int) raw.size(), kRight, layout);
}

// ---- drawing: Home -------------------------------------------------------------------

void Dashboard::draw_home(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const bool server_loading = live_.state == ServerState::loading;
    const bool server_failed = live_.state == ServerState::failed;
    const bool server_serving = live_.state == ServerState::ready || live_.state == ServerState::generating;
    const bool has_model = !live_.model_label.empty() && live_.state != ServerState::no_model;
    const auto rv = orbit_ui::derive_runtime_status(server_loading, server_failed, server_serving,
                                                    has_model, live_.model_label, live_.phase, orbit_);
    const Color sc = severity_color(rv.severity);

    // Left column: ORBIT central core orb and honest live runtime/model status.
    const float orb_cx = kLeft + 108.0f;
    const float orb_cy = 340.0f;
    draw_orbit_core(l, orb_cx, orb_cy, 84.0f, clock_, rv.severity, orbit_.busy, rv.is_loading);

    put(l, f.display, "ORBIT", kLeft + 240.0f, 336.0f, 84, kInk);
    put(l, f.regular, "Native PS5 Companion", kLeft + 244.0f, 380.0f, 22, kInk2);
    l.circle(kLeft + 250.0f, 412.0f, 5.5f, sc);
    put(l, f.semibold, rv.title, kLeft + 266.0f, 420.0f, 22, sc);

    // Honest status detail / error / loading panel.
    const Rect status_card{ kLeft, 488.0f, 860.0f, 416.0f };
    l.bordered_rect(status_card, 20, kSurface, 1.5f, rv.is_error ? kRed.with_alpha(0.55f) : kHair);
    const float sx = status_card.x + 36.0f;
    const float sw = status_card.w - 72.0f;

    put(l, f.regular, "Active model", sx, status_card.y + 48.0f, 19, kInk3);
    std::string model_title = "None loaded";
    std::string model_meta = "Offline fallback recall available";
    if (has_model) {
        std::string name, build;
        split_name(live_.model_label, &name, &build);
        model_title = name;
        model_meta = build;
        if (live_.ctx > 0) model_meta += (model_meta.empty() ? "" : "  \xC2\xB7  ") + format("%.0fk ctx", live_.ctx / 1024.0);
        if (live_.model_gib > 0) model_meta += (model_meta.empty() ? "" : "  \xC2\xB7  ") + gb(live_.model_gib);
    } else if (!orbit_.active_model.empty()) {
        model_title = orbit_.active_model;
        model_meta = "Reported by OrbitApp";
    }
    put(l, f.semibold, f.semibold.font->fit(model_title, 34, sw), sx, status_card.y + 92.0f, 34, kInk);
    put(l, f.regular, f.regular.font->fit(model_meta, 20, sw), sx, status_card.y + 126.0f, 20, kInk2);

    if (server_loading) {
        const float bar_y = status_card.y + 162.0f;
        l.rounded_rect({ sx, bar_y, sw, 10.0f }, 5.0f, kHair);
        const float fill = std::max(0.04f, load_shown_) * sw;
        l.rounded_rect({ sx, bar_y, fill, 10.0f }, 5.0f, kCyan);
        put(l, f.regular, f.regular.font->fit(rv.detail, 19, sw - 90.0f), sx, bar_y + 38.0f, 19, kInk2);
        put(l, f.regular, format("%.0f%%", load_shown_ * 100.0f), sx + sw, bar_y + 38.0f, 19, kCyan, gfx::Align::right);
    } else if (rv.is_error) {
        l.rounded_rect({ sx, status_card.y + 154.0f, sw, 56.0f }, 12, kRed.with_alpha(0.14f));
        put(l, f.regular, f.regular.font->fit(rv.detail, 19, sw - 32.0f), sx + 16.0f, status_card.y + 189.0f, 19, kRed);
    } else {
        put(l, f.regular, f.regular.font->fit(rv.detail, 20, sw), sx, status_card.y + 178.0f, 20, kInk2);
    }

    l.line(sx, status_card.y + 228.0f, sx + sw, status_card.y + 228.0f, 1.5f, kHair);

    // Compact, calm live summary rows (no technical monitoring wall on Home).
    const float ry = status_card.y + 266.0f;
    put(l, f.regular, "Active game", sx, ry, 18, kInk3);
    put(l, f.semibold,
        f.semibold.font->fit(orbit_.active_game_id.empty() ? "None selected"
                                                           : (orbit_.active_game_title.empty() ? orbit_.active_game_id
                                                                                               : orbit_.active_game_title),
                             21, 380.0f),
        sx, ry + 30.0f, 21, orbit_.active_game_id.empty() ? kInk2 : kCyan);
    put(l, f.regular, "Observation", sx + 420.0f, ry, 18, kInk3);
    const Color obsc = (orbit_.observation_state == orbit::ObservationState::Observing ||
                        orbit_.observation_state == orbit::ObservationState::Processing)
                           ? kCyan
                           : (orbit_.observation_state == orbit::ObservationState::Paused ? kAmber : kInk2);
    put(l, f.regular, orbit::to_string(orbit_.observation_state), sx + 420.0f, ry + 30.0f, 21, obsc);

    const float ry2 = ry + 78.0f;
    put(l, f.regular, "Saved knowledge", sx, ry2, 18, kInk3);
    put(l, f.regular,
        std::to_string(orbit_.games_count) + " games  \xC2\xB7  " + std::to_string(orbit_.memories.size()) + " memories",
        sx, ry2 + 30.0f, 20, kInk);
    put(l, f.regular, "Personality", sx + 420.0f, ry2, 18, kInk3);
    put(l, f.regular, orbit_ui::tone_display_label(orbit_.tone), sx + 420.0f, ry2 + 30.0f, 20, kInk);

    // Right column: 2x2 focusable navigation cards (Chat, Models, Memory, Game Library).
    const std::string tile_sub[4] = {
        orbit_.busy ? "Responding now..." : std::to_string(orbit_.messages_count) + " messages",
        std::to_string(live_.models.size()) + " local models",
        std::to_string(orbit_.memories.size()) + " saved entries",
        std::to_string(orbit_.games_count) + " packs",
    };
    const std::string tile_desc[4] = {
        "Talk with ORBIT and access Memory",
        "Load, switch, or download GGUF models",
        "Manage personal & episodic local memory",
        "Offline game knowledge packs & inbox",
    };

    for (int i = 0; i < 4; ++i) {
        const Rect r = home_tile_rect(i);
        const bool focus = (i == home_tile_);
        l.bordered_rect(r, 20, focus ? kRaised : kSurface, focus ? 2.5f : 1.5f, focus ? kCyan : kHair);
        if (focus) {
            l.rounded_rect({ r.x + 24.0f, r.y + r.h - 14.0f, 44.0f, 4.0f }, 2.0f, kCyan);
        }
        const Color ic = focus ? kCyan : kInk2;
        switch (kHomeTiles[i].dest) {
            case HomeDest::chat:    icon(l, kChatPage, r.x + 44.0f, r.y + 46.0f, ic); break;
            case HomeDest::models:  icon(l, kModelsPage, r.x + 44.0f, r.y + 46.0f, ic); break;
            case HomeDest::memory:  icon_memory(l, r.x + 44.0f, r.y + 46.0f, ic); break;
            case HomeDest::library: icon_library(l, r.x + 44.0f, r.y + 46.0f, ic); break;
        }
        put(l, f.semibold, kHomeTiles[i].title, r.x + 76.0f, r.y + 56.0f, 30, kInk);
        put(l, f.regular, tile_sub[i], r.x + r.w - 28.0f, r.y + 54.0f, 18, focus ? kCyan : kInk3, gfx::Align::right);
        const auto lines = wrap(f.regular, tile_desc[i], 20, r.w - 56.0f);
        for (size_t li = 0; li < std::min<size_t>(2, lines.size()); ++li) {
            put(l, f.regular, lines[li], r.x + 28.0f, r.y + 108.0f + 28.0f * (float) li, 20, kInk2);
        }
    }

    // Recent reply preview card beneath the 2x2 navigation grid.
    const Rect prev{ 1032.0f, 656.0f, kRight - 1032.0f, 248.0f };
    l.bordered_rect(prev, 20, kSurface, 1.5f, kHair);
    put(l, f.regular, "Latest activity", prev.x + 32.0f, prev.y + 46.0f, 18, kInk3);
    if (orbit_.busy) {
        put(l, f.semibold, "ORBIT is responding", prev.x + 32.0f, prev.y + 84.0f, 22, kCyan);
        const std::string live_txt = orbit_.streaming_text.empty() ? "Thinking..." : orbit_.streaming_text;
        const auto lines = wrap(f.regular, live_txt, 20, prev.w - 64.0f);
        for (size_t li = 0; li < std::min<size_t>(3, lines.size()); ++li) {
            put(l, f.regular, lines[li], prev.x + 32.0f, prev.y + 122.0f + 28.0f * (float) li, 20, kInk);
        }
    } else if (!orbit_.visible_messages.empty()) {
        const auto & last = orbit_.visible_messages.back();
        const std::string badge = orbit_ui::format_message_badge(last);
        put(l, f.semibold, badge, prev.x + 32.0f, prev.y + 84.0f, 20,
            last.is_fallback ? kAmber : last.role == orbit::MessageRole::User ? kBlue : kCyan);
        const auto lines = wrap(f.regular, last.content, 20, prev.w - 64.0f);
        for (size_t li = 0; li < std::min<size_t>(3, lines.size()); ++li) {
            put(l, f.regular, lines[li], prev.x + 32.0f, prev.y + 122.0f + 28.0f * (float) li, 20, kInk2);
        }
    } else {
        put(l, f.regular, "No messages in this session yet.", prev.x + 32.0f, prev.y + 98.0f, 22, kInk2);
        put(l, f.regular, "Press Triangle anywhere on Home to send a message to ORBIT.",
            prev.x + 32.0f, prev.y + 136.0f, 19, kInk3);
    }
}

// ---- drawing: Chat -------------------------------------------------------------------

void Dashboard::draw_chat(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const bool server_loading = live_.state == ServerState::loading;
    const bool server_failed = live_.state == ServerState::failed;
    const bool server_serving = live_.state == ServerState::ready || live_.state == ServerState::generating;
    const auto rv = orbit_ui::derive_runtime_status(server_loading, server_failed, server_serving,
                                                    !live_.model_label.empty(), live_.model_label, live_.phase, orbit_);
    const Color sc = severity_color(rv.severity);

    put(l, f.semibold, "Chat", kLeft, kTitleY, 44, kInk);
    draw_orbit_core(l, kLeft + 150.0f, kTitleY - 14.0f, 16.0f, clock_, rv.severity, orbit_.busy, rv.is_loading);
    put(l, f.regular, std::string(orbit_ui::tone_display_label(orbit_.tone)) + "  \xC2\xB7  " + rv.title,
        kLeft + 184.0f, kTitleY - 6.0f, 21, sc);
    // Subtle, unobtrusive offline game knowledge status indicator (Phase 2.5F).
    const auto kv = orbit_ui::derive_knowledge_status(orbit_);
    std::string right_line = orbit_.endpoint_label;
    if (!kv.chat_line.empty()) {
        const Color kc = kv.is_warning ? kAmber : (kv.retrieved_refs > 0 ? kCyan : kInk3);
        const float ew = put(l, f.mono, right_line, kRight, kTitleY - 6.0f, 19, kInk3, gfx::Align::right);
        put(l, f.regular, kv.chat_line, kRight - ew - 28.0f, kTitleY - 6.0f, 18, kc, gfx::Align::right);
    } else {
        put(l, f.mono, right_line, kRight, kTitleY - 6.0f, 19, kInk3, gfx::Align::right);
    }

    const Rect panel{ kLeft, 216.0f, kRight - kLeft, 710.0f };
    l.bordered_rect(panel, 22, kSurface, 1.5f, kHair);

    const float pad_x = 42.0f;
    const float x = panel.x + pad_x;
    const float w = panel.w - pad_x * 2.0f;
    const float top = panel.y + 28.0f;
    const auto vv = orbit_ui::derive_voice_status(orbit_);
    const float review_h = vv.can_review ? 88.0f : 0.0f;
    const float voice_h = 52.0f + review_h;
    const float err_h = orbit_.last_error.empty() ? 0.0f : 56.0f;
    const float bottom = panel.y + panel.h - 26.0f - err_h - voice_h;
    const float max_bubble = w * 0.72f;

    struct Bubble {
        bool                     is_user = false;
        bool                     is_fallback = false;
        bool                     is_streaming = false;
        std::string              header;
        std::vector<std::string> lines;
        float                    h = 0.0f;
    };

    std::vector<Bubble> bubbles;
    for (const auto & msg : orbit_.visible_messages) {
        Bubble b;
        b.is_user = (msg.role == orbit::MessageRole::User);
        b.is_fallback = msg.is_fallback;
        b.header = orbit_ui::format_message_badge(msg);
        b.lines = wrap(f.regular, msg.content, 22, max_bubble - 40.0f);
        if (b.lines.empty()) b.lines.push_back("");
        b.h = 28.0f + 16.0f + (float) b.lines.size() * 30.0f + 22.0f + 18.0f;
        bubbles.push_back(std::move(b));
    }
    if (orbit_.busy) {
        if (!orbit_.active_prompt.empty()) {
            Bubble u;
            u.is_user = true;
            u.header = "You";
            u.lines = wrap(f.regular, orbit_.active_prompt, 22, max_bubble - 40.0f);
            if (u.lines.empty()) u.lines.push_back("");
            u.h = 28.0f + 16.0f + (float) u.lines.size() * 30.0f + 22.0f + 18.0f;
            bubbles.push_back(std::move(u));
        }
        Bubble a;
        a.is_streaming = true;
        a.is_fallback = !orbit_.server_serving;
        a.header = orbit_.server_serving ? "ORBIT  \xC2\xB7  STREAMING" : "ORBIT  \xC2\xB7  OFFLINE";
        const std::string body = orbit_.streaming_text.empty() ? std::string("Thinking...") : orbit_.streaming_text;
        a.lines = wrap(f.regular, body, 22, max_bubble - 40.0f);
        if (a.lines.empty()) a.lines.push_back("Thinking...");
        a.h = 28.0f + 16.0f + (float) a.lines.size() * 30.0f + 22.0f + 18.0f;
        bubbles.push_back(std::move(a));
    }

    if (bubbles.empty()) {
        put(l, f.semibold, "Start a conversation with ORBIT", panel.cx(), panel.cy() - 28.0f, 30, kInk, gfx::Align::center);
        put(l, f.regular,
            input_mode_ == InputMode::keyboard_mouse
                ? "Press Enter to type a message, or X for a quick check-in."
                : "Press Cross or Triangle to open the on-screen keyboard, or Square for a quick check-in.",
            panel.cx(), panel.cy() + 14.0f, 21, kInk2, gfx::Align::center);
        if (!orbit_.server_serving) {
            put(l, f.regular, "No local model is serving right now. Messages use explicitly labeled offline fallback.",
                panel.cx(), panel.cy() + 52.0f, 19, kAmber, gfx::Align::center);
        }
    } else {
        float total_h = 0.0f;
        for (const auto & b : bubbles) total_h += b.h;
        float y = bottom - total_h + (float) chat_scroll_ * 48.0f;
        for (const auto & b : bubbles) {
            float bw = f.regular.measure(b.header, 17.0f) + 40.0f;
            for (const auto & ln : b.lines) {
                bw = std::max(bw, f.regular.measure(ln, 22.0f) + 40.0f);
            }
            bw = std::min(bw, max_bubble);
            const float bh = (float) b.lines.size() * 30.0f + 22.0f;
            const float bx = b.is_user ? x + w - bw : x;

            if (y + b.h >= top && y <= bottom) {
                if (y >= top) {
                    const Color hdr_c = b.is_fallback ? kAmber : b.is_user ? kBlue : kCyan;
                    put(l, f.semibold, b.header, b.is_user ? bx + bw - 6.0f : bx + 6.0f, y + 18.0f, 16, hdr_c,
                        b.is_user ? gfx::Align::right : gfx::Align::left);
                }
                const float by = y + 26.0f;
                if (by + bh >= top && by <= bottom) {
                    const Color fill = b.is_user ? kBlue.with_alpha(0.24f) : kRaised;
                    const Color stroke = b.is_fallback ? kAmber.with_alpha(0.65f)
                                       : b.is_streaming ? kCyan.with_alpha(0.75f)
                                       : b.is_user ? kBlue.with_alpha(0.5f) : kHair;
                    l.bordered_rect({ bx, by, bw, bh }, 16, fill, 1.5f, stroke);
                    for (size_t li = 0; li < b.lines.size(); ++li) {
                        const float ly = by + 31.0f + 30.0f * (float) li;
                        if (ly >= top + 6.0f && ly <= bottom) {
                            put(l, f.regular, b.lines[li], bx + 20.0f, ly, 22, kInk);
                        }
                    }
                    if (b.is_streaming) {
                        const float pulse = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(clock_ * 7.0f));
                        l.circle(bx + bw - 18.0f, by + bh - 16.0f, 4.5f, kCyan.with_alpha(pulse));
                    }
                }
            }
            y += b.h;
        }
    }

    // Phase 2.7F voice status & Push-to-Talk review strip (honest capability state).
    const float voice_y = panel.y + panel.h - 20.0f - err_h - voice_h;
    if (vv.can_review) {
        const Rect rv_box{ x, voice_y, w, 78.0f };
        l.bordered_rect(rv_box, 12, kCyan.with_alpha(0.10f), 1.5f, kCyan.with_alpha(0.55f));
        put(l, f.semibold, "Review recognized text (not sent yet)", rv_box.x + 16.0f, rv_box.y + 24.0f, 16, kCyan);
        put(l, f.regular,
            f.regular.font->fit(orbit_.voice.pending_transcription, 20, rv_box.w - 32.0f),
            rv_box.x + 16.0f, rv_box.y + 56.0f, 20, kInk);
    }
    const Rect vr{ x, voice_y + review_h, w, 44.0f };
    Color vc = kInk2;
    Color vfill = kRaised;
    if (vv.tone == orbit_ui::VoiceUiTone::active) { vc = kCyan; vfill = kCyan.with_alpha(0.12f); }
    else if (vv.tone == orbit_ui::VoiceUiTone::review) { vc = kCyan; vfill = kCyan.with_alpha(0.14f); }
    else if (vv.tone == orbit_ui::VoiceUiTone::warning) { vc = kAmber; vfill = kAmber.with_alpha(0.10f); }
    else if (vv.tone == orbit_ui::VoiceUiTone::error) { vc = kRed; vfill = kRed.with_alpha(0.14f); }
    l.bordered_rect(vr, 10, vfill, 1.0f, kHair);
    const std::string vleft = "Voice: " + vv.badge + "  \xC2\xB7  " + vv.detail;
    const float tw = put(l, f.mono, vv.tts_badge, vr.x + vr.w - 16.0f, vr.y + 28.0f, 16,
                         orbit_.voice.voice_output_enabled ? kCyan : kInk3, gfx::Align::right);
    put(l, f.regular, f.regular.font->fit(vleft, 18, std::max(80.0f, vr.w - tw - 48.0f)),
        vr.x + 16.0f, vr.y + 28.0f, 18, vc);

    if (!orbit_.last_error.empty()) {
        const Rect er{ x, panel.y + panel.h - 66.0f, w, 46.0f };
        l.rounded_rect(er, 12, kRed.with_alpha(0.16f));
        put(l, f.regular, f.regular.font->fit("Error: " + orbit_.last_error, 19, er.w - 32.0f),
            er.x + 16.0f, er.y + 30.0f, 19, kRed);
    }
}

// ---- drawing: Game Library (Phase 2.5F) ----------------------------------------------

void Dashboard::draw_library(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    put(l, f.semibold, "Library", kLeft, kTitleY, 44, kInk);
    std::string hdr = std::to_string(orbit_.library_games.size()) + " registered  \xC2\xB7  " +
                      orbit_ui::spoiler_display_label(orbit_.knowledge_spoiler_level);
    put(l, f.regular, hdr, kRight, kTitleY - 6.0f, 21, kInk2, gfx::Align::right);

    // Highlight rail item or right-panel row.
    if (!lib_.detail_open) {
        const float hx = lib_.in_list ? kListX : kLeft - 20.0f;
        const float hw = lib_.in_list ? kRight - kListX : kRailW;
        const float hh = lib_.in_list ? kRowH : kRailH;
        const int active_count = lib_.section == 0 ? (int) orbit_.library_games.size()
                                                   : (int) orbit_.inbox_packs.size();
        if (!lib_.in_list || active_count > 0) {
            l.rounded_rect({ hx, rows_y_.value, hw, hh }, 14, kRaised);
        }
    }

    const char * names[2] = { "Games", "Inbox" };
    const int counts[2] = { (int) orbit_.library_games.size(), (int) orbit_.inbox_packs.size() };
    for (int i = 0; i < 2; ++i) {
        const float y = kListY + kRailPitch * (float) i;
        const bool on = (i == lib_.section);
        if (on) {
            l.rounded_rect({ kLeft - 20.0f, y + 16.0f, 4.0f, kRailH - 32.0f }, 2, kCyan);
        }
        put(l, f.regular, names[i], kLeft, y + 42.0f, 26, on ? kInk : kInk2);
        put(l, f.regular, std::to_string(counts[i]), kLeft + kRailW - 44.0f, y + 42.0f, 22, kInk3,
            gfx::Align::right);
    }

    // Active game summary card beneath the rail.
    const Rect card{ kLeft - 20.0f, kListY + 210.0f, kRailW, 210.0f };
    l.bordered_rect(card, 16, kSurface, 1.5f, kHair);
    put(l, f.semibold, "ACTIVE GAME", card.x + 22.0f, card.y + 38.0f, 16, kInk3);
    if (!orbit_.active_game_title.empty()) {
        put(l, f.semibold, f.semibold.font->fit(orbit_.active_game_title, 24, card.w - 44.0f),
            card.x + 22.0f, card.y + 78.0f, 24, kCyan);
        const auto kv = orbit_ui::derive_knowledge_status(orbit_);
        put(l, f.regular,
            kv.has_pack ? (std::to_string(orbit_.knowledge_entry_count) + " knowledge entries")
                        : std::string("No knowledge pack installed"),
            card.x + 22.0f, card.y + 114.0f, 19, kv.is_warning ? kAmber : kInk2);
    } else {
        put(l, f.regular, "None selected", card.x + 22.0f, card.y + 78.0f, 24, kInk2);
        put(l, f.regular, "Select a game to scope retrieval", card.x + 22.0f, card.y + 114.0f, 18, kInk3);
    }
    put(l, f.regular, std::string("Filter: ") + orbit_ui::spoiler_display_label(orbit_.knowledge_spoiler_level),
        card.x + 22.0f, card.y + 158.0f, 18, kInk3);
    put(l, f.mono, "Change filter in Settings > ORBIT", card.x + 22.0f, card.y + 186.0f, 14, kInk3);

    if (!orbit_.knowledge_last_action_message.empty()) {
        const Rect msg{ kLeft - 20.0f, kListY + 442.0f, kRailW, 96.0f };
        const Color mc = orbit_.knowledge_last_action_error ? kRed : kCyan;
        l.bordered_rect(msg, 12, kSurface, 1.0f, mc.with_alpha(0.45f));
        const auto lines = wrap(f.regular, orbit_.knowledge_last_action_message, 17, msg.w - 32.0f);
        for (size_t i = 0; i < std::min<size_t>(2, lines.size()); ++i) {
            put(l, f.regular, lines[i], msg.x + 16.0f, msg.y + 34.0f + (float) i * 26.0f, 17,
                orbit_.knowledge_last_action_error ? kRed : kInk2);
        }
    }

    const Rect area{ kListX, kListY, kRight - kListX, kDockY - 40.0f - kListY };
    if (lib_.detail_open) {
        draw_library_detail(l, area);
    } else if (lib_.section == 0) {
        draw_library_games(l, area);
    } else {
        draw_library_inbox(l, area);
    }
}

void Dashboard::draw_library_games(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const int count = (int) orbit_.library_games.size();
    if (count == 0) {
        const Rect empty{ a.x, a.y, a.w, 250.0f };
        l.bordered_rect(empty, 20, kSurface, 1.5f, kHair);
        put(l, f.semibold, "No game knowledge packs registered", empty.cx(), empty.y + 84.0f, 28, kInk,
            gfx::Align::center);
        put(l, f.regular, "Place packs (.json, .jsonl, .md, .txt) in:", empty.cx(), empty.y + 130.0f, 20, kInk2,
            gfx::Align::center);
        put(l, f.mono, orbit_.knowledge_inbox_dir.empty() ? "/data/ORBIT/knowledge/inbox" : orbit_.knowledge_inbox_dir,
            empty.cx(), empty.y + 168.0f, 19, kCyan, gfx::Align::center);
        put(l, f.regular, "Then open Inbox to validate and import.", empty.cx(), empty.y + 208.0f, 19, kInk3,
            gfx::Align::center);
        return;
    }

    const int first = orbit_ui::LibraryCursorState::first_visible(lib_.game_cursor, count, kVisibleRows);
    const int end = std::min(count, first + kVisibleRows);
    for (int i = first; i < end; ++i) {
        const auto & g = orbit_.library_games[(size_t) i];
        const float y = a.y + kRowPitch * (float) (i - first);
        const bool focus = lib_.in_list && i == lib_.game_cursor;
        if (g.is_active) {
            l.rounded_rect({ a.x, y + 16.0f, 4.0f, kRowH - 32.0f }, 2, kCyan);
        }
        put(l, f.semibold, f.semibold.font->fit(g.display_name, 25, 620.0f), a.x + 26.0f, y + 36.0f, 25,
            g.is_active ? kCyan : (focus ? kInk : kInk2));
        std::string meta = g.game_id;
        if (!g.platform.empty()) meta += "  \xC2\xB7  " + g.platform;
        if (!g.content_version.empty()) meta += "  \xC2\xB7  v" + g.content_version;
        put(l, f.mono, f.mono.font->fit(meta, 17, 680.0f), a.x + 26.0f, y + 64.0f, 17, kInk3);

        const std::string right_top = std::to_string(g.entry_count) + " entries  \xC2\xB7  " +
                                      orbit_ui::format_storage_bytes(g.storage_bytes);
        put(l, f.regular, right_top, a.x + a.w - 28.0f, y + 35.0f, 20, kInk2, gfx::Align::right);
        const Color ic = g.index_status == "ready" ? kGreen
                       : g.index_status == "stale" ? kAmber
                       : g.index_status == "unavailable" ? kRed : kInk3;
        std::string right_bot = orbit_ui::index_status_label(g.index_status);
        if (g.is_active) right_bot = "ACTIVE  \xC2\xB7  " + right_bot;
        put(l, f.mono, right_bot, a.x + a.w - 28.0f, y + 64.0f, 17, g.is_active ? kCyan : ic,
            gfx::Align::right);
    }
    if (count > kVisibleRows) {
        const float track = (float) kVisibleRows * kRowPitch - 24.0f;
        const float thumb = track * (float) kVisibleRows / (float) count;
        const float ty = a.y + 8.0f + (track - thumb) * (float) first / (float) (count - kVisibleRows);
        l.rounded_rect({ a.x + a.w + 10.0f, a.y + 8.0f, 3.0f, track }, 1.5f, kHair);
        l.rounded_rect({ a.x + a.w + 10.0f, ty, 3.0f, thumb }, 1.5f, kInk3);
    }
}

void Dashboard::draw_library_inbox(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const auto & imp = orbit_.knowledge_import;
    const auto & val = orbit_.inbox_validation;

    // Top status banner for active import / last validation / inbox path.
    const Rect banner{ a.x, a.y, a.w, 52.0f };
    l.bordered_rect(banner, 12, kSurface, 1.0f,
                    imp.phase == orbit::ps5::KnowledgeImportUiPhase::Failed ? kRed.with_alpha(0.6f)
                    : imp.phase == orbit::ps5::KnowledgeImportUiPhase::Importing ? kCyan.with_alpha(0.6f)
                    : kHair);
    std::string btxt;
    Color bc = kInk2;
    if (imp.phase != orbit::ps5::KnowledgeImportUiPhase::Idle) {
        btxt = std::string(orbit_ui::import_phase_label(imp.phase)) + ": " +
               (imp.message.empty() ? imp.filename : imp.message);
        bc = imp.phase == orbit::ps5::KnowledgeImportUiPhase::Failed ? kRed
           : imp.phase == orbit::ps5::KnowledgeImportUiPhase::Completed ? kGreen
           : imp.phase == orbit::ps5::KnowledgeImportUiPhase::Cancelled ? kAmber : kCyan;
    } else if (val.has_result && !val.summary.empty()) {
        btxt = std::string(orbit_ui::inbox_status_label(val.status)) + ": " + val.summary;
        bc = (val.status == orbit::ps5::InboxPackStatus::Invalid ||
              val.status == orbit::ps5::InboxPackStatus::UnsupportedFormat) ? kRed
           : val.status == orbit::ps5::InboxPackStatus::Valid ? kGreen : kAmber;
    } else {
        btxt = "Inbox: " + (orbit_.knowledge_inbox_dir.empty() ? "/data/ORBIT/knowledge/inbox"
                                                              : orbit_.knowledge_inbox_dir);
    }
    put(l, f.regular, f.regular.font->fit(btxt, 19, banner.w - 36.0f), banner.x + 18.0f, banner.y + 33.0f, 19, bc);

    const float list_top = a.y + 64.0f;
    const int count = (int) orbit_.inbox_packs.size();
    if (count == 0) {
        const Rect empty{ a.x, list_top, a.w, 200.0f };
        l.bordered_rect(empty, 20, kSurface, 1.5f, kHair);
        put(l, f.semibold, "Inbox is empty", empty.cx(), empty.y + 76.0f, 26, kInk, gfx::Align::center);
        put(l, f.regular, "Supported formats: .json, .jsonl, .ndjson, .md, .markdown, .txt, .text",
            empty.cx(), empty.y + 122.0f, 19, kInk2, gfx::Align::center);
        put(l, f.regular, "Press Square to rescan after uploading packs to the inbox.",
            empty.cx(), empty.y + 158.0f, 18, kInk3, gfx::Align::center);
        return;
    }

    const int visible = kVisibleRows - 1;
    const int first = orbit_ui::LibraryCursorState::first_visible(lib_.inbox_cursor, count, visible);
    const int end = std::min(count, first + visible);
    for (int i = first; i < end; ++i) {
        const auto & p = orbit_.inbox_packs[(size_t) i];
        const float y = list_top + kRowPitch * (float) (i - first);
        const bool is_val = val.has_result && val.filename == p.filename;
        put(l, f.regular, f.regular.font->fit(p.filename, 23, 760.0f), a.x + 26.0f, y + 36.0f, 23,
            p.supported_format ? kInk : kInk3);
        std::string sub = p.format_label + "  \xC2\xB7  " + orbit_ui::format_storage_bytes(p.size_bytes);
        if (is_val && !val.game_id.empty()) {
            sub += "  \xC2\xB7  " + val.game_id;
        }
        put(l, f.mono, sub, a.x + 26.0f, y + 64.0f, 17, kInk3);

        const char * badge = !p.supported_format ? "Unsupported format"
                           : is_val ? orbit_ui::inbox_status_label(val.status)
                                    : "Not validated";
        const Color rc = !p.supported_format ? kRed
                       : !is_val ? kInk3
                       : val.status == orbit::ps5::InboxPackStatus::Valid ? kGreen
                       : (val.status == orbit::ps5::InboxPackStatus::Invalid ||
                          val.status == orbit::ps5::InboxPackStatus::UnsupportedFormat) ? kRed : kAmber;
        put(l, f.mono, badge, a.x + a.w - 28.0f, y + 50.0f, 18, rc, gfx::Align::right);
    }
}

void Dashboard::draw_library_detail(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const auto & d = game_detail_;
    const Rect card{ a.x, a.y, a.w, 332.0f };
    l.bordered_rect(card, 20, kSurface, 1.5f, kHair);
    if (!d.found) {
        put(l, f.regular, "Loading game metadata...", card.cx(), card.cy(), 24, kInk2, gfx::Align::center);
        return;
    }
    put(l, f.semibold, f.semibold.font->fit(d.summary.display_name, 30, card.w - 220.0f),
        card.x + 28.0f, card.y + 48.0f, 30, kInk);
    put(l, f.mono, d.summary.is_active ? "ACTIVE" : "INACTIVE", card.x + card.w - 28.0f, card.y + 44.0f, 18,
        d.summary.is_active ? kCyan : kInk3, gfx::Align::right);

    std::string id_line = "ID: " + d.summary.game_id;
    if (!d.summary.platform.empty()) id_line += "  \xC2\xB7  Platform: " + d.summary.platform;
    if (!d.summary.content_version.empty()) id_line += "  \xC2\xB7  Pack v" + d.summary.content_version;
    put(l, f.mono, id_line, card.x + 28.0f, card.y + 84.0f, 18, kInk2);

    const std::string stats = "Entries: " + std::to_string(d.summary.entry_count) +
                              "  \xC2\xB7  Total: " + orbit_ui::format_storage_bytes(d.total_bytes) +
                              "  \xC2\xB7  Index: " + orbit_ui::index_status_label(d.summary.index_status) +
                              " (" + orbit_ui::format_storage_bytes(d.summary.index_disk_bytes) + ")" +
                              (d.index_loaded_in_ram ? " [RAM]" : " [Disk]");
    put(l, f.regular, f.regular.font->fit(stats, 20, card.w - 56.0f), card.x + 28.0f, card.y + 128.0f, 20, kInk2);

    const std::string sp = "Spoilers  \xC2\xB7  None: " + std::to_string(d.spoilers.none_count) +
                           "  \xC2\xB7  Mid: " + std::to_string(d.spoilers.mid_count) +
                           "  \xC2\xB7  Late: " + std::to_string(d.spoilers.late_count);
    put(l, f.regular, sp, card.x + 28.0f, card.y + 166.0f, 19, kInk2);

    std::string cats = "Categories: ";
    if (d.categories.empty()) {
        cats += "(none)";
    } else {
        for (size_t i = 0; i < d.categories.size(); ++i) {
            if (i > 0) cats += ", ";
            cats += d.categories[i];
        }
    }
    put(l, f.regular, f.regular.font->fit(cats, 19, card.w - 56.0f), card.x + 28.0f, card.y + 204.0f, 19, kInk3);

    std::string tags = "Tags: ";
    if (d.tags.empty()) {
        tags += "(none)";
    } else {
        for (size_t i = 0; i < d.tags.size(); ++i) {
            if (i > 0) tags += ", ";
            tags += d.tags[i];
        }
    }
    put(l, f.regular, f.regular.font->fit(tags, 18, card.w - 56.0f), card.x + 28.0f, card.y + 240.0f, 18, kInk3);

    std::string src = "Source: " + (d.source.empty() ? std::string("(unspecified)") : d.source);
    if (!d.license.empty()) src += "  \xC2\xB7  License: " + d.license;
    put(l, f.mono, f.mono.font->fit(src, 16, card.w - 56.0f), card.x + 28.0f, card.y + 278.0f, 16, kInk3);

    if (!d.metadata_healthy || d.corrupt_records > 0) {
        put(l, f.mono, "Health warning: " + std::to_string(d.corrupt_records) + " corrupt records",
            card.x + 28.0f, card.y + 308.0f, 16, kAmber);
    } else if (d.last_verified_ms > 0) {
        put(l, f.mono, "Metadata healthy", card.x + 28.0f, card.y + 308.0f, 16, kGreen);
    }

    // Action rows underneath detail card.
    const char * labels[4] = {
        d.summary.is_active ? "Clear active game" : "Set as active game",
        "Rebuild knowledge index",
        "Refresh metadata",
        "Remove game and knowledge"
    };
    for (int i = 0; i < 4; ++i) {
        const float y = a.y + 356.0f + (float) i * 64.0f;
        const bool focus = (i == lib_detail_action_);
        l.bordered_rect({ a.x, y, a.w, 54.0f }, 12, focus ? kRaised : kSurface, focus ? 1.8f : 1.0f,
                        (i == 3 && focus) ? kRed : (focus ? kCyan : kHair));
        put(l, f.regular, labels[i], a.x + 24.0f, y + 35.0f, 22,
            i == 3 ? (focus ? kRed : kAmber) : (focus ? kInk : kInk2));
    }
}

void Dashboard::draw_library_dialog(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const Rect r{ 960.0f - 460.0f, 540.0f - 180.0f, 920.0f, 360.0f };
    sheet(l, r);
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 22;
    layout.cy = r.y + r.h - 56.0f;

    if (lib_.confirm_delete && !orbit_.library_games.empty()) {
        const auto & g = orbit_.library_games[(size_t) std::clamp(lib_.game_cursor, 0,
                             (int) orbit_.library_games.size() - 1)];
        put(l, f.semibold, "Remove game knowledge?", r.x + 48.0f, r.y + 72.0f, 30, kRed);
        put(l, f.regular, g.display_name + "  (" + g.game_id + ")", r.x + 48.0f, r.y + 126.0f, 23, kInk);
        put(l, f.regular, "Deletes only this game's knowledge pack and index.", r.x + 48.0f, r.y + 174.0f, 20, kInk2);
        put(l, f.regular, "Other games, memories, and chat history stay untouched.", r.x + 48.0f, r.y + 208.0f, 20, kInk3);
        const ui::Hint h[] = { { ui::Button::circle, "Cancel" }, { ui::Button::cross, "Remove" } };
        ui::GlyphStyle st = ui::GlyphStyle::dark();
        st.label = kInk2;
        ui::draw_hints(l, f, st, h, 2, r.x + r.w - 48.0f, true, layout);
        return;
    }

    const auto & v = orbit_.inbox_validation;
    put(l, f.semibold, lib_.confirm_update ? "Update existing game pack?" : "Import knowledge pack?",
        r.x + 48.0f, r.y + 72.0f, 30, lib_.confirm_update ? kAmber : kCyan);
    put(l, f.mono, v.filename, r.x + 48.0f, r.y + 124.0f, 20, kInk);
    std::string detail = "Game ID: " + v.game_id + "  \xC2\xB7  Entries: " + std::to_string(v.entry_count);
    put(l, f.regular, detail, r.x + 48.0f, r.y + 168.0f, 20, kInk2);
    if (lib_.confirm_update) {
        put(l, f.regular, "Replaces existing pack v" + v.existing_version + " with v" + v.content_version +
                          " atomically.",
            r.x + 48.0f, r.y + 208.0f, 20, kAmber);
    } else {
        put(l, f.regular, "Commits atomically after validation and staging.", r.x + 48.0f, r.y + 208.0f, 20, kInk3);
    }
    const ui::Hint h[] = { { ui::Button::circle, "Cancel" },
                           { ui::Button::cross, lib_.confirm_update ? "Update pack" : "Import pack" } };
    ui::GlyphStyle st = ui::GlyphStyle::dark();
    st.label = kInk2;
    ui::draw_hints(l, f, st, h, 2, r.x + r.w - 48.0f, true, layout);
}

// ---- drawing: Memory (Phase 2.6D.4 native 4-section UI) ----------------------------

void Dashboard::draw_memory(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const auto & ov = orbit_.memory_overview;
    put(l, f.semibold, "Memory", kLeft, kTitleY, 44, kInk);
    std::string hdr = std::to_string(ov.general_count) + " general  \xC2\xB7  " +
                      std::to_string(ov.game_count_active) + " game  \xC2\xB7  " +
                      std::to_string(ov.episodic_summary_count) + " summaries";
    if (ov.memory_only_mode) hdr += "  \xC2\xB7  MEMORY-ONLY";
    else if (ov.pressure_level == orbit::PressureLevel::Critical) hdr += "  \xC2\xB7  PRESSURE LIMITED";
    else if (ov.pressure_level == orbit::PressureLevel::Elevated) hdr += "  \xC2\xB7  REDUCED RETRIEVAL";
    put(l, f.regular, hdr, kRight, kTitleY - 6.0f, 20,
        (ov.memory_only_mode || ov.pressure_level == orbit::PressureLevel::Critical) ? kAmber : kInk2,
        gfx::Align::right);

    // Left rail highlight when rail is focused.
    if (!mem_.in_list && !mem_.detail_open) {
        l.rounded_rect({ kLeft - 20.0f, rows_y_.value, kRailW, kRailH }, 14, kRaised);
    }

    const std::string counts[orbit_ui::kMemorySectionCount] = {
        "",
        std::to_string(ov.general_count + ov.game_count_active),
        std::to_string(ov.active_episodic_count + ov.archived_episodic_count),
        ov.corrupt_files_detected > 0 ? "!" : ""
    };
    for (int i = 0; i < orbit_ui::kMemorySectionCount; ++i) {
        const float y = kListY + kRailPitch * (float) i;
        const bool on = (i == mem_.section);
        if (on) {
            l.rounded_rect({ kLeft - 20.0f, y + 16.0f, 4.0f, kRailH - 32.0f }, 2, kCyan);
        }
        put(l, f.regular, orbit_ui::memory_section_label(i), kLeft, y + 42.0f, 26, on ? kInk : kInk2);
        if (!counts[i].empty()) {
            put(l, f.regular, counts[i], kLeft + kRailW - 44.0f, y + 42.0f, 20,
                counts[i] == "!" ? kAmber : kInk3, gfx::Align::right);
        }
    }

    // Compact live context & status card under the left rail.
    const Rect card{ kLeft - 20.0f, kListY + 324.0f, kRailW, 196.0f };
    l.bordered_rect(card, 16, kSurface, 1.5f, kHair);
    put(l, f.semibold, "ACTIVE CONTEXT", card.x + 20.0f, card.y + 34.0f, 15, kInk3);
    put(l, f.semibold,
        f.semibold.font->fit(ov.active_game_id.empty() ? "No active game"
                                                       : (ov.active_game_title.empty() ? ov.active_game_id
                                                                                       : ov.active_game_title),
                             21, card.w - 40.0f),
        card.x + 20.0f, card.y + 70.0f, 21, ov.active_game_id.empty() ? kInk2 : kCyan);
    put(l, f.mono, f.mono.font->fit("Conv: " + (ov.conversation_id.empty() ? std::string("Unavailable") : ov.conversation_id), 15, card.w - 40.0f),
        card.x + 20.0f, card.y + 104.0f, 15, kInk3);
    const Color stc = ov.retrieval_available ? (ov.retrieval_pressure_limited ? kAmber : kGreen) : kRed;
    put(l, f.regular,
        ov.retrieval_available
            ? (ov.retrieval_pressure_limited ? "Retrieval: Limited" : "Retrieval: Available")
            : "Retrieval: Suspended",
        card.x + 20.0f, card.y + 142.0f, 18, stc);
    put(l, f.mono,
        std::string("Status: ") + orbit_ui::memory_ui_status_label(ov.status),
        card.x + 20.0f, card.y + 174.0f, 15, kInk3);

    if (!orbit_.memory_last_action_message.empty()) {
        const Rect msg{ kLeft - 20.0f, kListY + 538.0f, kRailW, 88.0f };
        const bool is_err = orbit_.memory_last_action_status == orbit::ps5::MemoryUiStatus::OperationFailed ||
                            orbit_.memory_last_action_status == orbit::ps5::MemoryUiStatus::StorageUnavailable ||
                            orbit_.memory_last_action_status == orbit::ps5::MemoryUiStatus::CorruptRecord;
        const bool is_warn = orbit_.memory_last_action_status == orbit::ps5::MemoryUiStatus::PressureLimited;
        const Color mc = is_err ? kRed : (is_warn ? kAmber : kCyan);
        l.bordered_rect(msg, 12, kSurface, 1.0f, mc.with_alpha(0.5f));
        const auto lines = wrap(f.regular, orbit_.memory_last_action_message, 16, msg.w - 28.0f);
        for (size_t i = 0; i < std::min<size_t>(2, lines.size()); ++i) {
            put(l, f.regular, lines[i], msg.x + 14.0f, msg.y + 32.0f + (float) i * 24.0f, 16,
                is_err ? kRed : (is_warn ? kAmber : kInk2));
        }
    }

    const Rect area{ kListX, kListY, kRight - kListX, kDockY - 40.0f - kListY };
    if (mem_.detail_open) {
        draw_memory_detail(l, area);
    } else if (mem_.search_active) {
        draw_memory_search_results(l, area);
    } else {
        switch ((orbit_ui::MemorySection) mem_.section) {
            case orbit_ui::MemorySection::Overview:    draw_memory_overview(l, area); break;
            case orbit_ui::MemorySection::Personal:    draw_memory_personal(l, area); break;
            case orbit_ui::MemorySection::Episodic:    draw_memory_episodic(l, area); break;
            case orbit_ui::MemorySection::Diagnostics: draw_memory_diagnostics(l, area); break;
        }
    }
}

void Dashboard::draw_memory_overview(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const auto & ov = orbit_.memory_overview;

    const float gap = 18.0f;
    const float tw = (a.w - gap * 2.0f) / 3.0f;
    const float th = 128.0f;
    const struct { const char * label; std::string val; std::string sub; Color accent; } tiles[6] = {
        { "GENERAL MEMORIES", std::to_string(ov.general_count),
          std::to_string(ov.pinned_general_count) + " pinned", kCyan },
        { "ACTIVE GAME MEMORIES", std::to_string(ov.game_count_active),
          ov.active_game_id.empty() ? "No active game" : ov.active_game_id, kBlue },
        { "PINNED PERSONAL", std::to_string(ov.pinned_general_count + ov.pinned_game_count_active),
          "General + active game", kGreen },
        { "ACTIVE EPISODIC", std::to_string(ov.active_episodic_count),
          "Current conversation", kInk2 },
        { "ARCHIVED EPISODIC", std::to_string(ov.archived_episodic_count),
          std::to_string(ov.archive_segment_count) + " segments", kInk2 },
        { "CONSOLIDATED SUMMARIES", std::to_string(ov.episodic_summary_count),
          "Deterministic offline", kCyan },
    };

    for (int i = 0; i < 6; ++i) {
        const float col = (float) (i % 3);
        const float row = (float) (i / 3);
        const Rect r{ a.x + col * (tw + gap), a.y + row * (th + gap), tw, th };
        l.bordered_rect(r, 16, kSurface, 1.2f, kHair);
        put(l, f.semibold, tiles[i].label, r.x + 22.0f, r.y + 34.0f, 14, kInk3);
        put(l, f.semibold, tiles[i].val, r.x + 22.0f, r.y + 82.0f, 38, tiles[i].accent);
        put(l, f.mono, f.mono.font->fit(tiles[i].sub, 15, r.w - 44.0f), r.x + 22.0f, r.y + 110.0f, 15, kInk3);
    }

    const Rect info{ a.x, a.y + (th + gap) * 2.0f + 8.0f, a.w, 164.0f };
    l.bordered_rect(info, 16, kSurface, 1.2f, ov.retrieval_pressure_limited ? kAmber.with_alpha(0.6f) : kHair);
    put(l, f.semibold, "STORED VS RETRIEVABLE", info.x + 24.0f, info.y + 36.0f, 15, kInk3);
    put(l, f.regular,
        "Stored across disk: " + std::to_string(ov.general_count) + " general, " +
            std::to_string(ov.game_count_total) + " game (" + std::to_string(ov.game_files_count) +
            " files), " + orbit_ui::format_memory_bytes_or_unavailable(ov.storage_bytes, ov.storage_bytes_measured),
        info.x + 24.0f, info.y + 74.0f, 20, kInk);
    put(l, f.regular,
        "Available to retrieval: " + ov.retrieval_note,
        info.x + 24.0f, info.y + 108.0f, 19, ov.retrieval_pressure_limited ? kAmber : kInk2);
    put(l, f.mono,
        "Last consolidation: " + orbit_ui::format_memory_timestamp_ms(ov.last_consolidation_ms) +
            "   \xC2\xB7   Limit: " + std::to_string(ov.effective_retrieval_limit) + " hits",
        info.x + 24.0f, info.y + 142.0f, 16, kInk3);

    const float btn_y = info.y + info.h + 22.0f;
    const float btn_w = (a.w - gap) * 0.5f;
    const char * labels[2] = { "Consolidate summaries now", "Refresh overview" };
    for (int i = 0; i < 2; ++i) {
        const bool focus = mem_.in_list && mem_overview_action_ == i;
        l.bordered_rect({ a.x + (float) i * (btn_w + gap), btn_y, btn_w, 64.0f }, 12,
                        focus ? kRaised : kSurface, focus ? 2.0f : 1.0f, focus ? kCyan : kHair);
        put(l, f.semibold, labels[i], a.x + (float) i * (btn_w + gap) + btn_w * 0.5f, btn_y + 40.0f,
            20, focus ? kInk : kInk2, gfx::Align::center);
    }
}

void Dashboard::draw_memory_personal(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    // Sub-tab bar: General / Game (L2/R2).
    const char * tabs[2] = { "General", "Game" };
    for (int i = 0; i < 2; ++i) {
        const bool on = (mem_.personal_tab == i);
        const Rect chip{ a.x + (float) i * 190.0f, a.y, 176.0f, 44.0f };
        l.bordered_rect(chip, 10, on ? kRaised : kSurface, on ? 1.8f : 1.0f, on ? kCyan : kHair);
        put(l, f.semibold, tabs[i], chip.cx(), chip.y + 29.0f, 19, on ? kCyan : kInk2, gfx::Align::center);
    }
    const std::string meta =
        mem_.personal_tab == (int) orbit_ui::PersonalSubTab::Game
            ? (orbit_.active_game_id.empty() ? "No active game" : ("Scoped to " + orbit_.active_game_id))
            : "Cross-game personal notes";
    put(l, f.mono, meta, a.x + a.w - 4.0f, a.y + 29.0f, 16, kInk3, gfx::Align::right);

    const float list_top = a.y + 64.0f;
    const auto & page = mem_personal_page_;
    if (page.items.empty()) {
        const Rect empty{ a.x, list_top, a.w, 240.0f };
        l.bordered_rect(empty, 18, kSurface, 1.5f, kHair);
        const bool no_game = (mem_.personal_tab == (int) orbit_ui::PersonalSubTab::Game &&
                              orbit_.active_game_id.empty());
        put(l, f.semibold,
            no_game ? "No active game selected"
                    : (page.status == orbit::ps5::MemoryUiStatus::StorageUnavailable ? "Storage unavailable"
                                                                                     : "No saved memories here"),
            empty.cx(), empty.y + 92.0f, 26, kInk, gfx::Align::center);
        put(l, f.regular,
            page.message.empty()
                ? (no_game ? "Select a game in Library to view or save game-scoped memories."
                           : "Press Square to save a new personal memory locally.")
                : page.message,
            empty.cx(), empty.y + 136.0f, 19, kInk2, gfx::Align::center);
        return;
    }

    const int count = (int) page.items.size();
    const int shown = std::min(kVisibleRows - 1, count);
    for (int i = 0; i < shown; ++i) {
        const auto & r = page.items[(size_t) i];
        const float y = list_top + (float) i * kRowPitch;
        const bool focus = mem_.in_list && (i == mem_.cursor);
        l.bordered_rect({ a.x, y, a.w, kRowH }, 14, focus ? kRaised : kSurface,
                        focus ? 2.0f : 1.0f, focus ? kCyan : kHair);
        if (r.pinned) {
            l.rounded_rect({ a.x + 16.0f, y + 18.0f, 4.0f, kRowH - 36.0f }, 2, kCyan);
        }
        put(l, f.regular, f.regular.font->fit(r.text, 22, a.w - 300.0f),
            a.x + 34.0f, y + 36.0f, 22, focus ? kInk : kInk2);
        std::string sub = (r.pinned ? "PINNED  \xC2\xB7  " : "") +
                          std::string("imp ") + orbit_ui::format_importance(r.importance) +
                          "  \xC2\xB7  " + orbit_ui::format_memory_timestamp_ms(r.updated_at_ms > 0 ? r.updated_at_ms : r.created_at_ms);
        put(l, f.mono, sub, a.x + 34.0f, y + 63.0f, 15, r.pinned ? kCyan : kInk3);
        put(l, f.mono,
            r.scope == orbit::MemoryScope::Game ? r.game_id : (r.category.empty() ? "general" : r.category),
            a.x + a.w - 24.0f, y + 48.0f, 15, kInk3, gfx::Align::right);
    }

    const std::size_t page_num = (mem_.page_size > 0 ? (page.offset / mem_.page_size) : 0) + 1;
    const std::size_t pages = std::max<std::size_t>(1, (page.total_count + std::max<std::size_t>(1, mem_.page_size) - 1) / std::max<std::size_t>(1, mem_.page_size));
    put(l, f.mono,
        "Page " + std::to_string(page_num) + " / " + std::to_string(pages) +
            "  (" + std::to_string(page.total_count) + " total)",
        a.x + a.w - 4.0f, a.y + a.h - 10.0f, 16, kInk3, gfx::Align::right);
}

void Dashboard::draw_memory_episodic(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const char * tabs[3] = { "Active", "Archive", "Summaries" };
    for (int i = 0; i < 3; ++i) {
        const bool on = (mem_.episodic_tab == i);
        const Rect chip{ a.x + (float) i * 168.0f, a.y, 156.0f, 44.0f };
        l.bordered_rect(chip, 10, on ? kRaised : kSurface, on ? 1.8f : 1.0f, on ? kCyan : kHair);
        put(l, f.semibold, tabs[i], chip.cx(), chip.y + 29.0f, 18, on ? kCyan : kInk2, gfx::Align::center);
    }
    if (mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries) {
        put(l, f.mono,
            std::string("Filter: ") + orbit_ui::summary_category_filter_label(mem_.summary_filter_idx) +
                "  (Triangle)",
            a.x + a.w - 4.0f, a.y + 29.0f, 16, kCyan, gfx::Align::right);
    } else if (mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Archive) {
        put(l, f.mono,
            std::to_string(mem_archive_segments_.size()) + " archive segments (paged)",
            a.x + a.w - 4.0f, a.y + 29.0f, 16, kInk3, gfx::Align::right);
    } else {
        put(l, f.mono, "Active conversation transcript", a.x + a.w - 4.0f, a.y + 29.0f, 16, kInk3, gfx::Align::right);
    }

    const float list_top = a.y + 64.0f;
    if (mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries) {
        const auto & page = mem_summaries_page_;
        if (page.items.empty()) {
            const Rect empty{ a.x, list_top, a.w, 240.0f };
            l.bordered_rect(empty, 18, kSurface, 1.5f, kHair);
            put(l, f.semibold, "No consolidated summaries", empty.cx(), empty.y + 92.0f, 26, kInk, gfx::Align::center);
            put(l, f.regular,
                page.message.empty() ? "Run consolidation from Overview to generate offline summaries."
                                     : page.message,
                empty.cx(), empty.y + 136.0f, 19, kInk2, gfx::Align::center);
            return;
        }
        const int shown = std::min(kVisibleRows - 1, (int) page.items.size());
        for (int i = 0; i < shown; ++i) {
            const auto & s = page.items[(size_t) i];
            const float y = list_top + (float) i * kRowPitch;
            const bool focus = mem_.in_list && (i == mem_.cursor);
            l.bordered_rect({ a.x, y, a.w, kRowH }, 14, focus ? kRaised : kSurface,
                            focus ? 2.0f : 1.0f,
                            focus ? kCyan : (s.is_superseded ? kAmber.with_alpha(0.45f) : kHair));
            put(l, f.regular, f.regular.font->fit(s.text, 21, a.w - 300.0f),
                a.x + 24.0f, y + 36.0f, 21, s.is_superseded ? kInk2 : (focus ? kInk : kInk2));
            std::string sub = std::string(orbit::to_string(s.category)) +
                              "  \xC2\xB7  v" + std::to_string(s.consolidation_version) +
                              "  \xC2\xB7  " + std::to_string(s.source_message_ids.size()) + " src" +
                              "  \xC2\xB7  " + orbit_ui::format_memory_timestamp_ms(s.updated_at_ms > 0 ? s.updated_at_ms : s.created_at_ms);
            put(l, f.mono, sub, a.x + 24.0f, y + 63.0f, 15, kInk3);
            put(l, f.mono, s.is_superseded ? "SUPERSEDED" : "CURRENT",
                a.x + a.w - 24.0f, y + 48.0f, 15, s.is_superseded ? kAmber : kGreen, gfx::Align::right);
        }
        const std::size_t pages = std::max<std::size_t>(1, (page.total_count + std::max<std::size_t>(1, mem_.page_size) - 1) / std::max<std::size_t>(1, mem_.page_size));
        const std::size_t page_num = (mem_.page_size > 0 ? (page.offset / mem_.page_size) : 0) + 1;
        put(l, f.mono,
            "Page " + std::to_string(page_num) + " / " + std::to_string(pages) +
                "  (" + std::to_string(page.total_count) + " total)",
            a.x + a.w - 4.0f, a.y + a.h - 10.0f, 16, kInk3, gfx::Align::right);
        return;
    }

    const auto & page = mem_episodic_page_;
    if (page.items.empty()) {
        const Rect empty{ a.x, list_top, a.w, 240.0f };
        l.bordered_rect(empty, 18, kSurface, 1.5f, kHair);
        put(l, f.semibold,
            mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Archive ? "No archived segments" : "No active messages",
            empty.cx(), empty.y + 92.0f, 26, kInk, gfx::Align::center);
        put(l, f.regular, page.message.empty() ? "Nothing recorded for this conversation yet." : page.message,
            empty.cx(), empty.y + 136.0f, 19, kInk2, gfx::Align::center);
        return;
    }
    const int shown = std::min(kVisibleRows - 1, (int) page.items.size());
    for (int i = 0; i < shown; ++i) {
        const auto & m = page.items[(size_t) i];
        const float y = list_top + (float) i * kRowPitch;
        const bool focus = mem_.in_list && (i == mem_.cursor);
        l.bordered_rect({ a.x, y, a.w, kRowH }, 14, focus ? kRaised : kSurface,
                        focus ? 2.0f : 1.0f, focus ? kCyan : kHair);
        const char * role = m.role == orbit::MessageRole::User ? "USER"
                          : m.role == orbit::MessageRole::Assistant ? "ORBIT" : "SYS";
        put(l, f.mono, role, a.x + 22.0f, y + 36.0f, 15, m.role == orbit::MessageRole::User ? kCyan : kBlue);
        put(l, f.regular, f.regular.font->fit(m.content, 21, a.w - 300.0f),
            a.x + 98.0f, y + 36.0f, 21, focus ? kInk : kInk2);
        std::string sub = orbit_ui::format_memory_timestamp_ms(m.timestamp_ms);
        if (m.is_archived && !m.segment_file.empty()) sub += "  \xC2\xB7  " + m.segment_file;
        put(l, f.mono, f.mono.font->fit(sub, 15, a.w - 220.0f), a.x + 98.0f, y + 63.0f, 15, kInk3);
        put(l, f.mono, m.is_archived ? "ARCHIVED" : "ACTIVE",
            a.x + a.w - 24.0f, y + 48.0f, 14, m.is_archived ? kAmber : kGreen, gfx::Align::right);
    }
    const std::size_t pages = std::max<std::size_t>(1, (page.total_count + std::max<std::size_t>(1, mem_.page_size) - 1) / std::max<std::size_t>(1, mem_.page_size));
    const std::size_t page_num = (mem_.page_size > 0 ? (page.offset / mem_.page_size) : 0) + 1;
    put(l, f.mono,
        "Page " + std::to_string(page_num) + " / " + std::to_string(pages) +
            "  (" + std::to_string(page.total_count) + " total)",
        a.x + a.w - 4.0f, a.y + a.h - 10.0f, 16, kInk3, gfx::Align::right);
}

void Dashboard::draw_memory_search_results(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const auto & res = mem_search_result_;
    put(l, f.semibold, "Search: \"" + res.query + "\"", a.x, a.y + 30.0f, 24, kCyan);
    put(l, f.mono,
        std::to_string(res.hits.size()) + " hits" +
            (res.pressure_limited ? "  \xC2\xB7  PRESSURE LIMITED" : ""),
        a.x + a.w - 4.0f, a.y + 29.0f, 16, res.pressure_limited ? kAmber : kInk3, gfx::Align::right);

    const float list_top = a.y + 64.0f;
    if (res.hits.empty()) {
        const Rect empty{ a.x, list_top, a.w, 220.0f };
        l.bordered_rect(empty, 18, kSurface, 1.5f, kHair);
        put(l, f.semibold,
            res.status == orbit::ps5::MemoryUiStatus::PressureLimited ? "Search paused under pressure" : "No results found",
            empty.cx(), empty.y + 86.0f, 26, kInk, gfx::Align::center);
        put(l, f.regular, res.message.empty() ? "No matching records in the active scope." : res.message,
            empty.cx(), empty.y + 128.0f, 19, kInk2, gfx::Align::center);
        return;
    }
    const int shown = std::min(kVisibleRows - 1, (int) res.hits.size());
    for (int i = 0; i < shown; ++i) {
        const auto & h = res.hits[(size_t) i];
        const float y = list_top + (float) i * kRowPitch;
        const bool focus = mem_.in_list && (i == mem_.cursor);
        l.bordered_rect({ a.x, y, a.w, kRowH }, 14, focus ? kRaised : kSurface,
                        focus ? 2.0f : 1.0f, focus ? kCyan : kHair);
        put(l, f.regular, f.regular.font->fit(h.text, 21, a.w - 280.0f),
            a.x + 24.0f, y + 36.0f, 21, focus ? kInk : kInk2);
        std::string badge = h.is_summary ? "SUMMARY"
                          : h.is_message ? (h.is_archived ? "ARCHIVED MSG" : "ACTIVE MSG")
                          : (h.scope == orbit::MemoryScope::Game ? "GAME" : "GENERAL");
        put(l, f.mono, badge + "  \xC2\xB7  " + h.category, a.x + 24.0f, y + 63.0f, 15, kInk3);
        put(l, f.mono, orbit_ui::format_memory_timestamp_ms(h.timestamp_ms),
            a.x + a.w - 24.0f, y + 48.0f, 15, kInk3, gfx::Align::right);
    }
}

void Dashboard::draw_memory_detail(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const Rect card{ a.x, a.y, a.w, 344.0f };
    l.bordered_rect(card, 18, kSurface, 1.5f, kHair);

    if (mem_.section == (int) orbit_ui::MemorySection::Personal &&
        mem_.cursor < (int) mem_personal_page_.items.size()) {
        const auto & r = mem_personal_page_.items[(size_t) mem_.cursor];
        put(l, f.semibold, r.scope == orbit::MemoryScope::Game ? "Game Memory" : "General Memory",
            card.x + 28.0f, card.y + 42.0f, 26, kCyan);
        put(l, f.mono, r.pinned ? "PINNED" : "STANDARD", card.x + card.w - 28.0f, card.y + 40.0f,
            16, r.pinned ? kCyan : kInk3, gfx::Align::right);
        const auto lines = wrap(f.regular, r.text, 22, card.w - 56.0f);
        for (size_t i = 0; i < std::min<size_t>(4, lines.size()); ++i) {
            put(l, f.regular, lines[i], card.x + 28.0f, card.y + 88.0f + (float) i * 32.0f, 22, kInk);
        }
        put(l, f.mono,
            "Importance: " + orbit_ui::format_importance(r.importance) +
                "  \xC2\xB7  Category: " + r.category +
                (r.game_id.empty() ? "" : ("  \xC2\xB7  Game: " + r.game_id)),
            card.x + 28.0f, card.y + 258.0f, 16, kInk2);
        put(l, f.mono,
            "Created: " + orbit_ui::format_memory_timestamp_ms(r.created_at_ms) +
                "  \xC2\xB7  Updated: " + orbit_ui::format_memory_timestamp_ms(r.updated_at_ms),
            card.x + 28.0f, card.y + 292.0f, 16, kInk3);
        put(l, f.mono, "ID: " + r.id + "  \xC2\xB7  Source: " + std::string(orbit::to_string(r.source)),
            card.x + 28.0f, card.y + 322.0f, 14, kInk3);

        const char * acts[4] = { "Edit text", r.pinned ? "Unpin memory" : "Pin memory",
                                 "Add new memory", "Delete memory" };
        for (int i = 0; i < 4; ++i) {
            const float y = a.y + 370.0f + (float) i * 64.0f;
            const bool focus = (mem_detail_action_ == i);
            l.bordered_rect({ a.x, y, a.w, 54.0f }, 12, focus ? kRaised : kSurface,
                            focus ? 2.0f : 1.0f, focus ? (i == 3 ? kRed : kCyan) : kHair);
            put(l, f.semibold, acts[i], a.x + 28.0f, y + 35.0f, 20, i == 3 ? kRed : (focus ? kInk : kInk2));
        }
        return;
    }

    if (mem_.section == (int) orbit_ui::MemorySection::Episodic &&
        mem_.episodic_tab == (int) orbit_ui::EpisodicSubTab::Summaries &&
        mem_.cursor < (int) mem_summaries_page_.items.size()) {
        const auto & s = mem_summaries_page_.items[(size_t) mem_.cursor];
        put(l, f.semibold, std::string("Summary \xC2\xB7 ") + orbit::to_string(s.category),
            card.x + 28.0f, card.y + 42.0f, 24, kCyan);
        put(l, f.mono,
            (s.is_superseded ? "SUPERSEDED" : "CURRENT") + std::string("  \xC2\xB7  v") +
                std::to_string(s.consolidation_version),
            card.x + card.w - 28.0f, card.y + 40.0f, 16, s.is_superseded ? kAmber : kGreen, gfx::Align::right);
        const auto lines = wrap(f.regular, s.text, 20, card.w - 56.0f);
        for (size_t i = 0; i < std::min<size_t>(3, lines.size()); ++i) {
            put(l, f.regular, lines[i], card.x + 28.0f, card.y + 84.0f + (float) i * 28.0f, 20, kInk);
        }
        std::string prov = "Conv: " + s.conversation_id +
                           (s.game_id.empty() ? "" : ("  \xC2\xB7  Game: " + s.game_id)) +
                           "  \xC2\xB7  Created: " + orbit_ui::format_memory_timestamp_ms(s.created_at_ms);
        put(l, f.mono, f.mono.font->fit(prov, 15, card.w - 56.0f), card.x + 28.0f, card.y + 186.0f, 15, kInk2);
        if (!s.supersedes_id.empty() || !s.superseded_by_id.empty()) {
            std::string link = !s.supersedes_id.empty() ? ("Supersedes: " + s.supersedes_id) : "";
            if (!s.superseded_by_id.empty()) {
                if (!link.empty()) link += "  \xC2\xB7  ";
                link += "Superseded by: " + s.superseded_by_id;
            }
            put(l, f.mono, f.mono.font->fit(link, 14, card.w - 56.0f), card.x + 28.0f, card.y + 214.0f, 14, kAmber);
        }
        put(l, f.semibold, "SUPPORTING SOURCE MESSAGES (" + std::to_string(s.source_message_ids.size()) + ")",
            card.x + 28.0f, card.y + 248.0f, 14, kInk3);
        const std::size_t show_src = std::min<std::size_t>(3, s.supporting_messages.size());
        for (std::size_t i = 0; i < show_src; ++i) {
            const auto & src = s.supporting_messages[i];
            std::string line = (src.found ? (src.is_archived ? "[ARCH] " : "[ACT] ") : "[MISSING] ") +
                               src.message_id + ": " + src.preview;
            put(l, f.mono, f.mono.font->fit(line, 14, card.w - 56.0f),
                card.x + 28.0f, card.y + 276.0f + (float) i * 24.0f, 14, src.found ? kInk2 : kAmber);
        }

        const char * acts[3] = { "Delete summary (keeps source messages)",
                                 "Cycle summary category filter",
                                 "Delete conversation (Unavailable)" };
        for (int i = 0; i < 3; ++i) {
            const float y = a.y + 370.0f + (float) i * 64.0f;
            const bool focus = (mem_detail_action_ == i);
            l.bordered_rect({ a.x, y, a.w, 54.0f }, 12, focus ? kRaised : kSurface,
                            focus ? 2.0f : 1.0f, focus ? (i == 0 ? kRed : kCyan) : kHair);
            put(l, f.semibold, acts[i], a.x + 28.0f, y + 35.0f, 20,
                i == 2 ? kInk3 : (i == 0 ? kRed : (focus ? kInk : kInk2)));
        }
        return;
    }

    if (mem_.section == (int) orbit_ui::MemorySection::Episodic &&
        mem_.cursor < (int) mem_episodic_page_.items.size()) {
        const auto & m = mem_episodic_page_.items[(size_t) mem_.cursor];
        put(l, f.semibold, m.is_archived ? "Archived Episodic Message" : "Active Episodic Message",
            card.x + 28.0f, card.y + 42.0f, 25, m.is_archived ? kAmber : kCyan);
        const auto lines = wrap(f.regular, m.content, 20, card.w - 56.0f);
        for (size_t i = 0; i < std::min<size_t>(5, lines.size()); ++i) {
            put(l, f.regular, lines[i], card.x + 28.0f, card.y + 88.0f + (float) i * 30.0f, 20, kInk);
        }
        put(l, f.mono,
            "ID: " + m.message_id + "  \xC2\xB7  Conv: " + m.conversation_id +
                "  \xC2\xB7  " + orbit_ui::format_memory_timestamp_ms(m.timestamp_ms),
            card.x + 28.0f, card.y + 278.0f, 15, kInk2);
        if (!m.segment_file.empty()) {
            put(l, f.mono, "Segment: " + m.segment_file, card.x + 28.0f, card.y + 308.0f, 15, kInk3);
        }
        const char * acts[2] = { "Delete message & invalidate dependent summaries",
                                 "Delete conversation (Unavailable)" };
        for (int i = 0; i < 2; ++i) {
            const float y = a.y + 370.0f + (float) i * 64.0f;
            const bool focus = (mem_detail_action_ == i);
            l.bordered_rect({ a.x, y, a.w, 54.0f }, 12, focus ? kRaised : kSurface,
                            focus ? 2.0f : 1.0f, focus ? (i == 0 ? kRed : kCyan) : kHair);
            put(l, f.semibold, acts[i], a.x + 28.0f, y + 35.0f, 20,
                i == 1 ? kInk3 : (i == 0 ? kRed : (focus ? kInk : kInk2)));
        }
    }
}

void Dashboard::draw_memory_diagnostics(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const auto & d = orbit_.memory_diagnostics;
    const Rect card{ a.x, a.y, a.w, 590.0f };
    l.bordered_rect(card, 18, kSurface, 1.5f, kHair);
    put(l, f.semibold, "STORAGE & DIAGNOSTICS", card.x + 28.0f, card.y + 38.0f, 16, kInk3);
    put(l, f.mono, orbit_ui::memory_ui_status_label(d.status), card.x + card.w - 28.0f, card.y + 38.0f,
        16, (d.status == orbit::ps5::MemoryUiStatus::StorageUnavailable ||
             d.status == orbit::ps5::MemoryUiStatus::CorruptRecord) ? kAmber : kGreen,
        gfx::Align::right);

    const std::pair<const char *, std::string> rows[] = {
        { "Storage root", d.storage_root.empty() ? "Unavailable" : d.storage_root },
        { "Schema version", d.schema_version > 0 ? std::to_string(d.schema_version) : "Unavailable" },
        { "Personal counts", std::to_string(d.general_records) + " general  \xC2\xB7  " +
                                 std::to_string(d.game_records_total) + " game (" +
                                 std::to_string(d.game_files) + " files)" },
        { "Episodic counts", std::to_string(d.active_episodic_messages) + " active  \xC2\xB7  " +
                                 std::to_string(d.archived_episodic_messages) + " archived  \xC2\xB7  " +
                                 std::to_string(d.archive_segments) + " segments" },
        { "Consolidated summaries", std::to_string(d.episodic_summaries) },
        { "Storage usage", orbit_ui::format_memory_bytes_or_unavailable(d.storage_bytes, d.storage_bytes_measured) },
        { "Last consolidation", orbit_ui::format_memory_timestamp_ms(d.last_consolidation_ms) },
        { "Last compaction", orbit_ui::format_memory_timestamp_ms(d.last_compaction_ms) },
        { "Writable / mode", (d.writable ? "Writable" : "Read-only / Unavailable") +
                                 std::string(d.memory_only_mode ? "  (Memory-only fallback)" : "") },
        { "Recovery / quarantine", "Backup recovered: " + std::string(d.recovered_from_backup ? "Yes" : "No") +
                                       "  \xC2\xB7  Quarantined: " + std::to_string(d.quarantined_files) +
                                       "  \xC2\xB7  Corrupt: " + std::to_string(d.corrupt_files_detected) +
                                       "  \xC2\xB7  Orphaned tmp: " + std::to_string(d.orphaned_temp_files) },
        { "Pressure & budgets", std::string(orbit::to_string(d.pressure_level)) +
                                    "  \xC2\xB7  Cache budget: " + orbit_ui::format_storage_bytes(d.cache_budget_bytes) +
                                    "  \xC2\xB7  Search cap: " + orbit_ui::format_storage_bytes(d.search_buffer_budget_bytes) },
        { "Conversation deletion", d.conversation_deletion_status },
    };

    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
        const float y = card.y + 82.0f + (float) i * 40.0f;
        put(l, f.regular, rows[i].first, card.x + 28.0f, y, 18, kInk3);
        put(l, f.mono, f.mono.font->fit(rows[i].second, 17, card.w - 310.0f),
            card.x + 280.0f, y, 17, kInk);
    }
}

void Dashboard::draw_memory_dialog(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const Rect r{ 960.0f - 480.0f, 540.0f - 190.0f, 960.0f, 380.0f };
    sheet(l, r);
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 22;
    layout.cy = r.y + r.h - 56.0f;

    const char * title = "Delete memory record?";
    const char * line1 = "";
    const char * line2 = "";
    Color title_col = kRed;
    switch (mem_.confirm_kind) {
        case orbit_ui::MemoryDeleteTargetKind::GeneralRecord:
            title = "Delete general personal memory?";
            line1 = "Removes only this General memory record.";
            line2 = "Game memories and chat history stay untouched.";
            break;
        case orbit_ui::MemoryDeleteTargetKind::GameRecord:
            title = "Delete game-scoped memory?";
            line1 = "Scoped strictly to this active game ID.";
            line2 = "General memories and other games stay untouched.";
            break;
        case orbit_ui::MemoryDeleteTargetKind::EpisodicSummary:
            title = "Delete consolidated summary?";
            line1 = "Raw source messages are preserved and will NOT be deleted.";
            line2 = "You can rebuild summaries later from the source transcript.";
            break;
        case orbit_ui::MemoryDeleteTargetKind::EpisodicMessage:
            title = "Delete episodic source message?";
            line1 = "Deletes this message from the conversation transcript.";
            line2 = "Dependent summaries citing it will be invalidated and rebuilt.";
            break;
        case orbit_ui::MemoryDeleteTargetKind::ConversationUnsupported:
            title = "Conversation deletion unavailable";
            line1 = "Full conversation deletion is not supported by the current store interface.";
            line2 = "No files will be modified or deleted.";
            title_col = kAmber;
            break;
        default:
            break;
    }

    put(l, f.semibold, title, r.x + 48.0f, r.y + 72.0f, 30, title_col);
    put(l, f.regular, f.regular.font->fit(mem_.confirm_label, 22, r.w - 96.0f),
        r.x + 48.0f, r.y + 126.0f, 22, kInk);
    std::string scope_meta = "Scope: " + std::string(orbit::to_string(mem_.confirm_scope));
    if (!mem_.confirm_game_id.empty()) scope_meta += "  \xC2\xB7  Game: " + mem_.confirm_game_id;
    if (!mem_.confirm_conversation_id.empty()) scope_meta += "  \xC2\xB7  Conv: " + mem_.confirm_conversation_id;
    put(l, f.mono, f.mono.font->fit(scope_meta, 16, r.w - 96.0f), r.x + 48.0f, r.y + 162.0f, 16, kCyan);
    put(l, f.regular, line1, r.x + 48.0f, r.y + 214.0f, 20, kInk2);
    put(l, f.regular, line2, r.x + 48.0f, r.y + 248.0f, 20, kInk3);

    const ui::Hint h[] = { { ui::Button::circle, "Cancel" },
                           { ui::Button::cross,
                             mem_.confirm_kind == orbit_ui::MemoryDeleteTargetKind::ConversationUnsupported
                                 ? "OK"
                                 : "Confirm delete" } };
    ui::GlyphStyle st = ui::GlyphStyle::dark();
    st.label = kInk2;
    ui::draw_hints(l, f, st, h, 2, r.x + r.w - 48.0f, true, layout);
}

// ---- drawing: Models ------------------------------------------------------------------

void Dashboard::draw_models(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    if (section_ == kGameLibrary && in_list_) {
        draw_library(l);
        return;
    }
    put(l, f.semibold, "Models", kLeft, kTitleY, 44, kInk);

    // The highlight: on a section, or on a row of the list.
    const float hx = in_list_ ? kListX : kLeft - 20;
    const float hw = in_list_ ? kRight - kListX : kRailW;
    const float hh = in_list_ ? kRowH : kRailH;
    l.rounded_rect({ hx, rows_y_.value, hw, hh }, 14, kRaised);

    for (int i = 0; i < kSections; ++i) {
        const float y = kListY + kRailPitch * (float) i;
        const bool on = i == section_;
        if (on) {
            l.rounded_rect({ kLeft - 20, y + 16, 4, kRailH - 32 }, 2, kBlue);
        }
        put(l, f.regular, kSectionNames[i], kLeft, y + 42, 26, on ? kInk : kInk2);
        std::string count;
        if (i == kLocal) {
            count = std::to_string(live_.models.size());
        } else if (i == kGameLibrary) {
            count = std::to_string(orbit_.games_count);
        } else if (i == kDownloads && !market_.downloads.empty()) {
            int active = 0;
            for (const auto & d : market_.downloads) {
                active += d.state != DownloadState::done;
            }
            count = active ? std::to_string(active) : "";
        }
        put(l, f.regular, count, kLeft + kRailW - 44, y + 42, 22, kInk3, gfx::Align::right);
    }

    const Rect area{ kListX, kListY, kRight - kListX, kDockY - 40 - kListY };
    switch (section_) {
        case kLocal: draw_local(l, area); break;
        case kSuggested: draw_suggested(l, area); break;
        case kSearch: draw_market(l, area); break;
        case kGameLibrary:
            put(l, f.semibold, "Game Library", area.x + 24, area.y + 42, 28, kInk);
            put(l, f.regular,
                std::to_string(orbit_.games_count) + " installed game pack(s)  \xC2\xB7  " +
                    std::to_string(orbit_.inbox_packs.size()) + " inbox pack(s)",
                area.x + 24, area.y + 82, 21, kInk2);
            put(l, f.regular,
                orbit_.active_game_id.empty()
                    ? "No active game selected. Press Cross or Right to manage games and imports."
                    : ("Active game: " + (orbit_.active_game_title.empty() ? orbit_.active_game_id
                                                                           : orbit_.active_game_title)),
                area.x + 24, area.y + 124, 20, orbit_.active_game_id.empty() ? kInk3 : kCyan);
            break;
        default: draw_downloads(l, area); break;
    }
}

void Dashboard::draw_local(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const int rows = (int) live_.models.size();
    if (rows == 0) {
        put(l, f.regular, "No models yet", a.x + 28, a.y + 46, 30, kInk);
        put(l, f.regular, "Get one from Suggested, or copy a .gguf to /data/ORBIT/models.", a.x + 28, a.y + 90, 22, kInk2);
        return;
    }
    const int first = first_visible(local_cursor_, rows);
    for (int i = first; i < std::min(rows, first + kVisibleRows); ++i) {
        const ModelRow & m = live_.models[(size_t) i];
        const float y = a.y + kRowPitch * (float) (i - first);
        std::string name, build;
        split_name(m.label, &name, &build);
        const float nw = put(l, f.regular, f.regular.font->fit(name, 26, 640), a.x + 28, y + 36, 26, m.fits ? kInk : kInk3);
        put(l, f.regular, build, a.x + 28 + nw + 14, y + 36, 21, kInk3);
        std::string meta = (m.decision.empty() ? "Language" : "Decision") + std::string("    ") + gb(m.size_gib);
        if (m.drive != "Internal storage" && !m.drive.empty()) {
            meta += "    " + m.drive;
        }
        std::string plan = gb_text(m.plan);
        if (plan.rfind("decision model (", 0) == 0 && plan.find("), ") != std::string::npos) {
            plan = plan.substr(plan.find("), ") + 3);  // the kind is said already
        }
        meta += "    " + plan;
        put(l, f.regular, f.regular.font->fit(meta, 20, a.w - 260), a.x + 28, y + 66, 20, kInk3);
        const char * state = m.current ? "Running" : m.fits ? "" : "Too big";
        put(l, f.semibold, state, a.x + a.w - 28, y + 50, 22, m.current ? kBlue : kInk3, gfx::Align::right);
    }
}

void Dashboard::draw_suggested(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const int first = first_visible(suggested_cursor_, kSuggestionCount);
    for (int i = first; i < std::min(kSuggestionCount, first + kVisibleRows); ++i) {
        const Suggestion & s = kSuggestions[i];
        const float y = a.y + kRowPitch * (float) (i - first);
        const float nw = put(l, f.regular, s.name, a.x + 28, y + 36, 26, kInk);
        const double bytes = (double) s.model.bytes + (double) (s.mmproj.file ? s.mmproj.bytes : 0);
        put(l, f.regular, format("%.1f GB", bytes / 1073741824.0), a.x + 28 + nw + 14, y + 36, 21, kInk3);
        std::string about = s.decision ? "Decision" : s.mmproj.file ? "Language, images" : "Language";
        if (s.tps > 0) {
            about += format("    %.0f tokens a second here", s.tps);
        }
        about += std::string("    ") + s.about;
        put(l, f.regular, f.regular.font->fit(about, 20, a.w - 260), a.x + 28, y + 66, 20, kInk3);
        // On the console already, on its way, or ready to get.
        std::string state;
        Color c = kInk3;
        for (const auto & m : live_.models) {
            if (m.label + ".gguf" == local_name(s.model)) {
                state = m.current ? "Running" : "On this PS5";
                c = m.current ? kBlue : kInk3;
            }
        }
        for (const auto & d : market_.downloads) {
            if (state.empty() && d.repo == s.repo && d.file == s.model.file && d.state != DownloadState::done) {
                state = d.bytes ? format("%.0f%%", 100.0 * (double) d.done / (double) d.bytes) : "Waiting";
                c = kInk2;
            }
        }
        if (state.empty() && in_list_ && i == suggested_cursor_) {
            state = "Get";
            c = kBlue;
        }
        put(l, f.semibold, state, a.x + a.w - 28, y + 50, 22, c, gfx::Align::right);
    }
}

void Dashboard::draw_market(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    // The searches, as tabs.
    float x = a.x + 28;
    for (int i = 0; i < kMarketChipCount; ++i) {
        const bool on = i == market_chip_;
        const float w = put(l, f.regular, kMarketChips[i], x, a.y + 34, 22, on ? kInk : kInk3);
        if (on) {
            l.rounded_rect({ x, a.y + 48, w, 3 }, 1.5f, kBlue);
        }
        x += w + 36;
    }
    put(l, f.regular, market_.busy ? "Searching" : market_.status, a.x + a.w - 28, a.y + 34, 20, kInk3, gfx::Align::right);
    const float top = a.y + 72;
    const int repos = (int) market_.repos.size();
    const MarketRepo * open = market_.open >= 0 && market_.open < repos ? &market_.repos[(size_t) market_.open] : nullptr;
    if (!market_files_) {
        const int first = first_visible(market_repo_, repos);
        for (int i = first; i < std::min(repos, first + kVisibleRows); ++i) {
            const MarketRepo & r = market_.repos[(size_t) i];
            const float y = top + kRowPitch * (float) (i - first);
            const size_t slash = r.id.find('/');
            put(l, f.regular, f.regular.font->fit(slash == std::string::npos ? r.id : r.id.substr(slash + 1), 26, a.w - 300), a.x + 28,
                 y + 36, 26, kInk);
            put(l, f.regular, (slash == std::string::npos ? std::string() : r.id.substr(0, slash)) + "    " +
                                   thousands(r.downloads) + " downloads", a.x + 28, y + 66, 20, kInk3);
        }
        if (repos == 0 && !market_.busy) {
            put(l, f.regular, "Nothing found", a.x + 28, top + 46, 26, kInk2);
        }
        return;
    }
    if (!open) {
        return;
    }
    put(l, f.regular, open->id, a.x + a.w - 28, top - 4, 20, kInk2, gfx::Align::right);
    const int files = (int) open->files.size();
    const int first = first_visible(market_file_, files);
    for (int i = first; i < std::min(files, first + kVisibleRows); ++i) {
        const MarketFile & m = open->files[(size_t) i];
        const float y = top + kRowPitch * (float) (i - first);
        put(l, f.regular, f.regular.font->fit(m.name, 26, a.w - 300), a.x + 28, y + 36, 26, m.fits == 0 ? kInk3 : kInk);
        const std::string plan = m.checking  ? "Reading its header"
                                 : m.fits == -1 ? (input_mode_ == InputMode::keyboard_mouse
                                                       ? "Press X or middle-click to check whether it fits"
                                                       : "Square checks whether it fits")
                                                : m.plan;
        put(l, f.regular, f.regular.font->fit(format("%.1f GB", (m.total_bytes ? m.total_bytes : m.bytes) / 1073741824.0) + "    " + gb_text(plan), 20, a.w - 300), a.x + 28, y + 66,
             20, kInk3);
        const bool incomplete = m.split_parts_total > 0 && m.split_parts_found < m.split_parts_total;
        put(l, f.semibold, m.fits == 1 ? "Fits" : m.fits == 0 ? (incomplete ? "Incomplete" : "Too big") : "", a.x + a.w - 28, y + 50, 22,
             m.fits == 1 ? kInk2 : kInk3, gfx::Align::right);
    }
}

void Dashboard::draw_downloads(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    const int rows = (int) market_.downloads.size();
    if (rows == 0) {
        put(l, f.regular, "No downloads", a.x + 28, a.y + 46, 30, kInk);
        put(l, f.regular, "Models you get from Suggested or Search wait here until they are saved.", a.x + 28, a.y + 90, 22, kInk2);
        return;
    }
    const int first = first_visible(dl_cursor_, rows);
    for (int i = first; i < std::min(rows, first + kVisibleRows); ++i) {
        const Download & d = market_.downloads[(size_t) i];
        const float y = a.y + kRowPitch * (float) (i - first);
        put(l, f.regular, f.regular.font->fit(d.file, 26, a.w - 320), a.x + 28, y + 34, 26,
             d.state == DownloadState::done ? kInk2 : kInk);
        const bool fault = d.state == DownloadState::failed;
        put(l, f.regular, f.regular.font->fit(download_line(d), 20, a.w - 320), a.x + 28, y + 64, 20, fault ? kRed : kInk3);
        const char * state = d.state == DownloadState::running ? "" : d.state == DownloadState::paused ? "Paused"
                           : d.state == DownloadState::failed ? "Failed" : d.state == DownloadState::done ? "Saved"
                           : d.state == DownloadState::retrying ? "Retrying" : "Waiting";
        if (d.state == DownloadState::running && d.bytes) {
            const float share = (float) ((double) d.done / (double) d.bytes);
            meter(l, a.x + a.w - 248, y + 42, 220, share, kBlue);
        } else {
            put(l, f.semibold, state, a.x + a.w - 28, y + 50, 22, fault ? kRed : kInk3, gfx::Align::right);
        }
    }
}

// ---- drawing: API -----------------------------------------------------------------

void Dashboard::draw_api(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const bool decision = !live_.decision.empty();
    const bool loaded = !live_.model_label.empty();
    put(l, f.semibold, "API", kLeft, kTitleY, 44, kInk);
    const std::string base = live_.address.empty() ? std::string("http://<PS5 address>:8081") : "http://" + live_.address;
    put(l, f.regular, "Base address", kLeft, 262, 24, kInk2);
    put(l, f.regular, base + "/v1", kLeft, 316, 44, kInk);
    const std::string & key = settings_.api_key;
    put(l, f.regular, key.empty() ? "Any device on this network can call it, with any model name: the loaded one answers."
                                  : "Any model name works, the loaded one answers. Every request needs this API key:",
         kLeft, 360, 22, kInk3);
    put(l, f.mono, key, kLeft, 402, 26, kInk);

    struct Ep { const char * method; const char * path; const char * about; bool decision; };
    const Ep all[] = {
        { "POST", "/v1/chat/completions", "OpenAI chat, streaming and tools", false },
        { "POST", "/v1/responses", "OpenAI Responses, for Codex and the Agents SDK", false },
        { "POST", "/v1/messages", "Anthropic Messages, for Claude Code and its SDKs", false },
        { "POST", "/v1/completions", "Plain text completion", false },
        { "POST", "/v1/systemone", "TypeSafe decisions: choice, score and yes-or-no questions", true },
        { "GET", "/v1/models", "The loaded model", false },
        { "GET", "/health", "Ready or loading", false },
    };
    float y = 452;
    for (const auto & e : all) {
        const bool here = loaded && (e.decision == decision || std::string(e.method) == "GET");
        put(l, f.mono, e.method, kLeft, y, 24, kInk3);
        put(l, f.mono, e.path, kLeft + 96, y, 24, here ? kInk : kInk3);
        put(l, f.regular, e.about, kLeft + 96, y + 34, 20, here ? kInk2 : kInk3);
        y += 72;
    }

    // An example for what is loaded, in a quiet panel.
    const Rect p{ 1000, 236, kRight - 1000, 688 };
    l.rounded_rect(p, 24, kSurface);
    put(l, f.regular, "Try it", p.x + 48, p.y + 68, 24, kInk2);
    std::vector<std::string> code;
    if (decision) {
        code = { "curl " + base + "/v1/systemone \\", "  -H 'Content-Type: application/json' \\", "  -d '{", "    \"state\": \"Refund me now or I cancel.\",",
                 "    \"questions\": {", "      \"angry\": {", "        \"type\": \"noul\",", "        \"instructions\": \"Is the customer angry?\"",
                 "      }", "    }", "  }'" };
    } else {
        code = { "curl " + base + "/v1/chat/completions \\", "  -H 'Content-Type: application/json' \\", "  -d '{", "    \"messages\": [",
                 "      {\"role\": \"user\",", "       \"content\": \"Hello from my PS5\"}", "    ]", "  }'" };
    }
    if (!key.empty()) {
        code.insert(code.begin() + 1, "  -H 'Authorization: Bearer " + key + "' \\");
    }
    float cy = p.y + 130;
    for (const auto & line : code) {
        put(l, f.mono, f.mono.font->fit(line, 21, p.w - 96), p.x + 48, cy, 21, kInk);
        cy += 34;
    }
    l.line(p.x + 48, p.y + p.h - 150, p.x + p.w - 48, p.y + p.h - 150, 1.5f, kHair);
    put(l, f.regular, decision ? "Ollaya and TypeSafe clients:" : "OpenAI SDKs:", p.x + 48, p.y + p.h - 100, 22, kInk2);
    put(l, f.mono, decision ? "base_url=" + base : "base_url=" + base + "/v1", p.x + 48 + (decision ? 300 : 170), p.y + p.h - 100, 21, kInk);
    put(l, f.regular, decision ? "" : "Claude Code:", p.x + 48, p.y + p.h - 56, 22, kInk2);
    put(l, f.mono, decision ? "" : "ANTHROPIC_BASE_URL=" + base, p.x + 218, p.y + p.h - 56, 21, kInk);
}

// ---- drawing: Console -----------------------------------------------------------------

// Four charts on the left, the instruments' readings now on the right, as a
// car shows its energy page: the line first, the numbers beside it.
void Dashboard::draw_console(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    put(l, f.semibold, "Console", kLeft, kTitleY, 44, kInk);
    const char * ranges[] = { "Last 2 minutes", "Last hour" };
    float rx = 1224;
    for (int i = 1; i >= 0; --i) {
        const bool on = (i == 1) == console_hour_;
        rx -= f.regular.measure(ranges[i], 22);
        const float tw = put(l, f.regular, ranges[i], rx, kTitleY - 8, 22, on ? kInk : kInk3);
        if (on) {
            l.rounded_rect({ rx, kTitleY + 6, tw, 3 }, 1.5f, kBlue);
        }
        rx -= 40;
    }

    struct Chart {
        const char *               name;
        const std::vector<float> & v;
        const char *               unit;
        bool                       share;   // 0..1, shown as a percentage
        bool                       sensor;  // read through ps5-exporter
    };
    const bool hour = console_hour_;
    const Chart charts[] = {
        { "Temperature", hour ? live_.temp_hour : live_.temp_history, "\xC2\xB0" "C", false, true },
        { "Power", hour ? live_.power_hour : live_.power_history, " W", false, true },
        { "GPU", hour ? live_.gpu_hour : live_.gpu_history, "%", true, false },
        { "CPU", hour ? live_.cpu_hour : live_.cpu_history, "%", true, false },
    };
    const float cw = (1224 - kLeft - 32) / 2, ch = (926 - kListY - 32) / 2;
    for (int i = 0; i < 4; ++i) {
        const Chart & c = charts[i];
        const Rect r{ kLeft + (cw + 32) * (float) (i % 2), kListY + (ch + 32) * (float) (i / 2), cw, ch };
        l.rounded_rect(r, 20, kSurface);
        put(l, f.regular, c.name, r.x + 32, r.y + 50, 22, kInk2);
        if (c.v.empty()) {
            put(l, f.regular, hour ? "The first point comes after 30 seconds" : c.sensor ? "Not read" : kDash, r.x + 32,
                r.y + r.h * 0.5f + 8, 22, kInk3);
            if (c.sensor && !hour) {
                put(l, f.regular, "With elfldr running, the app loads ps5-exporter to read it", r.x + 32, r.y + r.h * 0.5f + 44,
                    19, kInk3);
            }
            continue;
        }
        float lo = c.v[0], hi = c.v[0], sum = 0;
        for (float x : c.v) {
            lo = std::min(lo, x);
            hi = std::max(hi, x);
            sum += x;
        }
        const auto show = [&](float x) { return c.share ? format("%.0f%%", 100.0 * x) : format("%.0f", x) + c.unit; };
        put(l, f.regular, show(c.v.back()), r.x + r.w - 32, r.y + 54, 34, kInk, gfx::Align::right);
        // The scale: a share runs 0 to 100%; the rest a little past what was seen, in fives.
        const float pad = std::max(4.0f, (hi - lo) * 0.25f);
        const float bot = c.share ? 0.0f : std::max(0.0f, std::floor((lo - pad) / 5) * 5);
        const float top = c.share ? 1.0f : std::ceil((hi + pad) / 5) * 5;
        const Rect g{ r.x + 100, r.y + 96, r.w - 132, r.h - 96 - 70 };
        for (int k = 0; k < 3; ++k) {
            const float gy = g.y + g.h * (float) k * 0.5f;
            l.line(g.x, gy, g.x + g.w, gy, 1.0f, kHair);
            put(l, f.regular, show(top - (top - bot) * 0.5f * (float) k), g.x - 14, gy + 6, 16, kInk3, gfx::Align::right);
        }
        plot(l, c.v, g, kInk.with_alpha(0.85f), bot, top);
        put(l, f.regular, "Low " + show(lo) + "    Average " + show(sum / (float) c.v.size()) + "    High " + show(hi),
            r.x + 32, r.y + r.h - 26, 19, kInk3);
    }

    // The readings now, as a table.
    const Rect p{ 1264, kListY, kRight - 1264, 926 - kListY };
    l.rounded_rect(p, 24, kSurface);
    put(l, f.regular, "Now", p.x + 40, p.y + 52, 22, kInk2);
    const auto deg = [&](float t) { return t > -100 ? format("%.0f\xC2\xB0" "C", t) : std::string(kDash); };
    float soc_lo = 1000, soc_hi = -1000;
    for (const auto & [name, t] : live_.temps) {
        if (name.rfind("soc", 0) == 0) {
            soc_lo = std::min(soc_lo, t);
            soc_hi = std::max(soc_hi, t);
        }
    }
    std::vector<std::pair<std::string, std::string>> rows = {
        { "SoC", deg(live_.soc_temp) },
        { "CPU", deg(live_.cpu_temp) },
        { "SoC sensors", soc_hi > -100 ? format("%.0f", soc_lo) + " to " + deg(soc_hi) : std::string(kDash) },
        { "Fan", live_.fan >= 0 ? format("%.0f%%", 100.0 * live_.fan) : std::string(kDash) },
        { "", "" },
        { "Power", live_.soc_power_w > 0 ? format("%.0f W", live_.soc_power_w) : std::string(kDash) },
        { "Energy since start", format("%.1f Wh", live_.energy_wh) },
        { "CPU clock", live_.cpu_ghz > 0 ? format("%.1f GHz", live_.cpu_ghz) : std::string(kDash) },
        { "", "" },
        { "GPU busy", format("%.0f%%", 100.0 * live_.gpu_busy) },
        { "CPU use", format("%.0f%%", 100.0 * live_.cpu_use) },
        { "Memory", format("%.1f", live_.pool_gib - live_.free_gib) + " of " + gb(live_.pool_gib) },
        { "", "" },
    };
    for (const auto & d : live_.drives) {
        rows.push_back({ d.name, d.total > 0 ? format("%.0f", d.free) + " of " + format("%.0f GB free", d.total) : std::string(kDash) });
    }
    float y = p.y + 104;
    for (const auto & [name, value] : rows) {
        if (name.empty()) {
            l.line(p.x + 40, y - 14, p.x + p.w - 40, y - 14, 1.0f, kHair);
            y += 14;
            continue;
        }
        put(l, f.regular, name, p.x + 40, y, 20, kInk2);
        put(l, f.regular, value, p.x + p.w - 40, y, 20, kInk, gfx::Align::right);
        y += 38;
    }
}

// ---- drawing: Settings ----------------------------------------------------------------

void Dashboard::draw_settings(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    if (settings_view_ == orbit_ui::SettingsSubView::Diagnostics) {
        put(l, f.semibold, "Diagnostics & Logs", kLeft, kTitleY, 44, kInk);
        put(l, f.regular, "Press Circle to return to Settings", kRight, kTitleY - 6, 20, kInk3, gfx::Align::right);
        draw_logs(l, { kLeft, kListY, kRight - kLeft, kDockY - 40 - kListY });
        return;
    }
    put(l, f.semibold, "Settings", kLeft, kTitleY, 44, kInk);
    const bool rows = in_rows_;
    l.rounded_rect({ rows ? kListX : kLeft - 20, rows_y_.value, rows ? kRight - kListX : kRailW, rows ? kRowH : kRailH }, 14,
                   kRaised);
    for (int i = 0; i < kCategoryCount; ++i) {
        const float y = kListY + kRailPitch * (float) i;
        const bool on = i == setting_category_;
        if (on) {
            l.rounded_rect({ kLeft - 20, y + 16, 4, kRailH - 32 }, 2, kBlue);
        }
        put(l, f.regular, kCategories[i].name, kLeft, y + 42, 26, on ? kInk : kInk2);
    }
    const SettingCategory & c = kCategories[setting_category_];
    const int first = first_visible(setting_row_, c.count);
    const int end = std::min(c.count, first + kVisibleRows);
    for (int i = first; i < end; ++i) {
        const SettingRow & r = c.rows[i];
        const float y = kListY + kRowPitch * (float) (i - first);
        std::string row_label = r.label;
        if (r.id == Setting::obs_pause_resume) {
            row_label = orbit_.observation_state == orbit::ObservationState::Paused
                            ? "Resume observation"
                            : "Pause observation";
        }
        put(l, f.regular, row_label, kListX + 28, y + 36, 26, kInk);
        // Dynamic help line for debug report, Observation, and Remote Host rows.
        const bool status = r.id == Setting::debug_report && !report_status_.empty();
        std::string help_text = status ? report_status_ : std::string(r.help);
        Color help_color = status && report_status_.rfind("Failed", 0) == 0 ? kRed : status ? kInk2 : kInk3;
        if (r.id == Setting::obs_status && !orbit_.observation_reason.empty()) {
            help_text = orbit_.observation_reason;
            if (orbit_.observation_memory_limited) {
                help_color = kAmber;
            }
        } else if (r.id == Setting::obs_frames) {
            help_text = "Deduplicated " + std::to_string(orbit_.observation_frames_deduplicated) +
                        "  \xC2\xB7  Scene changes " + std::to_string(orbit_.observation_scene_changes) +
                        "  \xC2\xB7  Events " + std::to_string(orbit_.observation_event_candidates) + " (signal only)";
        } else if (r.id == Setting::remote_status) {
            std::string diag = orbit_.remote_status_message;
            if (!orbit_.remote_last_error_category.empty() && orbit_.remote_last_error_category != "none") {
                diag += "  \xC2\xB7  err: " + orbit_.remote_last_error_category;
            }
            if (orbit_.remote_last_http_status > 0) {
                diag += "  \xC2\xB7  HTTP " + std::to_string(orbit_.remote_last_http_status);
            }
            if (orbit_.remote_last_latency_ms >= 0) {
                diag += "  \xC2\xB7  " + std::to_string(orbit_.remote_last_latency_ms) + " ms";
            }
            if (orbit_.remote_last_usage_reported) {
                diag += "  \xC2\xB7  tok " + std::to_string(orbit_.remote_last_prompt_tokens) + "/" +
                        std::to_string(orbit_.remote_last_completion_tokens);
            }
            diag += "  \xC2\xB7  cancel: off";
            help_text = diag;
            if (orbit_.remote_endpoint_state == orbit::EndpointState::AuthFailed ||
                orbit_.remote_endpoint_state == orbit::EndpointState::ServerError ||
                orbit_.remote_endpoint_state == orbit::EndpointState::ClientError) {
                help_color = kRed;
            } else if (orbit_.remote_endpoint_state == orbit::EndpointState::ModelUnavailable ||
                       orbit_.remote_endpoint_state == orbit::EndpointState::Busy) {
                help_color = kAmber;
            } else if (orbit_.remote_endpoint_state == orbit::EndpointState::Connected) {
                help_color = kGreen;
            }
        } else if (r.id == Setting::remote_api_key && orbit_.remote_api_key_configured) {
            help_text = "Key configured via " + orbit_.remote_api_key_source + " (never shown or logged)";
        } else if ((r.id == Setting::remote_test_conn || r.id == Setting::remote_discover_models) &&
                   orbit_.remote_op_in_flight) {
            help_text = "Remote request in progress...";
            help_color = kCyan;
        } else if (r.id == Setting::remote_host && !orbit_.remote_endpoint_label.empty()) {
            help_text = "Endpoint: " + orbit_.remote_endpoint_label;
        }
        put(l, f.regular, f.regular.font->fit(help_text, 20, kRight - kListX - 240),
             kListX + 28, y + 66, 20, help_color);
        const float cy = y + kRowH * 0.5f;
        if (is_toggle(r.id)) {
            toggle_switch(l, kRight - 28, cy, toggle_value(settings_, r.id));
        } else if (r.id == Setting::remote_enabled) {
            toggle_switch(l, kRight - 28, cy, orbit_.remote_enabled);
        } else if (r.id == Setting::orbit_provider_mode) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : (orbit_.active_provider_mode == orbit::ProviderTargetMode::RemoteLanHost ? kCyan : kInk2);
            put(l, f.regular, orbit_ui::provider_mode_display_label(orbit_.active_provider_mode),
                kRight - 68, y + 50, 24, tc, gfx::Align::right);
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (r.id == Setting::remote_host) {
            const std::string hv = orbit_.remote_host.empty() ? "Not set" : orbit_.remote_host;
            put(l, f.mono, f.mono.font->fit(hv, 21, 360), kRight - 28, y + 50, 21,
                orbit_.remote_host.empty() ? kAmber : kInk2, gfx::Align::right);
        } else if (r.id == Setting::remote_port) {
            put(l, f.mono, std::to_string(orbit_.remote_port), kRight - 28, y + 50, 21, kInk2, gfx::Align::right);
        } else if (r.id == Setting::remote_api_key) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : (orbit_.remote_api_key_configured ? kGreen : kAmber);
            const std::string kv = orbit_.remote_api_key_configured
                                       ? ("Set (" + orbit_.remote_api_key_source + ")")
                                       : "Not set";
            put(l, f.regular, kv, kRight - 68, y + 50, 24, tc, gfx::Align::right);
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (r.id == Setting::remote_model) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : kInk2;
            const std::string mv = orbit_.remote_model.empty()
                                       ? (orbit_.remote_discovered_model.empty()
                                              ? "Auto"
                                              : ("Auto (" + orbit_.remote_discovered_model + ")"))
                                       : orbit_.remote_model;
            put(l, f.regular, f.regular.font->fit(mv, 22, 340), kRight - 68, y + 50, 22, tc, gfx::Align::right);
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (r.id == Setting::remote_status) {
            const Color sc = orbit_.remote_endpoint_state == orbit::EndpointState::Connected ? kGreen
                           : orbit_.remote_endpoint_state == orbit::EndpointState::Connecting ? kCyan
                           : (orbit_.remote_endpoint_state == orbit::EndpointState::AuthFailed ||
                              orbit_.remote_endpoint_state == orbit::EndpointState::ServerError ||
                              orbit_.remote_endpoint_state == orbit::EndpointState::ClientError) ? kRed
                           : (orbit_.remote_endpoint_state == orbit::EndpointState::ModelUnavailable ||
                              orbit_.remote_endpoint_state == orbit::EndpointState::Busy) ? kAmber
                           : kInk3;
            put(l, f.regular, orbit_ui::remote_endpoint_state_label(orbit_.remote_endpoint_state),
                kRight - 28, y + 50, 23, sc, gfx::Align::right);
        } else if (r.id == Setting::remote_test_conn || r.id == Setting::remote_discover_models) {
            const char * label = orbit_.remote_op_in_flight ? "Working..." : "Run";
            put(l, f.regular, label, kRight - 28, y + 50, 22,
                orbit_.remote_op_in_flight ? kCyan : kInk2, gfx::Align::right);
        } else if (r.id == Setting::storage) {
            put(l, f.regular, full_storage_ ? "Full storage, /data/ORBIT" : app_storage_text(live_.drives, app_storage_gib_),
                 kRight - 28, y + 50, 24, in_rows_ && i == setting_row_ ? kInk : kInk2, gfx::Align::right);
        } else if (r.id == Setting::orbit_tone) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : kInk2;
            put(l, f.regular, orbit_ui::tone_display_label(orbit_.tone), kRight - 68, y + 50, 24, tc, gfx::Align::right);
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (r.id == Setting::orbit_spoiler) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : kInk2;
            put(l, f.regular, orbit_ui::spoiler_display_label(orbit_.knowledge_spoiler_level), kRight - 68, y + 50, 24, tc,
                gfx::Align::right);
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (r.id == Setting::exit_hint) {
            put(l, f.mono, "2x Circle on Home", kRight - 28, y + 50, 21, kInk2, gfx::Align::right);
        } else if (r.id == Setting::orbit_endpoint) {
            put(l, f.mono, orbit_.endpoint_label, kRight - 28, y + 50, 21,
                orbit_.server_serving ? kGreen : kAmber, gfx::Align::right);
        } else if (r.id == Setting::orbit_storage) {
            put(l, f.regular,
                orbit_.backend_name + "  \xC2\xB7  " + std::to_string(orbit_.memories.size()) + " mem  \xC2\xB7  " +
                    std::to_string(orbit_.games_count) + " games",
                kRight - 28, y + 50, 22, kInk2, gfx::Align::right);
        } else if (r.id == Setting::obs_status) {
            const Color sc = orbit_.observation_memory_limited ? kAmber
                           : orbit_.observation_state == orbit::ObservationState::Unavailable ? kRed
                           : orbit_.observation_state == orbit::ObservationState::Paused ? kAmber
                           : (orbit_.observation_state == orbit::ObservationState::Observing ||
                              orbit_.observation_state == orbit::ObservationState::Processing) ? kCyan
                           : kInk3;
            put(l, f.regular, orbit::to_string(orbit_.observation_state), kRight - 28, y + 50, 24, sc, gfx::Align::right);
        } else if (r.id == Setting::obs_frames) {
            put(l, f.mono,
                "Recv " + std::to_string(orbit_.observation_frames_received) +
                    "  \xC2\xB7  Proc " + std::to_string(orbit_.observation_frames_processed),
                kRight - 28, y + 50, 21, kInk2, gfx::Align::right);
        } else if (r.id == Setting::obs_timestamps) {
            put(l, f.mono,
                "R: " + orbit_ui::format_observation_timestamp(orbit_.observation_last_received_ms) +
                    "  \xC2\xB7  P: " + orbit_ui::format_observation_timestamp(orbit_.observation_last_processed_ms),
                kRight - 28, y + 50, 20, kInk2, gfx::Align::right);
        } else if (r.id == Setting::obs_interval) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : (orbit_.observation_elevated_pressure ? kAmber : kInk2);
            const std::string iv = std::to_string(orbit_.observation_effective_interval_ms) + " ms" +
                                   (orbit_.observation_elevated_pressure ? " (reduced)" : "");
            put(l, f.regular, iv, kRight - 68, y + 50, 24, tc, gfx::Align::right);
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (!is_action(r.id)) {
            const bool focus = in_rows_ && i == setting_row_;
            const Color tc = focus ? kInk : kInk2;
            put(l, f.regular, setting_text(settings_, r.id, live_.models, live_.drives), kRight - 68, y + 50, 24, tc,
                 gfx::Align::right);
            // A chevron down: X opens a list of the choices.
            l.line(kRight - 44, cy - 4, kRight - 36, cy + 4, 2.4f, tc);
            l.line(kRight - 36, cy + 4, kRight - 28, cy - 4, 2.4f, tc);
        } else if (r.id == Setting::clear_scratch && live_.scratch_gib > 0) {
            put(l, f.regular, format("%.1f GB in it", live_.scratch_gib), kRight - 28, y + 50, 22, kInk2,
                 gfx::Align::right);
        }
    }
    if (c.count > kVisibleRows) {
        const float track = kVisibleRows * kRowPitch - 12.0f;
        const float thumb = track * (float) kVisibleRows / (float) c.count;
        const float frac = (float) first / (float) std::max(1, c.count - kVisibleRows);
        l.rounded_rect({ kRight + 10, kListY + 4, 4, track }, 2, kHair);
        l.rounded_rect({ kRight + 10, kListY + 4 + (track - thumb) * frac, 4, thumb }, 2, kInk3);
    }
}

// A row's choices in a list that drops from it, the one set now ticked.
void Dashboard::draw_picker(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const SettingCategory & c = kCategories[setting_category_];
    const auto all = choices_of(settings_, c.rows[setting_row_].id,
                                live_.models, live_.drives, orbit_);
    const int   n = (int) all.size(), shown = std::min(n, 7);
    const float pitch = 64, w = 700, h = (float) shown * pitch + 24;
    const int   row_first = first_visible(setting_row_, c.count);
    const float below = kListY + kRowPitch * (float) (setting_row_ - row_first) + kRowH + 8;
    const Rect  r{ kRight - w, std::min(below, kDockY - 24 - h), w, h };
    l.shadow({ r.x, r.y + 12, r.w, r.h }, 20, 40, kBlack.with_alpha(0.55f));
    l.rounded_rect({ r.x - 1.5f, r.y - 1.5f, r.w + 3, r.h + 3 }, 21.5f, kHair);
    l.rounded_rect(r, 20, kSurface);
    const int first = std::clamp(picker_cursor_ - shown / 2, 0, std::max(0, n - shown));
    for (int i = first; i < first + shown; ++i) {
        const Choice & c = all[(size_t) i];
        const float y = r.y + 12 + pitch * (float) (i - first);
        if (i == picker_cursor_) {
            l.rounded_rect({ r.x + 10, y, r.w - 20, pitch }, 14, kRaised);
        }
        put(l, f.regular, f.regular.font->fit(c.label, 24, r.w - 330), r.x + 32, y + 41, 24, kInk);
        put(l, f.regular, f.regular.font->fit(c.note, 19, 260), r.x + r.w - 76, y + 40, 19, kInk3, gfx::Align::right);
        if (c.current) {
            const float cx = r.x + r.w - 46, cy = y + pitch * 0.5f;
            l.line(cx - 9, cy, cx - 3, cy + 7, 2.6f, kBlue);
            l.line(cx - 3, cy + 7, cx + 9, cy - 7, 2.6f, kBlue);
        }
    }
    if (n > shown) {
        // How far down the list is, as a thin bar.
        const float track = h - 32, thumb = track * (float) shown / (float) n;
        l.rounded_rect({ r.x + r.w - 8, r.y + 16, 3, track }, 1.5f, kHair);
        l.rounded_rect({ r.x + r.w - 8, r.y + 16 + (track - thumb) * (float) first / (float) (n - shown), 3, thumb }, 1.5f, kInk3);
    }
}

void Dashboard::draw_logs(gfx::DrawList & l, const Rect & a) const {
    const ui::Fonts & f = fonts_;
    float x = a.x + 28;
    const char * tabs[] = { "App", "Server" };
    for (int i = 0; i < 2; ++i) {
        const bool on = (i == 1) == log_llama_;
        const float w = put(l, f.regular, tabs[i], x, a.y + 40, 24, on ? kInk : kInk3);
        if (on) {
            l.rounded_rect({ x, a.y + 54, w, 3 }, 1.5f, kBlue);
        }
        x += w + 36;
    }
    put(l, f.regular, log_errors_ ? "Errors and warnings only" : "Every line", a.x + a.w - 28, a.y + 40, 20, kInk3,
         gfx::Align::right);
    const auto & v = log_view();
    const int last = (int) v.size() - log_scroll_;
    const int first = std::max(0, last - kLogLines);
    float y = a.y + 96;
    for (int i = first; i < last; ++i) {
        const int level = log_level(v[(size_t) i]);
        put(l, f.mono, f.mono.font->fit(v[(size_t) i], 18, a.w - 56), a.x + 28, y, 18,
             level == 2 ? kRed : level == 1 ? kInk : kInk2);
        y += kLogLineH;
    }
    if (v.empty()) {
        put(l, f.regular, "Nothing here yet", a.x + 28, a.y + 120, 24, kInk3);
    }
}

// ---- drawing: dialogs and the busy sheet -------------------------------------------------

void Dashboard::draw_dialogs(gfx::DrawList & l) const {
    if (exit_dialog_) {
        draw_exit_dialog(l);
        return;
    }
    if (storage_dialog_) {
        draw_storage_dialog(l);
        return;
    }
    if (page_ == kSettingsPage && report_dialog_) {
        draw_report_dialog(l);
        return;
    }
    if (page_ == kModelsPage && section_ == kGameLibrary &&
        (lib_.confirm_delete || lib_.confirm_import || lib_.confirm_update)) {
        draw_library_dialog(l);
        return;
    }
    if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Memory && mem_.confirm_delete) {
        draw_memory_dialog(l);
        return;
    }
    if (!(page_ == kModelsPage && (market_confirm_ || market_space_))) {
        return;
    }
    const ui::Fonts & f = fonts_;
    const Rect r{ 960 - 440, 540 - 170, 880, 340 };
    sheet(l, r);
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 22;
    layout.cy = r.y + r.h - 56;
    if (market_confirm_) {
        put(l, f.semibold, "Unload the model first?", r.x + 56, r.y + 86, 34, kInk);
        put(l, f.regular, "The download is faster with the memory free. The model can load again after.", r.x + 56, r.y + 136, 22, kInk2);
        const ui::Hint h[] = { { ui::Button::circle, "Cancel" }, { ui::Button::cross, "Keep it loaded" }, { ui::Button::triangle, "Unload and download" } };
        draw_action_hints(l, h, 3, r.x + r.w - 56, layout);
    } else {
        put(l, f.semibold, "Not enough space there", r.x + 56, r.y + 86, 34, kInk);
        put(l, f.regular, market_dir_.empty() ? "No drive has room for it. Free some space and try again."
                                               : "It fits on " + drive_name(market_dir_) + ".",
             r.x + 56, r.y + 136, 22, kInk2);
        const ui::Hint h[] = { { ui::Button::circle, "Cancel" }, { ui::Button::cross, "Save it there" } };
        draw_action_hints(l, h, market_dir_.empty() ? 1 : 2, r.x + r.w - 56, layout);
    }
}

void Dashboard::draw_exit_dialog(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    l.rounded_rect({ 0, 0, 1920, 1080 }, 0, Color::rgb(0x000000).with_alpha(0.60f));
    const Rect r{ 960 - 410, 540 - 160, 820, 320 };
    sheet(l, r);
    put(l, f.semibold, "Exit ORBIT?", r.x + 56, r.y + 84, 36, kInk);
    put(l, f.regular, "ORBIT will save state, stop local services, and return to the PS5 home screen.",
        r.x + 56, r.y + 136, 21, kInk2);
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 22;
    layout.cy = r.y + r.h - 56;
    const ui::Hint h[] = { { ui::Button::circle, "Stay" }, { ui::Button::cross, "Exit ORBIT" } };
    draw_action_hints(l, h, 2, r.x + r.w - 56, layout);
}

// Full storage closed: the app's own storage, or how to open /data to it.
void Dashboard::update_storage_dialog(const hui::InputFrame & input, ui::Feedback & feedback) {
    (void) feedback;
    if (!storage_howto_) {
        if (input.is_pressed(Action::confirm)) {
            storage_dialog_ = false;
            request_ = { Request::storage_app, "" };
        } else if (input.is_pressed(Action::north)) {
            storage_howto_ = true;
        } else if (input.is_pressed(Action::back)) {
            storage_dialog_ = false;  // asked again at the next start
        }
        return;
    }
    if (input.is_pressed(Action::confirm)) {
        storage_dialog_ = false;
        request_ = { Request::restart, "" };
    } else if (input.is_pressed(Action::back)) {
        storage_howto_ = false;
    }
}

void Dashboard::draw_storage_dialog(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const Rect r{ 960 - 580, 540 - 300, 1160, 600 };
    sheet(l, r);
    const float text_w = r.w - 112;
    float y = r.y + 150;
    const auto para = [&](const std::string & text, Color c) {
        for (const auto & line : wrap(f.regular, text, 23, text_w)) {
            put(l, f.regular, line, r.x + 56, y, 23, c);
            y += 34;
        }
        y += 18;
    };
    std::vector<ui::Hint> h;
    if (!storage_howto_) {
        put(l, f.semibold, "Full storage is closed to ORBIT", r.x + 56, r.y + 86, 34, kInk);
        para("The HEN did not open the console's storage (/data) to the app, so ORBIT cannot keep its models, "
             "settings and logs there.", kInk2);
        para("It can use its own storage instead: up to " + format("%.0f GB", app_storage_gib_) +
             ", enough for one large model or a few small ones. Downloads that do not fit are refused before they start.",
             kInk2);
        para("Or open full storage to it and start again; models saved in the app's storage stay in the library.", kInk3);
        h = { { ui::Button::circle, "Not now" }, { ui::Button::triangle, "How to open it" },
              { ui::Button::cross, "Use the app's storage" } };
    } else {
        put(l, f.semibold, "Open full storage to ORBIT", r.x + 56, r.y + 86, 34, kInk);
        para("OnionHEN: over FTP, add PPSA94700 to exact_title_ids in the [app_jailbreak] section of "
             "/data/OnionHEN/config.ini.", kInk2);
        para("etaHEN opens /data to homebrew before it starts; if it did not, load etaHEN again, up to date.", kInk2);
        para("Other HENs: allow PPSA94700 in their app jailbreak list.", kInk2);
        para("Then start ORBIT again: it asks the HEN for /data at every start.", kInk3);
        h = { { ui::Button::circle, "Back" }, { ui::Button::cross, "Start again" } };
    }
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 22;
    layout.cy = r.y + r.h - 56;
    draw_action_hints(l, h.data(), (int) h.size(), r.x + r.w - 56, layout);
}

// Before the first debug report: what goes in it, and what never does.
void Dashboard::draw_report_dialog(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    const Rect r{ 960 - 560, 540 - 330, 1120, 660 };
    sheet(l, r);
    put(l, f.semibold, "What a debug report holds", r.x + 56, r.y + 86, 34, kInk);
    const char * items[] = {
        "The app's version and the console's system software",
        "Where ORBIT keeps its files, the drives and their free space",
        "The models on this PS5, their plans, and the downloads",
        "Your settings and the server's arguments",
        "The last 256 KiB of app.log and of llama.log",
        "Which payload ports answer on this console (ELF loader, FTP, kernel log, ...)",
    };
    float y = r.y + 150;
    for (const char * it : items) {
        l.circle(r.x + 66, y - 8, 4, kInk3);
        put(l, f.regular, it, r.x + 86, y, 22, kInk2);
        y += 40;
    }
    put(l, f.regular, settings_.report_kernel_log ? "And the last 1 MiB of the kernel log, as you switched on."
                                                   : "Not the kernel log, unless you switch it on below.",
         r.x + 86, y, 22, kInk2);
    y += 56;
    for (const auto & line : wrap(f.regular, "API keys and tokens are taken out. The logs can still name your models and the "
                                             "addresses of the devices that used the server; read the file before you post it.",
                                  22, r.w - 112)) {
        put(l, f.regular, line, r.x + 56, y, 22, kInk3);
        y += 32;
    }
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 22;
    layout.cy = r.y + r.h - 56;
    const ui::Hint h[] = { { ui::Button::circle, "Cancel" }, { ui::Button::cross, "Create the report" } };
    draw_action_hints(l, h, 2, r.x + r.w - 56, layout);
}

// Slow work, often the app restarting for a model: the whole screen, the
// name and what is happening, and a bar that keeps moving so a pause never
// looks like a hang.
void Dashboard::draw_busy(gfx::DrawList & l) const {
    const ui::Fonts & f = fonts_;
    l.rounded_rect({ 0, 0, 1920, 1080 }, 0, kBase);
    draw_orbit_core(l, 960.0f, 380.0f, 72.0f, clock_, orbit_ui::RuntimeSeverity::loading, true, true);
    put(l, f.display, "ORBIT", 960, 534, 88, kInk, gfx::Align::center);
    put(l, f.regular, f.regular.font->fit(busy_title_, 30, 1400), 960, 608, 30, kInk, gfx::Align::center);
    put(l, f.regular, f.regular.font->fit(busy_text_, 23, 1400), 960, 650, 23, kInk2, gfx::Align::center);
    const float track = 360, seg = 96;
    const float t = 0.5f + 0.5f * std::sin(clock_ * 2.4f);
    l.rounded_rect({ 960 - track * 0.5f, 704, track, 3 }, 1.5f, kHair);
    l.rounded_rect({ 960 - track * 0.5f + (track - seg) * t, 704, seg, 3 }, 1.5f, kCyan);
}

void Dashboard::update_prompt_text(const TextInput & text, ui::Feedback & feedback) {
    if (!prompt_.is_open() || text.empty()) {
        return;
    }
    if (text.cancel) {
        prompt_target_ = PromptTarget::none;
        keyboard_host_.cancel();
        prompt_.close(feedback);
        return;
    }
    bool edited = false;
    for (int i = 0; i < text.backspaces; ++i) {
        if (prompt_.field.backspace(feedback) == ui::Event::changed) {
            edited = true;
        }
    }
    for (std::size_t at = 0; at < text.typed.size();) {
        std::size_t next = at + 1;
        while (next < text.typed.size() && (static_cast<unsigned char>(text.typed[next]) & 0xC0u) == 0x80u) {
            ++next;
        }
        const std::string_view cp(text.typed.data() + at, next - at);
        if (prompt_.field.insert(cp)) {
            edited = true;
        } else {
            break;
        }
        at = next;
    }
    if (edited) {
        prompt_.field.set_error("");
    }
    if (text.submit) {
        const auto check = orbit_ui::validate_text_entry(
            prompt_.field.text(), prompt_.field.style.max_length, prompt_.style.allow_empty, prompt_.style.trim);
        if (!check.ok) {
            prompt_.field.set_error(check.error.empty() ? prompt_.style.empty_error : check.error);
            return;
        }
        submit_prompt_text(check.text);
        prompt_.dismiss();
    }
}

void Dashboard::handle_pointer(const PointerInput & pointer, hui::InputFrame * input, ui::Feedback & feedback) {
    const bool has_pointer = pointer.visible || pointer.moved || pointer.left_pressed || pointer.middle_pressed ||
                             pointer.wheel != 0;
    if (!has_pointer) {
        return;
    }

    const float px     = pointer.x;
    const float py     = pointer.y;
    const auto  press  = [&](Action a) {
        input->connected = true;
        input->pressed |= hui::action_bit(a);
    };

    if (exit_dialog_) {
        if (!pointer.left_pressed) {
            return;
        }
        // Mirrors draw_exit_dialog() rect and action hints.
        const Rect r{ 960.0f - 410.0f, 540.0f - 160.0f, 820.0f, 320.0f };
        if (!in_rect(px, py, r)) {
            press(Action::back);
            return;
        }
        ui::HintLayout layout;
        layout.size      = 32.0f;
        layout.text_size = 22.0f;
        layout.cy        = r.y + r.h - 56.0f;
        const ui::Hint h[] = { { ui::Button::circle, "Stay" }, { ui::Button::cross, "Exit ORBIT" } };
        const int      hit = hit_action_hints(px, py, h, 2, r.x + r.w - 56.0f, layout);
        if (hit == 0) press(Action::back);
        else if (hit == 1) press(Action::confirm);
        return;
    }

    if (storage_dialog_) {
        if (!pointer.left_pressed) {
            return;
        }
        // Mirrors draw_storage_dialog() rect and action hints.
        const Rect r{ 960.0f - 580.0f, 540.0f - 300.0f, 1160.0f, 600.0f };
        if (!in_rect(px, py, r)) {
            press(Action::back);
            return;
        }
        ui::HintLayout layout;
        layout.size      = 32.0f;
        layout.text_size = 22.0f;
        layout.cy        = r.y + r.h - 56.0f;
        if (!storage_howto_) {
            const ui::Hint h[] = { { ui::Button::circle, "Not now" },
                                   { ui::Button::triangle, "How to open it" },
                                   { ui::Button::cross, "Use the app's storage" } };
            const int      hit = hit_action_hints(px, py, h, 3, r.x + r.w - 56.0f, layout);
            if (hit == 0) press(Action::back);
            else if (hit == 1) press(Action::north);
            else if (hit == 2) press(Action::confirm);
        } else {
            const ui::Hint h[] = { { ui::Button::circle, "Back" }, { ui::Button::cross, "Start again" } };
            const int      hit = hit_action_hints(px, py, h, 2, r.x + r.w - 56.0f, layout);
            if (hit == 0) press(Action::back);
            else if (hit == 1) press(Action::confirm);
        }
        return;
    }

    if (prompt_.is_open()) {
        const Rect panel = prompt_.panel_rect();
        if (pointer.left_pressed && !in_rect(px, py, panel)) {
            prompt_target_ = PromptTarget::none;
            keyboard_host_.cancel();
            prompt_.close(feedback);
            return;
        }
        if (prompt_.style.buttons && pointer.left_pressed) {
            // Mirrors hui::ui::InputPrompt::button_rect() (private in ps5-homebrew-ui).
            const float inner = panel.w - 2.0f * prompt_.style.padding;
            const float bw    = std::min(prompt_.style.button_width, (inner - prompt_.style.button_gap) * 0.5f);
            const float total = 2.0f * bw + prompt_.style.button_gap;
            const float bx0   = panel.x + panel.w - prompt_.style.padding - total;
            const float by    = panel.y + panel.h - prompt_.style.padding - prompt_.style.button_height;
            const Rect  cancel_r{ bx0, by, bw, prompt_.style.button_height };
            const Rect  done_r{ bx0 + bw + prompt_.style.button_gap, by, bw, prompt_.style.button_height };
            if (in_rect(px, py, cancel_r)) {
                prompt_target_ = PromptTarget::none;
                keyboard_host_.cancel();
                prompt_.close(feedback);
                return;
            }
            if (in_rect(px, py, done_r)) {
                TextInput sub;
                sub.submit = true;
                update_prompt_text(sub, feedback);
                return;
            }
        }
        // Phase 2.6E: custom on-screen keyboard key-grid pointer handler removed.
        return;
    }

    if (picker_ && page_ == kSettingsPage) {
        // Mirrors draw_picker() dropdown geometry and row pitch.
        const auto  all   = choices_of(settings_, kCategories[setting_category_].rows[setting_row_].id,
                                       live_.models, live_.drives, orbit_);
        const int   n     = (int) all.size();
        const int   shown = std::min(n, 7);
        const float pitch = 64.0f;
        const float w     = 700.0f;
        const float h     = (float) shown * pitch + 24.0f;
        const float below = kListY + kRowPitch * (float) setting_row_ + kRowH + 8.0f;
        const Rect  r{ kRight - w, std::min(below, kDockY - 24.0f - h), w, h };

        if (pointer.wheel != 0 && n > 0) {
            const int next = std::clamp(picker_cursor_ + (pointer.wheel > 0 ? -1 : 1), 0, n - 1);
            if (next != picker_cursor_) {
                picker_cursor_ = next;
            }
        }
        if (pointer.left_pressed) {
            // Mirrors draw_hints() bar geometry.
            const auto items = current_hints();
            if (!items.empty()) {
                std::vector<ui::Hint> raw;
                raw.reserve(items.size());
                for (const ActionHint & it : items) {
                    raw.push_back(it.hint);
                }
                ui::HintLayout layout;
                layout.size      = 32.0f;
                layout.text_size = 20.0f;
                layout.cy        = 1018.0f;
                layout.item_gap  = 36.0f;
                const int hit    = hit_action_hints(px, py, raw.data(), (int) raw.size(), kRight, layout);
                if (hit >= 0 && items[(size_t) hit].action != Action::count) {
                    press(items[(size_t) hit].action);
                    return;
                }
            }
            if (!in_rect(px, py, r)) {
                press(Action::back);
                return;
            }
        }
        const int first = std::clamp(picker_cursor_ - shown / 2, 0, std::max(0, n - shown));
        for (int i = first; i < first + shown; ++i) {
            const float y   = r.y + 12.0f + pitch * (float) (i - first);
            const Rect  row = { r.x + 10.0f, y, r.w - 20.0f, pitch };
            if (!in_rect(px, py, row)) {
                continue;
            }
            if (pointer.moved && picker_cursor_ != i &&
                std::clamp(i - shown / 2, 0, std::max(0, n - shown)) == first) {
                picker_cursor_ = i;
            }
            if (pointer.left_pressed) {
                picker_cursor_ = i;
                press(Action::confirm);
            }
            return;
        }
        return;
    }

    if (page_ == kSettingsPage && report_dialog_) {
        if (!pointer.left_pressed) {
            return;
        }
        // Mirrors draw_report_dialog() rect and action hints.
        const Rect r{ 960.0f - 560.0f, 540.0f - 330.0f, 1120.0f, 660.0f };
        if (!in_rect(px, py, r)) {
            press(Action::back);
            return;
        }
        ui::HintLayout layout;
        layout.size      = 32.0f;
        layout.text_size = 22.0f;
        layout.cy        = r.y + r.h - 56.0f;
        const ui::Hint h[] = { { ui::Button::circle, "Cancel" }, { ui::Button::cross, "Create the report" } };
        const int      hit = hit_action_hints(px, py, h, 2, r.x + r.w - 56.0f, layout);
        if (hit == 0) press(Action::back);
        else if (hit == 1) press(Action::confirm);
        return;
    }

    if (page_ == kModelsPage && (market_confirm_ || market_space_)) {
        if (!pointer.left_pressed) {
            return;
        }
        // Mirrors draw_dialogs() rect and action hints.
        const Rect r{ 960.0f - 440.0f, 540.0f - 170.0f, 880.0f, 340.0f };
        if (!in_rect(px, py, r)) {
            press(Action::back);
            return;
        }
        ui::HintLayout layout;
        layout.size      = 32.0f;
        layout.text_size = 22.0f;
        layout.cy        = r.y + r.h - 56.0f;
        if (market_confirm_) {
            const ui::Hint h[] = { { ui::Button::circle, "Cancel" },
                                   { ui::Button::cross, "Keep it loaded" },
                                   { ui::Button::triangle, "Unload and download" } };
            const int      hit = hit_action_hints(px, py, h, 3, r.x + r.w - 56.0f, layout);
            if (hit == 0) press(Action::back);
            else if (hit == 1) press(Action::confirm);
            else if (hit == 2) press(Action::north);
        } else {
            const ui::Hint h[] = { { ui::Button::circle, "Cancel" }, { ui::Button::cross, "Save it there" } };
            const int      hit = hit_action_hints(px, py, h, market_dir_.empty() ? 1 : 2, r.x + r.w - 56.0f, layout);
            if (hit == 0) press(Action::back);
            else if (hit == 1 && !market_dir_.empty()) press(Action::confirm);
        }
        return;
    }

    // Dock page switcher along the bottom bar (mirrors draw_dock() tab pitch and bounds).
    if (pointer.left_pressed && py >= kDockY) {
        for (int i = 0; i < kPages; ++i) {
            const float cx = kLeft + 44.0f + kDockPitch * (float) i;
            const Rect  tab{ cx - 62.0f, kDockY + 4.0f, 124.0f, 1080.0f - kDockY - 4.0f };
            if (in_rect(px, py, tab)) {
                if (i != page_) {
                    go_to(i, &feedback);
                }
                return;
            }
        }
    }

    if (pointer.left_pressed) {
        // Mirrors draw_hints() bar geometry.
        const auto items = current_hints();
        if (!items.empty()) {
            std::vector<ui::Hint> raw;
            raw.reserve(items.size());
            for (const ActionHint & it : items) {
                raw.push_back(it.hint);
            }
            ui::HintLayout layout;
            layout.size      = 32.0f;
            layout.text_size = 20.0f;
            layout.cy        = 1018.0f;
            layout.item_gap  = 36.0f;
            const int hit    = hit_action_hints(px, py, raw.data(), (int) raw.size(), kRight, layout);
            if (hit >= 0) {
                if (items[(size_t) hit].action != Action::count) {
                    press(items[(size_t) hit].action);
                }
                return;
            }
        }
    }

    if (page_ == kHomePage) {
        for (int i = 0; i < 4; ++i) {
            if (in_rect(px, py, home_tile_rect(i))) {
                if (pointer.moved && home_tile_ != i) {
                    home_tile_ = i;
                }
                if (pointer.left_pressed) {
                    home_tile_ = i;
                    press(Action::confirm);
                }
                return;
            }
        }
        if (pointer.left_pressed && in_rect(px, py, { 1032.0f, 656.0f, kRight - 1032.0f, 248.0f })) {
            go_to(kChatPage, &feedback);
        }
        return;
    }

    if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Conversation) {
        if (pointer.wheel != 0) {
            const int max_scroll = std::max(0, (int) orbit_.visible_messages.size() * 4);
            chat_scroll_ = std::clamp(chat_scroll_ + (pointer.wheel > 0 ? 2 : -2), 0, max_scroll);
        }
        if (pointer.left_pressed) {
            const float err_h = orbit_.last_error.empty() ? 0.0f : 56.0f;
            const float strip_y = 216.0f + 710.0f - 20.0f - err_h - 52.0f;
            const Rect voice_strip{ kLeft + 42.0f, strip_y, kRight - kLeft - 84.0f, 44.0f };
            if (in_rect(px, py, voice_strip)) {
                press(Action::jump_next);
            } else if (in_rect(px, py, { kLeft, 216.0f, kRight - kLeft, strip_y - 216.0f - 6.0f })) {
                press(Action::confirm);
            }
        }
        return;
    }

    if (page_ == kChatPage && chat_view_ == orbit_ui::ChatSubView::Memory) {
        for (int i = 0; i < orbit_ui::kMemorySectionCount; ++i) {
            const Rect sec{ kLeft - 20.0f, kListY + kRailPitch * (float) i, kRailW, kRailH };
            if (pointer.left_pressed && in_rect(px, py, sec)) {
                mem_.set_section(i);
                mem_.in_list = true;
                mem_.search_active = false;
                mem_.search_query.clear();
                request_memory_refresh();
                return;
            }
        }
        const int count = current_memory_item_count();
        if (pointer.wheel != 0 && count > 0) {
            mem_.cursor = std::clamp(mem_.cursor + (pointer.wheel > 0 ? -1 : 1), 0, count - 1);
        }
        const int shown = std::min(kVisibleRows - 1, count);
        const float list_top = kListY + 64.0f;
        for (int i = 0; i < shown; ++i) {
            const float y = list_top + (float) i * kRowPitch;
            if (in_rect(px, py, { kListX, y, kRight - kListX, kRowH })) {
                if (pointer.moved && mem_.cursor != i) {
                    mem_.in_list = true;
                    mem_.cursor = i;
                }
                if (pointer.left_pressed) {
                    mem_.in_list = true;
                    mem_.cursor = i;
                    mem_.detail_open = true;
                    mem_detail_action_ = 0;
                }
                return;
            }
        }
        return;
    }

    if (page_ == kModelsPage) {
        if (section_ == kGameLibrary && in_list_) {
            return;
        }
        // Mirrors draw_models() section rail.
        for (int i = 0; i < kSections; ++i) {
            const Rect sec{ kLeft - 20.0f, kListY + kRailPitch * (float) i, kRailW, kRailH };
            if (pointer.left_pressed && in_rect(px, py, sec)) {
                section_      = i;
                in_list_      = true;
                dl_confirm_   = -1;
                market_files_ = false;
                if (section_ == kSearch && !market_searched_) {
                    market_searched_ = true;
                    request_         = { Request::market_search, "" };
                } else if (section_ == kGameLibrary) {
                    lib_.in_list = false;
                    request_     = { Request::orbit_lib_refresh, "" };
                }
                return;
            }
        }

        // Mirrors draw_market() filter chips row.
        const Rect area{ kListX, kListY, kRight - kListX, kDockY - 40.0f - kListY };
        if (section_ == kSearch && pointer.left_pressed && py >= area.y && py < area.y + 56.0f) {
            float x = area.x + 28.0f;
            for (int i = 0; i < kMarketChipCount; ++i) {
                const float w = fonts_.regular.measure(kMarketChips[i], 22.0f);
                if (px >= x - 12.0f && px <= x + w + 12.0f) {
                    market_chip_     = i;
                    market_repo_     = 0;
                    market_files_    = false;
                    market_searched_ = true;
                    request_         = { Request::market_search, i == 0 ? std::string() : std::string(kMarketChips[i]) };
                    return;
                }
                x += w + 36.0f;
            }
        }

        const int repos = (int) market_.repos.size();
        const MarketRepo * open = market_.open >= 0 && market_.open < repos ? &market_.repos[(size_t) market_.open] : nullptr;
        int * cursor = section_ == kLocal     ? &local_cursor_
                     : section_ == kSuggested ? &suggested_cursor_
                     : section_ == kDownloads ? &dl_cursor_
                     : market_files_          ? &market_file_
                                              : &market_repo_;
        const int count = section_ == kLocal     ? (int) live_.models.size()
                        : section_ == kSuggested ? kSuggestionCount
                        : section_ == kDownloads ? (int) market_.downloads.size()
                        : market_files_          ? (open ? (int) open->files.size() : 0)
                                                 : repos;
        if (count <= 0) {
            return;
        }
        *cursor = std::clamp(*cursor, 0, count - 1);

        if (pointer.wheel != 0 && (in_rect(px, py, area) || in_list_)) {
            const int next = std::clamp(*cursor + (pointer.wheel > 0 ? -1 : 1), 0, count - 1);
            if (next != *cursor) {
                *cursor     = next;
                in_list_    = true;
                dl_confirm_ = -1;
                if (section_ == kSearch && market_files_) {
                    request_ = { Request::market_plan, "", market_.open, *cursor };
                }
            }
        }

        // Mirrors draw_local(), draw_suggested(), draw_market(), and draw_downloads() list rows.
        const float top   = area.y + (section_ == kSearch ? 72.0f : 0.0f);
        const int   first = first_visible(*cursor, count);
        for (int i = first; i < std::min(count, first + kVisibleRows); ++i) {
            const Rect row{ area.x, top + kRowPitch * (float) (i - first), area.w, kRowH };
            if (!in_rect(px, py, row)) {
                continue;
            }
            if (pointer.moved && (*cursor != i || !in_list_) && first_visible(i, count) == first) {
                in_list_    = true;
                *cursor     = i;
                dl_confirm_ = -1;
                if (section_ == kSearch && market_files_) {
                    request_ = { Request::market_plan, "", market_.open, i };
                }
            }
            if (pointer.left_pressed) {
                in_list_ = true;
                *cursor  = i;
                press(Action::confirm);
            } else if (pointer.middle_pressed &&
                       ((section_ == kSearch && market_files_) || section_ == kDownloads)) {
                in_list_ = true;
                *cursor  = i;
                press(Action::west);
            }
            return;
        }
        return;
    }

    if (page_ == kSettingsPage && settings_view_ == orbit_ui::SettingsSubView::ConsoleMonitor) {
        // Mirrors draw_console() time-range tabs.
        if (pointer.left_pressed && py >= kTitleY - 38.0f && py <= kTitleY + 18.0f) {
            const char * ranges[] = { "Last 2 minutes", "Last hour" };
            float        rx       = 1224.0f;
            for (int i = 1; i >= 0; --i) {
                const float w = fonts_.regular.measure(ranges[i], 22.0f);
                rx -= w;
                if (px >= rx - 12.0f && px <= rx + w + 12.0f) {
                    console_hour_ = (i == 1);
                    return;
                }
                rx -= 40.0f;
            }
        }
        return;
    }

    if (page_ == kSettingsPage && settings_view_ == orbit_ui::SettingsSubView::ApiReference) {
        return;
    }

    if (page_ == kSettingsPage) {
        const Rect area{ kLeft, kListY, kRight - kLeft, kDockY - 40.0f - kListY };
        if (settings_view_ == orbit_ui::SettingsSubView::Diagnostics) {
            // Mirrors draw_logs() tab strip and Errors-only toggle.
            if (pointer.left_pressed && py >= area.y + 8.0f && py <= area.y + 62.0f) {
                const char * tabs[] = { "App", "Server" };
                float        x      = area.x + 28.0f;
                for (int i = 0; i < 2; ++i) {
                    const float w = fonts_.regular.measure(tabs[i], 24.0f);
                    if (px >= x - 12.0f && px <= x + w + 12.0f) {
                        in_rows_ = true;
                        if (log_llama_ != (i == 1)) {
                            log_llama_  = (i == 1);
                            log_scroll_ = 0;
                        }
                        return;
                    }
                    x += w + 36.0f;
                }
                if (px >= area.x + area.w - 300.0f && px <= area.x + area.w) {
                    in_rows_    = true;
                    log_errors_ = !log_errors_;
                    refilter_logs();
                    log_scroll_ = 0;
                    return;
                }
            }
            if (pointer.wheel != 0 && in_rect(px, py, area)) {
                const int most = std::max(0, (int) log_view().size() - kLogLines);
                const int next = std::clamp(log_scroll_ + (pointer.wheel > 0 ? 3 : -3), 0, most);
                if (next != log_scroll_) {
                    in_rows_    = true;
                    log_scroll_ = next;
                }
            }
            return;
        }

        // Mirrors draw_settings() category rail.
        for (int i = 0; i < kCategoryCount; ++i) {
            const Rect cat{ kLeft - 20.0f, kListY + kRailPitch * (float) i, kRailW, kRailH };
            if (pointer.left_pressed && in_rect(px, py, cat)) {
                setting_category_ = i;
                setting_row_      = 0;
                log_scroll_       = 0;
                in_rows_          = true;
                return;
            }
        }

        // Mirrors draw_settings() row list (with scrolling offset).
        const SettingCategory & c = kCategories[setting_category_];
        const int first = first_visible(setting_row_, c.count);
        const int end = std::min(c.count, first + kVisibleRows);
        for (int i = first; i < end; ++i) {
            const Rect row{ kListX, kListY + kRowPitch * (float) (i - first), kRight - kListX, kRowH };
            if (!in_rect(px, py, row)) {
                continue;
            }
            if (pointer.moved && (!in_rows_ || setting_row_ != i)) {
                in_rows_     = true;
                setting_row_ = i;
            }
            if (pointer.left_pressed) {
                in_rows_     = true;
                setting_row_ = i;
                press(Action::confirm);
            }
            return;
        }
    }
}

void Dashboard::draw_cursor(gfx::DrawList & l) const {
    const float x = pointer_.x;
    const float y = pointer_.y;
    const float shadow[] = {
        x + 2.0f, y + 3.0f,
        x + 2.0f, y + 25.0f,
        x + 7.5f, y + 20.0f,
        x + 12.0f, y + 29.0f,
        x + 15.0f, y + 27.5f,
        x + 10.5f, y + 18.5f,
        x + 18.0f, y + 18.5f,
    };
    const float body[] = {
        x, y,
        x, y + 22.0f,
        x + 5.5f, y + 17.0f,
        x + 10.0f, y + 26.0f,
        x + 13.0f, y + 24.5f,
        x + 8.5f, y + 15.5f,
        x + 16.0f, y + 15.5f,
    };
    l.polygon(shadow, 7, kBlack.with_alpha(0.45f));
    const Color rim = kBlack.with_alpha(0.9f);
    for (int i = 0; i < 7; ++i) {
        const int j = (i + 1) % 7;
        l.line(body[i * 2], body[i * 2 + 1], body[j * 2], body[j * 2 + 1], 2.5f, rim);
    }
    l.polygon(body, 7, kInk);
}

}  // namespace ps5lm
