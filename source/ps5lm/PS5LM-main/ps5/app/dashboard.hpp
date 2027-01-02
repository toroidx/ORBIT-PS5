// ORBIT's native screen on the TV, four primary tabs along a dock (L1/R1):
//   - Home: restrained companion hub, model/observation/game status, quick nav.
//   - Chat: conversation backed directly by OrbitApp, with Memory as a secondary screen.
//   - Models: local models, suggested models, Hugging Face search, downloads, and Game Library.
//   - Settings: General, Observation, Model, Storage, Connectivity (API ref), Advanced (Console & Logs).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "market.hpp"
#include "orbit_app.hpp"
#include "orbit_ui_state.hpp"
#include "settings.hpp"
#include "stats.hpp"
#include "usb_input.hpp"

#include "core/input.hpp"
#include "core/tween.hpp"
#include "gfx/backdrop_spec.hpp"
#include "gfx/draw_list.hpp"
#include "ui/components/input_prompt.hpp"
#include "ui/feedback.hpp"
#include "ui/fonts.hpp"
#include "ui/glyphs.hpp"
#include "ui/motion.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ps5lm {

struct DashboardFrame {
    hui::gfx::BackdropSpec backdrop;
    hui::gfx::DrawList     scene;
    hui::gfx::DrawList     overlay;
    bool                   glass         = false;
    std::uint32_t          glass_texture = 0;
};

class Dashboard {
  public:
    static constexpr int kPages = orbit::ps5::ui_state::kPrimaryTabCount;  // 4 primary tabs
    static constexpr int kHomePage = static_cast<int>(orbit::ps5::ui_state::PrimaryTab::Home),
                         kChatPage = static_cast<int>(orbit::ps5::ui_state::PrimaryTab::Chat),
                         kModelsPage = static_cast<int>(orbit::ps5::ui_state::PrimaryTab::Models),
                         kSettingsPage = static_cast<int>(orbit::ps5::ui_state::PrimaryTab::Settings);
    // The Models page's sections (including relocated Game Library).
    static constexpr int kSections = orbit::ps5::ui_state::kModelsSectionCount;  // 5 sections
    static constexpr int kLocal = 0, kSuggested = 1, kSearch = 2, kDownloads = 3, kGameLibrary = 4;

    explicit Dashboard(const hui::ui::Fonts & fonts);

    void set_live(const Live & live) { live_ = live; }
    void set_orbit_snapshot(const orbit::ps5::OrbitUiSnapshot & snap) { orbit_ = snap; }
    void set_game_detail(const orbit::ps5::GameKnowledgeDetailView & detail) { game_detail_ = detail; }
    void set_memory_personal_page(const orbit::ps5::MemoryPageResult<orbit::ps5::MemoryRecordView> & page) {
        mem_personal_page_ = page;
        mem_.clamp((int) mem_personal_page_.items.size(), mem_personal_page_.total_count);
    }
    void set_memory_episodic_page(const orbit::ps5::MemoryPageResult<orbit::ps5::EpisodicMessageView> & page) {
        mem_episodic_page_ = page;
        mem_.clamp((int) mem_episodic_page_.items.size(), mem_episodic_page_.total_count);
    }
    void set_memory_archive_segments(const std::vector<orbit::ps5::EpisodicArchiveSegmentView> & segs) {
        mem_archive_segments_ = segs;
    }
    void set_memory_summaries_page(const orbit::ps5::MemoryPageResult<orbit::ps5::EpisodicSummaryView> & page) {
        mem_summaries_page_ = page;
        mem_.clamp((int) mem_summaries_page_.items.size(), mem_summaries_page_.total_count);
    }
    void set_memory_search_result(const orbit::ps5::MemorySearchResultView & result) {
        mem_search_result_ = result;
        mem_.clamp((int) mem_search_result_.hits.size(), mem_search_result_.hits.size());
    }
    void set_memory_op_in_progress(bool busy_op) { mem_.op_in_progress = busy_op; }
    const orbit::ps5::ui_state::MemoryUiCursorState & memory_cursor_state() const { return mem_; }
    // Slow work in progress: a spinner and these lines over everything, and
    // no input until it is cleared (empty title).
    void set_busy(std::string title, std::string text = {}) {
        busy_title_ = std::move(title);
        busy_text_ = std::move(text);
    }
    bool busy() const { return !busy_title_.empty(); }
    void open_library();       // the models on this console, cursor on the loaded one
    void open_game_library();  // Models -> Game Library secondary section
    void open_memory_view();   // Chat -> Memory secondary screen
    void show_downloads();
    void set_settings(const Settings & s) { settings_ = s; }
    const Settings & settings() const { return settings_; }
    void set_logs(std::vector<std::string> app, std::vector<std::string> llama);
    bool wants_logs() const;  // the logs are on screen: keep them fresh
    void set_market(MarketView view) { market_ = std::move(view); }
    // Where the app keeps its files: full storage (/data), or its own, of
    // `app_gib`. `ask`: full storage is closed and no choice was made yet, so
    // the question comes up over whatever page is open.
    void set_storage(bool full, double app_gib, bool ask) {
        full_storage_ = full;
        app_storage_gib_ = app_gib;
        if (ask) {
            storage_dialog_ = true;
            storage_howto_ = false;
        }
    }
    // The debug report's row: being written, or where the last one went.
    void set_report_status(bool busy, std::string status) {
        report_busy_ = busy;
        report_status_ = std::move(status);
    }
    int       page() const { return page_; }
    bool      wants_text_input() const { return prompt_.is_open() && !busy(); }
    InputMode input_mode() const { return input_mode_; }
    void      update(const hui::InputFrame & input, float dt, hui::ui::Feedback & feedback,
                     const TextInput & text = {}, const PointerInput & pointer = {},
                     const InputActivity & activity = {});
    void      draw(DashboardFrame & frame) const;

