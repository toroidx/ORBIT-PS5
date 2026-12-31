#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

#include "orbit_ui_state.hpp"

namespace {

namespace ui = orbit::ps5::ui_state;

void test_navigation_structure() {
  assert(ui::kPrimaryTabCount == 4);
  assert(std::strcmp(ui::primary_tab_label(static_cast<int>(ui::PrimaryTab::Home)), "Home") == 0);
  assert(std::strcmp(ui::primary_tab_label(static_cast<int>(ui::PrimaryTab::Chat)), "Chat") == 0);
  assert(std::strcmp(ui::primary_tab_label(static_cast<int>(ui::PrimaryTab::Models)), "Models") == 0);
  assert(std::strcmp(ui::primary_tab_label(static_cast<int>(ui::PrimaryTab::Settings)), "Settings") == 0);
  assert(std::strcmp(ui::primary_tab_label(99), "Home") == 0);

  // Secondary views preserve prior capabilities under the 4-tab layout.
  assert(static_cast<int>(ui::ChatSubView::Conversation) == 0);
  assert(static_cast<int>(ui::ChatSubView::Memory) == 1);

  assert(ui::kModelsSectionCount == 5);
  assert(static_cast<int>(ui::ModelsSection::Local) == 0);
  assert(static_cast<int>(ui::ModelsSection::Suggested) == 1);
  assert(static_cast<int>(ui::ModelsSection::Search) == 2);
  assert(static_cast<int>(ui::ModelsSection::Downloads) == 3);
  assert(static_cast<int>(ui::ModelsSection::GameLibrary) == 4);

  assert(ui::kSettingsCategoryCount == 6);
  assert(std::strcmp(ui::settings_category_label(static_cast<int>(ui::SettingsCategoryId::General)), "General") == 0);
  assert(std::strcmp(ui::settings_category_label(static_cast<int>(ui::SettingsCategoryId::Observation)), "Observation") == 0);
  assert(std::strcmp(ui::settings_category_label(static_cast<int>(ui::SettingsCategoryId::Model)), "Model") == 0);
  assert(std::strcmp(ui::settings_category_label(static_cast<int>(ui::SettingsCategoryId::Storage)), "Storage") == 0);
  assert(std::strcmp(ui::settings_category_label(static_cast<int>(ui::SettingsCategoryId::Connectivity)), "Connectivity") == 0);
  assert(std::strcmp(ui::settings_category_label(static_cast<int>(ui::SettingsCategoryId::Advanced)), "Advanced") == 0);

  assert(static_cast<int>(ui::SettingsSubView::None) == 0);
  assert(static_cast<int>(ui::SettingsSubView::Diagnostics) == 1);
  assert(static_cast<int>(ui::SettingsSubView::ConsoleMonitor) == 2);
  assert(static_cast<int>(ui::SettingsSubView::ApiReference) == 3);
}

void test_sound_policy() {
  static_assert(!ui::SoundPolicy::default_sounds_enabled(), "sounds must default OFF");
  static_assert(!ui::SoundPolicy::allow_navigation_cue(), "navigation cues must always be OFF");
  assert(!ui::SoundPolicy::default_sounds_enabled());
  assert(!ui::SoundPolicy::allow_navigation_cue());
  assert(!ui::SoundPolicy::allow_event_cue(false));
  assert(ui::SoundPolicy::allow_event_cue(true));
}

void test_circle_back_controller() {
  ui::CircleBackController ctrl;
  assert(ctrl.window_ms() == ui::CircleBackController::kDefaultDoublePressWindowMs);
  assert(ctrl.window_ms() == 350);

  // Nested modal/list/detail/subview always unwinds on a single press.
  ui::CircleContext nested;
  nested.primary_tab = static_cast<int>(ui::PrimaryTab::Settings);
  nested.has_nested_context = true;
  assert(ctrl.on_circle_press(nested, 100) == ui::CircleAction::BackToParent);
  assert(!ctrl.has_pending());

  // Non-Home top-level tab: single press arms, second press inside 350ms goes Home.
  ui::CircleContext chat;
  chat.primary_tab = static_cast<int>(ui::PrimaryTab::Chat);
  assert(ctrl.on_circle_press(chat, 1000) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.has_pending());
  assert(ctrl.pending_tab() == chat.primary_tab);
  assert(ctrl.on_circle_press(chat, 1300) == ui::CircleAction::GoHome);
  assert(!ctrl.has_pending());

  // Outside 350ms window: second press re-arms instead of jumping Home.
  assert(ctrl.on_circle_press(chat, 2000) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.on_circle_press(chat, 2351) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.has_pending());
  ctrl.tick(2702);
  assert(!ctrl.has_pending());

  // Exact boundary (350ms) triggers GoHome.
  assert(ctrl.on_circle_press(chat, 3000) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.on_circle_press(chat, 3350) == ui::CircleAction::GoHome);

  // Switching tab between presses does NOT trigger GoHome.
  ui::CircleContext models;
  models.primary_tab = static_cast<int>(ui::PrimaryTab::Models);
  assert(ctrl.on_circle_press(chat, 4000) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.on_circle_press(models, 4100) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.pending_tab() == models.primary_tab);

  // clear_pending() cancels armed state (focus/screen changes).
  ctrl.clear_pending();
  assert(!ctrl.has_pending());

  // Home tab: single press is harmless (ArmDoublePress), double press requests exit confirmation.
  ui::CircleContext home;
  home.primary_tab = static_cast<int>(ui::PrimaryTab::Home);
  assert(ctrl.on_circle_press(home, 5000) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.on_circle_press(home, 5200) == ui::CircleAction::RequestExit);
  assert(!ctrl.has_pending());

  // Single press on Home followed by expiry never requests exit.
  assert(ctrl.on_circle_press(home, 6000) == ui::CircleAction::ArmDoublePress);
  ctrl.tick(6400);
  assert(!ctrl.has_pending());

  // Keyboard active consumes Circle and clears pending state.
  assert(ctrl.on_circle_press(home, 7000) == ui::CircleAction::ArmDoublePress);
  ui::CircleContext kb = home;
  kb.keyboard_active = true;
  assert(ctrl.on_circle_press(kb, 7100) == ui::CircleAction::ConsumedByKeyboard);
  assert(!ctrl.has_pending());

  // Busy ignores Circle and clears pending state.
  assert(ctrl.on_circle_press(home, 8000) == ui::CircleAction::ArmDoublePress);
  ui::CircleContext busy = home;
  busy.busy = true;
  assert(ctrl.on_circle_press(busy, 8100) == ui::CircleAction::None);
  assert(!ctrl.has_pending());

  // Backwards timestamp safely expires pending state.
  assert(ctrl.on_circle_press(chat, 9000) == ui::CircleAction::ArmDoublePress);
  ctrl.tick(8000);
  assert(!ctrl.has_pending());

  // Configurable window (0 falls back to default 350ms).
  ctrl.set_window_ms(500);
  assert(ctrl.window_ms() == 500);
  assert(ctrl.on_circle_press(home, 10000) == ui::CircleAction::ArmDoublePress);
  assert(ctrl.on_circle_press(home, 10450) == ui::CircleAction::RequestExit);
  ctrl.set_window_ms(0);
  assert(ctrl.window_ms() == ui::CircleBackController::kDefaultDoublePressWindowMs);
}

void test_utf8_and_keyboard_host() {
  // Valid UTF-8 including Turkish characters and 4-byte emoji.
  const std::string turkish = "\xC3\xA7\xC4\x9F\xC4\xB1\xC5\x9F\xC3\xB6\xC3\xBC\xC4\xB0";  // çğıöşüİ
  assert(ui::is_valid_utf8("Hello ORBIT"));
  assert(ui::is_valid_utf8(turkish));
  assert(ui::utf8_codepoint_count(turkish) == 7);
  const std::string emoji = "\xF0\x9F\x8E\xAE";  // 🎮
  assert(ui::is_valid_utf8(emoji));
  assert(ui::utf8_codepoint_count(emoji) == 1);

  // Invalid UTF-8 sequences rejected.
  assert(!ui::is_valid_utf8("\x80"));              // stray continuation byte
  assert(!ui::is_valid_utf8("\xC0\xAF"));          // overlong 2-byte
  assert(!ui::is_valid_utf8("\xE0\x80\xAF"));      // overlong 3-byte
  assert(!ui::is_valid_utf8("\xED\xA0\x80"));      // UTF-16 surrogate half
  assert(!ui::is_valid_utf8("\xF4\x90\x80\x80"));  // above U+10FFFF
  assert(!ui::is_valid_utf8("\xF0\x9F\x8E"));      // truncated 4-byte

  // Validation: trim, empty, allow_empty, max codepoints.
  auto res = ui::validate_text_entry("  " + turkish + "  \n", 10, false, true);
  assert(res.ok && res.text == turkish);

  res = ui::validate_text_entry("   \t\n ", 10, false, true);
  assert(!res.ok);

  res = ui::validate_text_entry("   ", 10, true, true);
  assert(res.ok && res.text.empty());

  res = ui::validate_text_entry(turkish, 6, false, true);  // 7 codepoints > 6
  assert(!res.ok);

  res = ui::validate_text_entry(turkish, 7, false, true);  // exact codepoint limit
  assert(res.ok && res.text == turkish);

  res = ui::validate_text_entry("\xFF\xFE", 10, true, true);
  assert(!res.ok);

  // KeyboardHostState lifecycle and duplicate-instance guard.
  ui::KeyboardHostState kb;
  assert(kb.backend == ui::KeyboardBackendStatus::NativeImeApiUnavailableInWorkspace);
  assert(!kb.owns_circle_input());

  // Confirm without active session fails cleanly.
  assert(!kb.confirm("hello").ok);

  assert(kb.begin(1, 7, false));
  assert(kb.owns_circle_input());
  assert(!kb.begin(2, 10, false));  // duplicate rejected

  // Invalid confirm keeps session open until valid submit or cancel.
  assert(!kb.confirm("   ").ok);
  assert(kb.owns_circle_input());
  assert(!kb.confirm(turkish + "x").ok);
  assert(kb.owns_circle_input());

  auto ok = kb.confirm("  " + turkish + "  ");
  assert(ok.ok && ok.text == turkish);
  assert(!kb.owns_circle_input());

  // Cancel resets ownership cleanly and allows reopening.
  assert(kb.begin(3, 32, false));
  kb.cancel();
  assert(!kb.owns_circle_input());
  assert(kb.begin(4, 32, true));
  assert(kb.confirm("").ok);
  assert(!kb.owns_circle_input());
}

}  // namespace

int main() {
  test_navigation_structure();
  test_sound_policy();
  test_circle_back_controller();
  test_utf8_and_keyboard_host();
  std::cout << "phase_2_6e_ui_tests: PASS\n";
  return 0;
}
