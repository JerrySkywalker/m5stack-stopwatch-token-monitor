"""Materialize a build tree from the pinned Hermes Gadget SDK and watch sources."""

import argparse
import io
import pathlib
import re
import subprocess
import tarfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / "upstream" / "hermes-gadget-sdk"
PIN = "5160f509b285821a8b999ec365fa49f158d4a5e9"


def insert(text, old, new, filename):
    if text.count(old) != 1:
        raise ValueError(f"{filename}: expected exactly one integration point: {old!r}")
    return text.replace(old, new, 1)


def update(destination, data):
    if not destination.is_file() or destination.read_bytes() != data:
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(data)


def dashboard_glyphs(upstream_font, dashboard):
    def hex_values(name):
        table = re.search(rf"{name}\[\]\s*=\s*\{{([^}}]+)\}};", upstream_font)
        if not table:
            raise ValueError(f"Missing {name} in SDK font")
        return [int(value, 16) for value in re.findall(r"0x[\dA-Fa-f]+", table[1])]

    codepoints = hex_values("kCjkCodepoints")
    bitmaps = hex_values("kCjkBitmaps")
    literals = re.findall(r'"(?:[^"\\]|\\.)*"', dashboard)
    needed = sorted({ord(character) for literal in literals for character in literal if ord(character) > 127})
    if len(bitmaps) != 18 * len(codepoints):
        raise ValueError("SDK font does not contain 18 bytes per glyph")
    index = {cp: i for i, cp in enumerate(codepoints)}
    missing = set(needed) - index.keys()
    if not needed or missing:
        raise ValueError(f"Dashboard glyphs missing from the SDK font: {sorted(missing)}")

    points = ", ".join(f"0x{cp:04X}" for cp in needed)
    rows = []
    for cp in needed:
        start = index[cp] * 18
        pixels = ", ".join(f"0x{byte:02X}" for byte in bitmaps[start:start + 18])
        rows.append(f"    {{{pixels}}},")
    return (
        "// Subset of the SDK's Fusion Pixel Font bitmaps (SIL OFL 1.1).\n"
        f"constexpr char32_t kDashboardCodepoints[] = {{{points}}};\n"
        "constexpr uint8_t kDashboardBitmaps[][18] = {\n"
        + "\n".join(rows)
        + "\n};\n"
    ).encode("ascii")