    // What the user asked for, once: load or unload a model, ORBIT actions, or
    // settings changed (read them with settings()).
    struct Request {
        enum Kind { none, load, unload, settings, clear_scratch, market_search, market_open, market_plan, market_download,
                    market_download_unload, download_pause, download_resume, download_remove, suggested_download, ask,
                    orbit_ask, orbit_remember, orbit_forget, orbit_tone, orbit_spoiler,
                    orbit_obs_start, orbit_obs_pause, orbit_obs_resume, orbit_obs_stop, orbit_obs_interval,
                    orbit_lib_refresh, orbit_lib_activate, orbit_lib_clear_active, orbit_lib_inspect,
                    orbit_lib_validate, orbit_lib_import, orbit_lib_cancel_import, orbit_lib_rebuild_index,
                    orbit_lib_remove,
                    orbit_mem_refresh, orbit_mem_edit, orbit_mem_pin, orbit_mem_delete_record,
                    orbit_mem_delete_summary, orbit_mem_delete_message, orbit_mem_search,
                    orbit_mem_consolidate, orbit_mem_delete_conversation_unavailable,
                    orbit_voice_ptt_start, orbit_voice_ptt_release, orbit_voice_cancel,
                    orbit_voice_reset, orbit_voice_edit, orbit_voice_submit,
                    orbit_voice_discard, orbit_voice_tts_toggle, orbit_voice_tts_stop,
                    orbit_provider_mode, orbit_remote_toggle, orbit_remote_host, orbit_remote_port,
                    orbit_remote_api_key_set, orbit_remote_api_key_clear, orbit_remote_model,
                    orbit_remote_test_conn, orbit_remote_discover_models,
                    debug_report, storage_app, restart, exit_app } kind = none;
        std::string path;   // a model, query, prompt text, memory text/ID, game ID, filename, tone preset, host, port, or token
        int repo = -1, file = -1;  // market file, download/suggestion index, interval ms, scope/tab/offset, mode, or flag
        std::string extra;  // secondary payload (e.g., expected game_id / conversation_id / edit target id)
    };
    Request take_request() {
        Request r = request_;
        request_ = {};
        return r;
    }

  private:
    enum class PromptTarget { none, chat, memory, memory_edit, memory_search, voice_review,
                              remote_host, remote_port, remote_api_key };

    void go_to(int page, hui::ui::Feedback * feedback);
    bool has_nested_context() const;
    bool handle_circle_action(hui::ui::Feedback & feedback);
    std::uint64_t age_ms() const { return static_cast<std::uint64_t>(age_ * 1000.0f); }
    void open_prompt(PromptTarget target, hui::ui::Feedback & feedback);
    void submit_prompt_text(const std::string & text);
    void update_home(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_chat(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_library(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_memory(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_models(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_local(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_suggested(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_market(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_downloads(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_settings(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_picker(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_logs(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void update_prompt_text(const TextInput & text, hui::ui::Feedback & feedback);
    void handle_pointer(const PointerInput & pointer, hui::InputFrame * input, hui::ui::Feedback & feedback);
    void start_download(hui::ui::Feedback & feedback);
    void refilter_logs();
    const std::vector<std::string> & log_view() const { return log_llama_ ? llama_view_ : app_view_; }

    void draw_status(hui::gfx::DrawList & list) const;
    void draw_dock(hui::gfx::DrawList & list) const;
    void draw_cursor(hui::gfx::DrawList & list) const;
    void draw_home(hui::gfx::DrawList & list) const;
    void draw_chat(hui::gfx::DrawList & list) const;
    void draw_library(hui::gfx::DrawList & list) const;
    void draw_library_games(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_library_inbox(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_library_detail(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_library_dialog(hui::gfx::DrawList & list) const;
    void draw_memory(hui::gfx::DrawList & list) const;
    void draw_memory_overview(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_memory_personal(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_memory_episodic(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_memory_diagnostics(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_memory_search_results(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_memory_detail(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_memory_dialog(hui::gfx::DrawList & list) const;
    void request_memory_refresh();
    int  current_memory_item_count() const;
    std::size_t current_memory_total_count() const;
    void draw_models(hui::gfx::DrawList & list) const;
    void draw_local(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_suggested(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_market(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_downloads(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_api(hui::gfx::DrawList & list) const;
    void draw_console(hui::gfx::DrawList & list) const;
    void draw_settings(hui::gfx::DrawList & list) const;
    void draw_picker(hui::gfx::DrawList & list) const;
    void draw_logs(hui::gfx::DrawList & list, const hui::gfx::Rect & area) const;
    void draw_dialogs(hui::gfx::DrawList & list) const;
    void draw_exit_dialog(hui::gfx::DrawList & list) const;
    void draw_report_dialog(hui::gfx::DrawList & list) const;
    void draw_storage_dialog(hui::gfx::DrawList & list) const;
    void update_storage_dialog(const hui::InputFrame & input, hui::ui::Feedback & feedback);
    void draw_busy(hui::gfx::DrawList & list) const;
    void draw_hints(hui::gfx::DrawList & list) const;

    struct ActionHint {
        hui::ui::Hint hint;
        hui::Action   action = hui::Action::count;
    };
    std::vector<ActionHint> current_hints() const;
    void draw_action_hints(hui::gfx::DrawList & list, const hui::ui::Hint * hints, int count, float right_x,
                           const hui::ui::HintLayout & layout) const;
    int  hit_action_hints(float px, float py, const hui::ui::Hint * hints, int count, float right_x,
                          const hui::ui::HintLayout & layout) const;

    const hui::ui::Fonts & fonts_;
    Live                        live_;
    orbit::ps5::OrbitUiSnapshot orbit_;
    Request                     request_;

    float age_   = 0;  // seconds since start
    float clock_ = 0;  // idle motion
    std::string busy_title_, busy_text_;
    hui::ui::InputPrompt prompt_;          // fallback text-entry modal (no verified SceIme SDK in workspace)
    orbit::ps5::ui_state::KeyboardHostState keyboard_host_;
    PromptTarget prompt_target_ = PromptTarget::none;
    int   demo_ = 0;                       // the next quick prompt to send
    float load_shown_ = 0;                 // the load's share as drawn, eased between samples
    bool  was_serving_ = false;              // for the optional event sound when a model becomes ready
    std::vector<std::string> unfinished_;    // downloads not saved yet, for the optional completion sound

    int   page_ = 0;
    int   page_from_ = 0;
    float page_age_ = 10;           // seconds since the page changed
    hui::tween::Spring dock_x_;     // the current tab's marker
    hui::tween::Spring rows_y_;     // the focused row's highlight, on Models, Memory and Settings
    orbit::ps5::ui_state::CircleBackController circle_back_;
    bool  exit_dialog_ = false;     // clean confirmation modal after Home double-Circle

    // Home quick-navigation focus (0=Chat, 1=Models, 2=Memory, 3=Game Library).
    int   home_tile_ = 0;

    // Chat (with secondary Memory view).
    orbit::ps5::ui_state::ChatSubView chat_view_ = orbit::ps5::ui_state::ChatSubView::Conversation;
    int   chat_scroll_ = 0;         // lines scrolled up from bottom

    // Game Library (Phase 2.5F).
    orbit::ps5::ui_state::LibraryCursorState lib_;
    int   lib_detail_action_ = 0;   // 0=Activate/Clear, 1=Rebuild index, 2=Refresh, 3=Remove
    orbit::ps5::GameKnowledgeDetailView game_detail_;

    // Memory (Phase 2.6D.4 native 4-section Memory UI).
    orbit::ps5::ui_state::MemoryUiCursorState mem_;
    int   mem_detail_action_ = 0;
    int   mem_overview_action_ = 0;  // 0=Consolidate, 1=Refresh
    std::string mem_edit_id_;
    orbit::MemoryScope mem_edit_scope_ = orbit::MemoryScope::General;
    std::string mem_edit_game_id_;
    orbit::ps5::MemoryPageResult<orbit::ps5::MemoryRecordView> mem_personal_page_;
    orbit::ps5::MemoryPageResult<orbit::ps5::EpisodicMessageView> mem_episodic_page_;
    std::vector<orbit::ps5::EpisodicArchiveSegmentView> mem_archive_segments_;
    orbit::ps5::MemoryPageResult<orbit::ps5::EpisodicSummaryView> mem_summaries_page_;
    orbit::ps5::MemorySearchResultView mem_search_result_;

    // Models.
    int   section_ = kLocal;
    bool  in_list_ = false;         // the focus is on the list, not the sections
    int   local_cursor_ = 0;
    int   suggested_cursor_ = 0;
    int   market_chip_ = 0;         // which search the chips select
    int   market_repo_ = 0;         // cursor in the repositories
    int   market_file_ = 0;         // cursor in the open repository's files
    bool  market_files_ = false;    // the cursor is in the files
    bool  market_searched_ = false;
    bool  market_confirm_ = false;  // asking whether to unload the model first
    bool  market_space_ = false;    // telling that the download does not fit where it would go
    std::string market_dir_;        // where this download goes instead of the setting, or empty
    int   dl_cursor_ = 0;
    int   dl_confirm_ = -1;         // the row Square was pressed on once (a second press deletes)
    MarketView market_;

    // Settings (6 categories + secondary Console / API / Diagnostics views).
    Settings settings_;
    int   setting_category_ = 0;
    int   setting_row_ = 0;
    orbit::ps5::ui_state::SettingsSubView settings_view_ = orbit::ps5::ui_state::SettingsSubView::None;
    bool  in_rows_ = false;         // the focus is on the rows, not the categories
    bool  picker_ = false;          // a row's choices are open in a list under it
    int   picker_cursor_ = 0;
    bool  full_storage_ = true;     // /data is open to the app
    double app_storage_gib_ = 16;
    bool  storage_dialog_ = false;  // full storage is closed: use the app's own, or how to open it
    bool  storage_howto_ = false;   // ... showing how to open it
    bool  report_dialog_ = false;   // what a debug report holds, before the first
    bool  report_busy_ = false;     // one is being written
    std::string report_status_;     // "Saved to ...", or why it failed

    // Console.
    bool  console_hour_ = false;    // the charts show the last hour, not the last two minutes

    // Diagnostics.
    std::vector<std::string> app_log_, llama_log_;    // as read
    std::vector<std::string> app_view_, llama_view_;  // after the filter
    bool  log_llama_ = false;
    bool  log_errors_ = false;
    int   log_scroll_ = 0;          // lines up from the newest

    InputMode    input_mode_ = InputMode::controller;
    PointerInput pointer_{};
};

}  // namespace ps5lm