def prepare(output, profile, *, ble=False):
    output = output.resolve()
    if output == ROOT or output in ROOT.parents or ROOT / "upstream" in (output, *output.parents):
        raise ValueError("Use a dedicated build output directory outside the upstream checkout")
    if UPSTREAM not in (output, *output.parents) and UPSTREAM.is_dir() and any(UPSTREAM.iterdir()):
        head = subprocess.check_output(
            ["git", "-C", str(UPSTREAM), "rev-parse", "HEAD"], text=True
        ).strip()
    else:
        raise ValueError("Initialize the Hermes Gadget submodule: git submodule update --init")
    if head != PIN:
        raise ValueError(f"The upstream submodule must be checked out at {PIN}")
    marker = output / ".stopwatch-build"
    identity = f"{PIN}\n{profile}\n".encode()
    if ble:
        identity += b"ble-dual-v1\n"
    if output.exists() and not marker.is_file() and any(output.iterdir()):
        raise ValueError("Build output exists and is not a StopWatch build tree")
    if marker.is_file() and marker.read_bytes() != identity:
        raise ValueError("Use separate build directories for distinct profiles and upstream pins")

    patches = {
        "firmware/core/CMakeLists.txt": [
            ("    src/app.cpp\n", "    src/app.cpp\n    src/token_monitor.cpp\n    src/token_monitor_app.cpp\n"),
            ("    src/i18n_es.cpp\n", "    src/i18n_es.cpp\n    src/i18n_zh.cpp\n"),
        ],
        "firmware/CMakeLists.txt": [
            ("add_subdirectory(core)\n", "add_subdirectory(core)\nhg_core_library(hg_core_cjk ON)\n"),
            ("target_link_libraries(hgsim PRIVATE hg_core)", "target_link_libraries(hgsim PRIVATE hg_core_cjk)"),
            ("  hg_core_library(hg_core_cjk ON)\n", ""),
            ("add_executable(hg_cjk_tests tests/main.cpp tests/test_cjk.cpp)",
             "add_executable(hg_cjk_tests tests/main.cpp tests/test_cjk.cpp tests/test_i18n.cpp)"),
            ("tests/test_power.cpp tests/test_ws185.cpp",
             "tests/test_power.cpp tests/test_token_monitor_ble.cpp tests/test_ws185.cpp"),
        ],
        "firmware/tests/test_i18n.cpp": [
            ("constexpr Panel kPanels[] = {\n",
             "constexpr Panel kPanels[] = {\n#if HG_CJK_FONT\n"
             "    {466, 466, true},  // This firmware enables the taller CJK lines on the StopWatch.\n"
             "#else\n"),
            ("// ESP32-S3-Touch-LCD-1.47 landscape (lcd.font_scale = 2 in board.cpp)\n};",
             "// ESP32-S3-Touch-LCD-1.47 landscape (lcd.font_scale = 2 in board.cpp)\n#endif\n};"),
        ],
        "firmware/tests/test_power.cpp": [
            ('TEST("StopWatch: supplies come on', '''TEST("StopWatch: status LED only changes its power configuration bit") {
  FakeStopWatch fake;
  fake.pm1[0x06] = 0xA5;
  auto control = fake.make();
  CHECK(control.set_status_led(true));
  CHECK_EQ(fake.pm1[0x06], 0xB5);
  CHECK(control.set_status_led(true));
  CHECK_EQ(fake.pm1_written.size(), 1u);
  CHECK(control.set_status_led(false));
  CHECK_EQ(fake.pm1[0x06], 0xA5);
  fake.pm1_fail = true;
  CHECK(!control.set_status_led(true));
  CHECK_EQ(fake.pm1_written.size(), 2u);
}

TEST("StopWatch: supplies come on'''),
        ],
        "firmware/core/include/hg/i18n.hpp": [
            ("{ En, Es, Count }", "{ En, Es, Zh, Count }"),
            ("constexpr size_t kLangCount = static_cast<size_t>(Lang::Count);",
             """#if HG_CJK_FONT
constexpr size_t kLangCount = static_cast<size_t>(Lang::Count);
#else
constexpr size_t kLangCount = static_cast<size_t>(Lang::Zh);
#endif"""),
        ],
        "firmware/core/src/i18n.cpp": [
            ("extern const size_t kSpanishCount;", "extern const size_t kSpanishCount;\nextern const Entry kChinese[];\nextern const size_t kChineseCount;"),
            ('    {"es", "Español"},', '    {"es", "Español"},\n#if HG_CJK_FONT\n    {"zh", "简体中文"},\n#endif'),
            ("    case Lang::Es: return {kSpanish, kSpanishCount};",
             "    case Lang::Es: return {kSpanish, kSpanishCount};\n#if HG_CJK_FONT\n"
             "    case Lang::Zh: return {kChinese, kChineseCount};\n#endif"),
        ],
        "firmware/core/include/hg/app.hpp": [
            ('#include "hg/ui.hpp"', '#include "hg/ui.hpp"\n#include "hg/token_monitor.hpp"'),
            ("  Menu menu_ = Menu::Closed;", "  bool open_settings_at(Menu item);\n  Menu menu_ = Menu::Closed;"),
            ("  void on_button(Button button, bool pressed, bool touch = false);",
             """  void on_button(Button button, bool pressed, bool touch = false);
  void token_monitor_enable(bool enabled, bool combined);
  std::function<bool(bool)> on_token_monitor_power_led;
  bool token_monitor_phone_source() const { return token_monitor_.enabled() && token_monitor_.using_phone(); }
  bool token_monitor_apply_phone(std::string_view body);
  bool token_monitor_can_fetch() const {
    return token_monitor_.enabled() && !token_monitor_.using_phone() && network_up_ && !tm_endpoint_.empty() && !in_turn();
  }
  const std::string& token_monitor_endpoint() const { return tm_endpoint_; }
  const std::string& token_monitor_token() const { return tm_token_; }
  uint32_t token_monitor_refresh_id() const { return token_monitor_.refresh_id(); }
  uint32_t token_monitor_refresh_seconds() const { return token_monitor_.refresh_seconds(); }
  void token_monitor_refresh_started() { token_monitor_.refresh_started(); }
  bool token_monitor_apply(std::string_view body, int status);
  bool token_monitor_touch(bool down, int x, int y, uint32_t when, bool allow_start);"""),
            ("  std::string server_url_;", """  std::string server_url_;
  stopwatch::TokenMonitor token_monitor_;
  std::string tm_endpoint_, tm_token_;
  bool token_monitor_rendered_ = false;
  bool tm_touch_wake_ = false;
  bool tm_ambient_ = false;
  bool tm_waiting_usb_ = false;
  uint32_t tm_ambient_since_ = 0;
  int tm_http_status_ = 0;
  bool tm_hermes_auth_failed_ = false;
  void token_monitor_load();
  void token_monitor_sync_language();
  bool token_monitor_set_language(stopwatch::Language language);
  bool token_monitor_set_interval(uint32_t seconds);
  bool token_monitor_set_source(stopwatch::DataSource source);
  bool token_monitor_set_ambient(stopwatch::AmbientSettings settings, const char* key, std::string_view value);
  bool token_monitor_set_ambient_mode(stopwatch::AmbientMode mode);
  bool token_monitor_set_ambient_seconds(bool duration, uint32_t seconds);
  void token_monitor_rest(uint32_t time);
  bool token_monitor_screen(const UiModel& model) const;
  stopwatch::HermesConnection token_monitor_hermes_connection() const;
  void token_monitor_update_menu();
  std::string token_monitor_command(std::string_view args);"""),
        ],
        "firmware/core/src/app.cpp": [
            ("  network_up_ = up;\n  network_detail_",
             "  if (token_monitor_.enabled() && !token_monitor_.using_phone() && up != network_up_)\n"
             "    token_monitor_.network_changed(up);\n"
             "  network_up_ = up;\n  network_detail_"),
            ("    fatal_ = message.empty() ? code : message;",
             "    fatal_ = message.empty() ? code : message;\n"
             '    tm_hermes_auth_failed_ = code == "auth_failed" || code == "bad_token";'),
            ("  display_dimmed_ = display_sleeping_ = false;",
             "  display_dimmed_ = display_sleeping_ = tm_ambient_ = tm_waiting_usb_ = false;"),
            ("  load_settings();\n  agent_profile_ =", "  token_monitor_load();\n  load_settings();\n  agent_profile_ ="),
            ("  lang_ = lang_auto_ ? hermes_lang_.value_or(i18n::Lang::En) : i18n::parse(language).value_or(i18n::Lang::En);",
             "  lang_ = lang_auto_ ? hermes_lang_.value_or(i18n::Lang::En) : i18n::parse(language).value_or(i18n::Lang::En);\n"
             "  token_monitor_sync_language();"),
            ("  if (lang_auto_) lang_ = hermes_lang_.value_or(i18n::Lang::En);",
             "  if (lang_auto_) {\n    lang_ = hermes_lang_.value_or(i18n::Lang::En);\n    token_monitor_sync_language();\n  }"),
            ("void App::connect_now() {\n  reconnect_pending_ = false;",
             """void App::connect_now() {
  reconnect_pending_ = false;
  if (token_monitor_.enabled() && !token_monitor_.combined()) {
    phase_ = Phase::NoNetwork;
    update_model();
    return;
  }"""),
            ("  if (ui_ && bench_ == Bench::None) ui_->mark_input();\n  if (!wifi_setup_text_.empty())",
             """  if (ui_ && bench_ == Bench::None) ui_->mark_input();
  if (token_monitor_rendered_ && !touch &&
      (button == Button::Up || button == Button::Down ||
       (!token_monitor_.combined() && (button == Button::Talk || button == Button::Cancel)))) {
    if (pressed) {
      const bool consumed_as_wake = wake_display();
      activity_at_ = now();
      clock_showing_ = false;
      if (!consumed_as_wake) {
        if (button == Button::Talk) token_monitor_.refresh();
        else token_monitor_.next(button == Button::Up ? -1 : 1);
      }
      update_model();
    }
    return;
  }
  if (!wifi_setup_text_.empty())"""),
            ("  power_tick();\n  motion_tick();",
             """  power_tick();
  if (token_monitor_rendered_ && !display_sleeping_)
    token_monitor_.draw(*hal_.display, t, network_up_, !tm_endpoint_.empty(), false, tm_ambient_);
  motion_tick();"""),
            ("  if (pressed && wake_display()) {",
             """  const bool talk_from_ambient = tm_ambient_ && token_monitor_.combined();
  if (pressed && wake_display()) {"""),
            ("talk_key && wake_talk_ && !face_down_", "talk_key && (wake_talk_ || talk_from_ambient) && !face_down_"),
            ('  if (cmd == "status") return "@status " + status_json();',
             '  if (cmd == "tm") return token_monitor_command(rest);\n  if (cmd == "status") return "@status " + status_json();'),
            ('    if (cmd == "factory-reset") {\n      for (const char* k : kSettingKeys)',
             '''    if (cmd == "factory-reset") {
      for (const char* key : {"tm_lang", "tm_interval", "tm_endpoint", "tm_token", "tm_ring_src", "tm_quota_view",
                              "tm_aod_mode", "tm_aod_delay", "tm_aod_time", "tm_power_led", "tm_data_src"})
        hal_.storage->erase(key);
      for (const char* k : kSettingKeys)'''),
            ('@help commands: status |', '@help commands: status | tm |'),
            ("      m.body = tr(Msg::PhonePairIntro, {name_});",
             """      m.body = token_monitor_.enabled()
          ? (lang_ == i18n::Lang::Zh ? "在手机上打开 Token Monitor Companion，选择 StopWatch。"
                                    : "Open Token Monitor Companion and select this StopWatch.")
          : tr(Msg::PhonePairIntro, {name_});"""),
        ],
        "firmware/core/src/app_phone.cpp": [
            ("  if (settings_open()) update_model();", "  if (settings_open() || token_monitor_.enabled()) update_model();"),
        ],
        "firmware/core/src/app_settings.cpp": [
            ("bool App::open_settings() {",
             "bool App::open_settings() { return open_settings_at(Menu::Volume); }\n\n"
             "bool App::open_settings_at(Menu item) {"),
            ("  menu_ = Menu::Volume;\n  power_off_armed_ = false;",
             "  menu_ = item;\n  power_off_armed_ = false;"),
            ("    case Menu::Language: {\n      // English,",
             """    case Menu::Language: {
      if (token_monitor_.enabled()) {
        token_monitor_set_language(lang_ == i18n::Lang::Zh ? stopwatch::Language::English
                                                          : stopwatch::Language::Chinese);
        break;
      }
      // English,"""),
        ],
        "firmware/core/src/app_perf.cpp": [
            ("  if (ui_ && bench_ == Bench::None) ui_->render(m);",
             """  if (!ui_ || bench_ != Bench::None) return;
  const bool watch = token_monitor_screen(m);
  if (watch) {
    if (!token_monitor_rendered_ && token_monitor_.ambient_settings().mode != stopwatch::AmbientMode::Off)
      activity_at_ = now();
    token_monitor_update_menu();
    token_monitor_.draw(*hal_.display, now(), network_up_, !tm_endpoint_.empty(), !token_monitor_rendered_, tm_ambient_);
  } else {
    if (tm_ambient_) {
      tm_ambient_ = false;
      activity_at_ = now();
      apply_backlight();
    }
    if (token_monitor_rendered_) ui_->invalidate();
    ui_->render(m);
  }
  token_monitor_rendered_ = watch;"""),
        ],
        "firmware/core/src/app_power.cpp": [
            ("    power_status_ = hal_.power->read();",
             """    power_status_ = hal_.power->read();
    token_monitor_.set_menu_battery(display_battery_percent(),
        power_status_ && power_status_->charging.value_or(false));"""),
            ("  if (display_dimmed_) level = std::min(level, 10);",
             "  if (display_dimmed_ || tm_ambient_) level = std::min(level, 10);"),
            ("  const bool sleeping = display_sleeping_;",
             """  const bool sleeping = display_sleeping_;
  const bool was_ambient = tm_ambient_;
  tm_ambient_ = tm_waiting_usb_ = false;"""),
            ("  if (display_dimmed_ || sleeping || was_clock) {",
             "  if (display_dimmed_ || sleeping || was_clock || was_ambient) {"),
            ("  return sleeping;", "  return sleeping || was_ambient;"),
            ("  if (display_sleeping_ || display_dimmed_) {",
             "  if (display_sleeping_ || display_dimmed_ || tm_ambient_) {"),
            ("  charging_notice_darkens_ = (display_sleeping_ && !screen_timeout_ms_) ||",
             "  charging_notice_darkens_ = (display_sleeping_ && !screen_timeout_ms_ && !tm_waiting_usb_) ||"),
            ("    if (display_sleeping_) {", "    if (display_sleeping_ || tm_ambient_) {"),
            ("  bool doze = false;\n  // Without a timeout, only a screen the power key turned off needs watching.\n"
             "  if (hal_.display && hal_.display->info().has_backlight && (screen_timeout_ms_ || display_sleeping_)) {",
             """  const bool tm_timeout = token_monitor_rendered_ && !face_down_ &&
      token_monitor_.ambient_settings().mode != stopwatch::AmbientMode::Off;
  bool doze = false;
  if (hal_.display && hal_.display->info().has_backlight &&
      (screen_timeout_ms_ || display_sleeping_ || tm_timeout)) {"""),
            ("    const bool busy = screen_busy();",
             """    const bool busy = screen_busy() || (tm_timeout && (token_monitor_.settings_open() ||
        token_monitor_.touching() || tm_touch_wake_));"""),
            ("    if (busy || (!settled && !display_sleeping_)) {",
             "    if (busy || (!tm_timeout && !settled && !display_sleeping_)) {"),
            ("      if (display_sleeping_ || display_dimmed_) wake_display();\n    } else if (idle && screen_timeout_ms_) {",
             """      if (display_sleeping_ || display_dimmed_ || tm_ambient_) wake_display();
    } else if (tm_timeout) {
      token_monitor_rest(now());
    } else if (idle && screen_timeout_ms_) {"""),
            ("  face_down_ = true;", "  face_down_ = true;\n  tm_ambient_ = tm_waiting_usb_ = false;"),
            ("  if (display_sleeping_) return true;  // face-down sleep holds this flag until the turn-over",
             "  if (display_sleeping_ || tm_ambient_) return true;"),
        ],
        "firmware/core/src/touch.cpp": [
            ("void TouchGestures::update(bool touching, int x, int y, uint32_t now_ms) {",
             """void TouchGestures::update(bool touching, int x, int y, uint32_t now_ms) {
  if (app_.token_monitor_touch(touching, x, y, now_ms, state_ == State::Idle)) return;"""),
        ],
        "firmware/drivers/stopwatch.hpp": [
            ("  bool set_amplifier(bool on);", "  bool set_amplifier(bool on);\n  bool set_status_led(bool on);"),
        ],
        "firmware/drivers/stopwatch.cpp": [
            ("bool StopWatchControl::set_amplifier(bool on) {",
             """bool StopWatchControl::set_status_led(bool on) {
  // M5PM1 PWR_CFG, STATUS_LED_EN. Preserve the other power settings.
  constexpr uint8_t kPowerConfig = 0x06;
  constexpr uint8_t kStatusLed = 1 << 4;
  return pm1_change(kPowerConfig, kStatusLed, on ? kStatusLed : 0);
}

bool StopWatchControl::set_amplifier(bool on) {"""),
        ],
        "firmware/esp32/main/port.hpp": [
            ("class StopWatchBoard final : public hg::Power {\n public:\n",
             "class StopWatchBoard final : public hg::Power {\n public:\n"
             "  bool set_status_led(bool on) { return control_ && control_->set_status_led(on); }\n"),
        ],
        "firmware/sim/src/hgsim.cpp": [
            ("  sim->app = std::make_unique<hg::App>(sim->hal, profile);",
             "  sim->app = std::make_unique<hg::App>(sim->hal, profile);\n"
             "  sim->app->on_token_monitor_power_led = [](bool) { return true; };\n"
             "  if (cfg->width == 466 && cfg->height == 466)\n"
             "    sim->app->on_phone_pair = [] { return true; };"),
        ],
        "firmware/esp32/main/CMakeLists.txt": [
            ('        "main.cpp"\n', '        "main.cpp"\n        "token_monitor_http.cpp"\n        "token_monitor_ble_port.cpp"\n'),
            ('        esp_http_server\n', '        esp_http_server\n        esp_http_client\n'),
        ],
        "firmware/esp32/main/main.cpp": [
            ('#include "port.hpp"', '#include "port.hpp"\n#include "token_monitor_http.hpp"\n'
             '#include "token_monitor_ble_port.hpp"\n#include "stopwatch_profile.hpp"'),
            ("  app.begin();\n", """#if CONFIG_HG_BOARD_STOPWATCH
  if (peripherals_ready) app.on_token_monitor_power_led = [](bool on) { return g_stopwatch.set_status_led(on); };
  app.token_monitor_enable(true, STOPWATCH_COMBINED);
#endif
  app.begin();
"""),
            ("  g_time.set_wanted(app.clock_enabled());  // SNTP only while the clock face is on",
             "  g_time.set_wanted(app.clock_enabled() || STOPWATCH_TLS_TIME);  // Set the clock for TLS."),
            ('    if (key == "clock") g_time.set_wanted(app.clock_enabled());',
             '    if (key == "clock") g_time.set_wanted(app.clock_enabled() || STOPWATCH_TLS_TIME);'),
            ("    app.tick();\n", "    hgp::token_monitor_http_tick(app);\n"
             "    hgp::token_monitor_ble_tick(app);\n    app.tick();\n"),
        ],
        "firmware/esp32/main/port_ble.cpp": [
            ('#include "esp_log.h"', '#include "esp_log.h"\n#include "token_monitor_ble_port.hpp"'),
            ("ble_uuid128_t g_service_uuid", """// 8ab50001-b091-42fc-b54f-c04e09de9dac and its data/status characteristics.
constexpr uint8_t kSnapshotUuidBase[16] = {
    0xac, 0x9d, 0xde, 0x09, 0x4e, 0xc0, 0x4f, 0xb5, 0xfc, 0x42, 0x91, 0xb0, 0, 0, 0xb5, 0x8a};
bool g_embedded = false;
bool g_snapshot_authenticated = false;  // NimBLE host task only
bool trusted(uint16_t conn);
ble_uuid128_t g_service_uuid"""),
            ("  std::memcpy(uuid.value, kUuidBase, sizeof(kUuidBase));",
             "  std::memcpy(uuid.value, g_embedded ? kSnapshotUuidBase : kUuidBase, sizeof(kUuidBase));"),
            ("    s.connected = g_conn.load() != kNone;",
             "    const auto conn = g_conn.load();\n"
             "    s.connected = conn != kNone && (!g_embedded || trusted(conn));"),
            ("bool trusted(uint16_t conn) {", "bool trusted(uint16_t conn) {\n"
             "  if (g_embedded && !g_snapshot_authenticated) return false;"),
            ("  ble_store_clear();", """  if (g_embedded) {
    g_snapshot_authenticated = false;
    token_monitor_ble_reset();
  }
  ble_store_clear();"""),
            ("    case BLE_GAP_EVENT_DISCONNECT:\n      g_conn = kNone;",
             "    case BLE_GAP_EVENT_DISCONNECT:\n"
             """      if (g_embedded) {
        g_snapshot_authenticated = false;
        token_monitor_ble_reset();
      }
      g_conn = kNone;"""),
            ("event->passkey.params.action != BLE_SM_IOACT_DISP || !g_pairing)",
             "event->passkey.params.action != BLE_SM_IOACT_DISP || !g_pairing || (g_embedded && bonds() != 0))"),
            ("        if (pairing_conn) {\n          ESP_LOGI(TAG, \"phone paired\");",
             "        if (g_embedded) g_snapshot_authenticated = d.sec_state.encrypted;\n"
             "        if (pairing_conn) {\n          ESP_LOGI(TAG, \"phone paired\");"),
            ("      if (event->enc_change.status == 0) ble_store_util_delete_peer(&d.peer_id_addr);",
             "      if (g_embedded) g_snapshot_authenticated = false;\n"
             "      if (event->enc_change.status == 0) ble_store_util_delete_peer(&d.peer_id_addr);"),
            ("      if (!g_pairing) return BLE_GAP_REPEAT_PAIRING_IGNORE;",
             "      if (!g_pairing || g_embedded) return BLE_GAP_REPEAT_PAIRING_IGNORE;"),
            ("int on_access(uint16_t conn, uint16_t, ble_gatt_access_ctxt* ctxt, void*) {",
             """int on_access(uint16_t conn, uint16_t, ble_gatt_access_ctxt* ctxt, void*) {
  if (g_embedded) {
    if (!trusted(conn)) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    return token_monitor_ble_access(ctxt);
  }"""),
            ("  g_synced = false;\n  ESP_LOGW(TAG,",
             """  g_synced = false;
  if (g_embedded) {
    token_monitor_ble_reset();
    g_snapshot_authenticated = false;
    g_conn = kNone;
    g_pairing_conn = kNone;
  }
  ESP_LOGW(TAG,"""),
            ("""  g_lines = xQueueCreate(2, sizeof(Line));
  if (!g_lines || xTaskCreate(worker, "hg_phone", 4096, nullptr, 4, nullptr) != pdPASS) {
    ESP_LOGE(TAG, "out of memory for the phone link");
    return false;
  }""",
             """  g_embedded = board_config().stopwatch;
  if (!g_embedded) {
    g_lines = xQueueCreate(2, sizeof(Line));
    if (!g_lines || xTaskCreate(worker, "hg_phone", 4096, nullptr, 4, nullptr) != pdPASS) {
      ESP_LOGE(TAG, "out of memory for the phone link");
      return false;
    }
  }"""),
            ("  g_chrs[1].flags = BLE_GATT_CHR_F_NOTIFY;",
             """  g_chrs[1].flags = g_embedded ? BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN
                                : BLE_GATT_CHR_F_NOTIFY;"""),
        ],
        "firmware/esp32/main/port_console.cpp": [
            ('"log", "face", "choose"};', '"log", "face", "choose", "tm"};'),
        ],
        "firmware/esp32/platformio.ini": [
            ("platform = espressif32\n", "platform = platformio/espressif32@8.0.0\n"),
            ("[env:m5stack-stopwatch]\nboard = esp32-s3-devkitc-1\n",
             "[env:m5stack-stopwatch]\nboard = esp32-s3-devkitc-1\nboard_build.partitions = partitions-stopwatch.csv\n"),
            ('    -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/m5stack-stopwatch/sdkconfig.defaults"\n',
             '    -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/m5stack-stopwatch/sdkconfig.defaults"\n'
             '    -DHG_CJK_FONT=ON\n'),
        ],
        "firmware/esp32/boards/m5stack-stopwatch/sdkconfig.defaults": [
            ('CONFIG_IDF_TARGET="esp32s3"\n',
             'CONFIG_IDF_TARGET="esp32s3"\nCONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions-stopwatch.csv"\n'),
        ],
    }
    if profile == "personal":
        tls_defaults = (
            "# Allocate TLS record buffers on demand for the simultaneous WSS and HTTPS clients.\n"
            "CONFIG_MBEDTLS_DYNAMIC_BUFFER=y\n"
        )
        if ble:
            tls_defaults += (
                "# Let the ESP-IDF allocator use PSRAM for large records and internal heap pressure.\n"
                "CONFIG_MBEDTLS_DEFAULT_MEM_ALLOC=y\n"
            )
        patches["firmware/esp32/boards/m5stack-stopwatch/sdkconfig.defaults"].append((
            "CONFIG_HG_BOARD_STOPWATCH=y\n",
            "CONFIG_HG_BOARD_STOPWATCH=y\n" + tls_defaults,
        ))
    overlays = {
        "firmware/core/include/hg/token_monitor.hpp": "token_monitor.hpp",
        "firmware/core/include/hg/token_monitor_ble.hpp": "token_monitor_ble.hpp",
        "firmware/tests/test_token_monitor_ble.cpp": "test_token_monitor_ble.cpp",
        "firmware/core/src/token_monitor.cpp": "token_monitor.cpp",
        "firmware/core/src/token_monitor_app.cpp": "token_monitor_app.cpp",
        "firmware/core/src/i18n_zh.cpp": "i18n_zh.cpp",
        "firmware/esp32/main/token_monitor_http.cpp": "token_monitor_http.cpp",
        "firmware/esp32/main/token_monitor_http.hpp": "token_monitor_http.hpp",
        "firmware/esp32/main/token_monitor_ble_port.cpp": "token_monitor_ble_port.cpp",
        "firmware/esp32/main/token_monitor_ble_port.hpp": "token_monitor_ble_port.hpp",
        "firmware/esp32/partitions-stopwatch.csv": "partitions-stopwatch.csv",
    }
    if ble:
        patches["firmware/esp32/boards/m5stack-stopwatch/sdkconfig.defaults"].append((
            "CONFIG_HG_BOARD_STOPWATCH=y\n",
            "CONFIG_HG_BOARD_STOPWATCH=y\n"
            "CONFIG_BT_ENABLED=y\n"
            "# CONFIG_BT_BLUEDROID_ENABLED is not set\n"
            "CONFIG_BT_NIMBLE_ENABLED=y\n"
            "# CONFIG_BT_NIMBLE_ROLE_CENTRAL is not set\n"
            "# CONFIG_BT_NIMBLE_ROLE_OBSERVER is not set\n"
            "CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1\n"
            "# CONFIG_BT_NIMBLE_SM_LEGACY is not set\n"
            "CONFIG_BT_NIMBLE_SM_SC_ONLY=1\n"
            "CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y\n"
            "CONFIG_BT_NIMBLE_NVS_PERSIST=y\n",
        ))
        patches["firmware/esp32/main/board.cpp"] = [
            ("  b.stopwatch = true;", "  b.stopwatch = true;\n  b.bluetooth = true;"),
        ]
        overlays["firmware/esp32/partitions-stopwatch.csv"] = "partitions-stopwatch-ble.csv"

    archive = subprocess.check_output(["git", "-C", str(UPSTREAM), "archive", "--format=tar", PIN])
    update(marker, identity)
    with tarfile.open(fileobj=io.BytesIO(archive)) as repo:
        for member in repo:
            if not member.isfile():
                continue
            rel = pathlib.PurePosixPath(member.name)
            if rel.is_absolute() or ".." in rel.parts:
                raise ValueError(f"Invalid upstream archive member: {rel}")
            data = repo.extractfile(member).read()
            if member.name in patches:
                text = data.decode("utf-8")
                for old, new in patches.pop(member.name):
                    text = insert(text, old, new, member.name)
                data = text.encode("utf-8")
            update(output / rel, data)
    if patches:
        raise ValueError(f"Missing upstream files for {', '.join(patches)}")
    for destination, source in overlays.items():
        update(output / destination, (ROOT / "firmware" / source).read_bytes())
    glyphs = dashboard_glyphs(
        (output / "firmware/core/src/font_cjk_data.cpp").read_text(encoding="utf-8"),
        (ROOT / "firmware/token_monitor.cpp").read_text(encoding="utf-8"),
    )
    update(output / "firmware/core/src/token_monitor_glyphs.inc", glyphs)
    definition = f"#pragma once\n#define STOPWATCH_COMBINED {int(profile == 'personal')}\n#if CONFIG_HG_BOARD_STOPWATCH\n#define STOPWATCH_TLS_TIME 1\n#else\n#define STOPWATCH_TLS_TIME 0\n#endif\n"
    update(output / "firmware/esp32/main/stopwatch_profile.hpp", definition.encode())
    print(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("watch", "personal"), default="watch")
    parser.add_argument("--output", type=pathlib.Path)
    parser.add_argument("--ble", action="store_true", help="Prepare the dual-source build with larger OTA slots")
    args = parser.parse_args()
    if args.ble and not args.output:
        parser.error("--ble requires a separate --output directory")
    prepare(args.output or ROOT / "build" / args.profile, args.profile, ble=args.ble)


if __name__ == "__main__":
    main()
