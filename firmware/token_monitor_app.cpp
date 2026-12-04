#include "hg/app.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace hg {
namespace {

constexpr std::string_view kPath = "/watch/v1/snapshot";
constexpr size_t kMaxEndpoint = 190;
constexpr size_t kMaxToken = 192;

std::string device_order_key(std::string_view endpoint) {
  uint64_t hash = 14695981039346656037ull;
  for (unsigned char byte : endpoint) hash = (hash ^ byte) * 1099511628211ull;
  char key[16];
  std::snprintf(key, sizeof(key), "td_%012llx", static_cast<unsigned long long>(hash & 0xffffffffffffull));
  return key;
}

stopwatch::DeviceOrder read_device_order(std::string_view endpoint, std::string_view encoded) {
  json::Value parsed;
  stopwatch::DeviceOrder result;
  if (!json::parse(encoded, parsed, nullptr, 4) || parsed["relay"].as_string() != endpoint) return result;
  const auto& ids = parsed["ids"];
  for (size_t i = 0; i < std::min(ids.size(), stopwatch::kSavedDeviceIds); ++i) {
    const auto& id = ids[i].as_string();
    if (stopwatch::valid_device_id(id) && std::find(result.begin(), result.end(), id) == result.end()) {
      result.push_back(id);
    }
  }
  return result;
}

std::string encode_device_order(std::string_view endpoint, const stopwatch::DeviceOrder& order) {
  auto stored = json::Value::object();
  auto ids = json::Value::array();
  for (const auto& id : order) ids.push(id);
  stored.set("relay", endpoint).set("ids", std::move(ids));
  return stored.dump();
}

std::optional<uint32_t> parse_seconds(std::string_view value) {
  if (value.empty()) return std::nullopt;
  uint32_t seconds = 0;
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seconds);
  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) return std::nullopt;
  return seconds;
}

uint32_t refresh_seconds(std::string_view value) {
  const auto seconds = parse_seconds(value);
  return seconds && stopwatch::valid_refresh_seconds(*seconds) ? *seconds : 0;
}

constexpr const char* kAmbientModeKey = "tm_aod_mode";
constexpr const char* kAmbientDelayKey = "tm_aod_delay";
constexpr const char* kAmbientDurationKey = "tm_aod_time";
constexpr const char* kPowerLedKey = "tm_power_led";
constexpr const char* kSourceKey = "tm_data_src";
constexpr const char* kQuotaViewKey = "tm_quota_view";

std::optional<stopwatch::AmbientMode> parse_ambient_mode(std::string_view value) {
  using Mode = stopwatch::AmbientMode;
  for (const auto mode : {Mode::Off, Mode::Always, Mode::UsbOnly})
    if (value == stopwatch::ambient_mode_name(mode)) return mode;
  return std::nullopt;
}

bool clean_token(std::string_view token) {
  return token.size() <= kMaxToken &&
         std::all_of(token.begin(), token.end(), [](unsigned char ch) { return ch >= 33 && ch <= 126; });
}

bool private_ipv4(std::string_view host) {
  int octet[4]{};
  for (int i = 0; i < 4; ++i) {
    const auto pos = host.find('.');
    const auto text = host.substr(0, pos);
    if (text.empty() || text.size() > 3 ||
        !std::all_of(text.begin(), text.end(), [](unsigned char ch) { return std::isdigit(ch); }))
      return false;
    octet[i] = std::atoi(std::string(text).c_str());
    if (octet[i] > 255 || (i < 3) != (pos != std::string_view::npos)) return false;
    if (i < 3) host.remove_prefix(pos + 1);
  }
  return octet[0] == 10 || octet[0] == 127 || (octet[0] == 192 && octet[1] == 168) ||
         (octet[0] == 172 && octet[1] >= 16 && octet[1] <= 31);
}

bool endpoint_valid(std::string_view endpoint, bool lab) {
  if (endpoint.size() > kMaxEndpoint || endpoint.size() <= kPath.size() ||
      endpoint.substr(endpoint.size() - kPath.size()) != kPath ||
      endpoint.find_first_of("?#@\\") != std::string_view::npos ||
      !clean_token(endpoint)) return false;
  if (endpoint.substr(0, 8) == "https://")
    return !lab && endpoint.size() > 8 + kPath.size() && endpoint[8] != '/';
  if (!lab || endpoint.substr(0, 7) != "http://") return false;
  const auto authority = endpoint.substr(7, endpoint.find('/', 7) - 7);
  return private_ipv4(authority.substr(0, authority.find(':')));
}

}  // namespace

void App::token_monitor_enable(bool enabled, bool combined) {
  const bool supports_dashboard = hal_.display && hal_.display->info().width == 466 &&
      hal_.display->info().height == 466 && hal_.display->framebuffer_rows() == 0;
  token_monitor_.enable(enabled && supports_dashboard, combined);
}

void App::token_monitor_load() {
  if (!token_monitor_.enabled()) return;
  // Preserve the dashboard's previous explicit choice when upgrading.
  const auto legacy_language = setting("tm_lang");
  if (hal_.storage && (legacy_language == "zh" || legacy_language == "en") &&
      hal_.storage->set("language", legacy_language)) {
    hal_.storage->erase("tm_lang");
  }
  auto endpoint = setting("tm_endpoint");
  auto token = setting("tm_token");
  if (const auto seconds = refresh_seconds(setting("tm_interval")))
    token_monitor_.set_refresh_seconds(seconds);
  stopwatch::AmbientSettings ambient;
  if (const auto mode = parse_ambient_mode(setting(kAmbientModeKey))) ambient.mode = *mode;
  if (const auto delay = parse_seconds(setting(kAmbientDelayKey)); delay && stopwatch::valid_ambient_seconds(false, *delay))
    ambient.delay_seconds = *delay;
  if (const auto duration = parse_seconds(setting(kAmbientDurationKey));
      duration && stopwatch::valid_ambient_seconds(true, *duration))
    ambient.duration_seconds = *duration;
  token_monitor_.set_ambient_settings(ambient);
  const bool led_on = setting(kPowerLedKey) != "off";
  if (on_token_monitor_power_led && on_token_monitor_power_led(led_on)) token_monitor_.set_power_led(led_on);
  if (on_phone_pair && setting(kSourceKey) == "phone")
    token_monitor_.set_data_source(stopwatch::DataSource::Phone);
  const auto view = setting(kQuotaViewKey);
  using QuotaView = stopwatch::QuotaView;
  token_monitor_.set_quota_view(view == "cycle" ? QuotaView::Cycle :
                               view == "short" ? QuotaView::Short : QuotaView::Automatic, now());
  const auto provider = setting("tm_ring_src");
  if (provider.size() <= 26) token_monitor_.set_ring_provider(provider, now());
  const bool lab = endpoint.substr(0, 7) == "http://";
  if (endpoint_valid(endpoint, lab)) tm_endpoint_ = std::move(endpoint);
  if (!lab && clean_token(token)) tm_token_ = std::move(token);
  token_monitor_.set_device_order(read_device_order(tm_endpoint_, setting(device_order_key(tm_endpoint_))));
}

void App::token_monitor_sync_language() {
  token_monitor_.set_language(lang_ == i18n::Lang::Zh ? stopwatch::Language::Chinese
                                                     : stopwatch::Language::English);
}

bool App::token_monitor_set_language(stopwatch::Language language) {
  const char* code = language == stopwatch::Language::Chinese ? "zh" : "en";
  return console(std::string("set language ") + code) == "@ok language";
}

bool App::token_monitor_set_interval(uint32_t seconds) {
  if (seconds == token_monitor_.refresh_seconds()) return true;
  if (!hal_.storage || !hal_.storage->set("tm_interval", std::to_string(seconds))) return false;
  token_monitor_.set_refresh_seconds(seconds);
  return true;
}

bool App::token_monitor_set_ambient(stopwatch::AmbientSettings settings, const char* key,
                                    std::string_view value) {
  if (!hal_.storage || !hal_.storage->set(key, value)) return false;
  token_monitor_.set_ambient_settings(settings);
  wake_display();
  return true;
}

bool App::token_monitor_set_ambient_mode(stopwatch::AmbientMode mode) {
  auto settings = token_monitor_.ambient_settings();
  settings.mode = mode;
  return token_monitor_set_ambient(settings, kAmbientModeKey, stopwatch::ambient_mode_name(mode));
}

bool App::token_monitor_set_ambient_seconds(bool duration, uint32_t seconds) {
  auto settings = token_monitor_.ambient_settings();
  (duration ? settings.duration_seconds : settings.delay_seconds) = seconds;
  return token_monitor_set_ambient(settings, duration ? kAmbientDurationKey : kAmbientDelayKey,
                                   std::to_string(seconds));
}

void App::token_monitor_rest(uint32_t time) {
  using Mode = stopwatch::AmbientMode;
  const auto& settings = token_monitor_.ambient_settings();
  const bool allowed = settings.mode == Mode::Always || (settings.mode == Mode::UsbOnly && plugged_ == true);
  if (tm_ambient_) {
    const bool expired = settings.duration_seconds && time - tm_ambient_since_ >= settings.duration_seconds * 1000;
    if (allowed && !expired) return;
    tm_ambient_ = false;
    tm_waiting_usb_ = !expired && settings.mode == Mode::UsbOnly;
    display_sleeping_ = true;
  } else {
    if (display_sleeping_ && !(tm_waiting_usb_ && allowed)) return;
    if (time - activity_at_ < settings.delay_seconds * 1000) return;
    clock_showing_ = false;
    display_dimmed_ = false;
    tm_ambient_ = allowed;
    tm_waiting_usb_ = !allowed && settings.mode == Mode::UsbOnly;
    display_sleeping_ = !allowed;
    tm_ambient_since_ = time;
  }
  apply_backlight();
}

bool App::token_monitor_screen(const UiModel& model) const {
  if (!token_monitor_.enabled() || token_monitor_.hidden()) return false;
  const auto screen = model.screen;
  if (screen == Screen::Ready && token_monitor_.combined() && !model.hero) return false;
  return screen == Screen::Ready || screen == Screen::Offline || screen == Screen::Clock ||
         screen == Screen::Connecting || screen == Screen::Error;
}

stopwatch::HermesConnection App::token_monitor_hermes_connection() const {
  using Connection = stopwatch::HermesConnection;
  if (!token_monitor_.combined() || server_url_.empty()) return Connection::NotConfigured;
  if (!network_up_) return Connection::Offline;
  if (!fatal_.empty()) return tm_hermes_auth_failed_ ? Connection::AuthFailed : Connection::Error;
  if (phase_ == Phase::Online) return paired_ ? Connection::Online : Connection::Pairing;
  return Connection::Connecting;
}

void App::token_monitor_update_menu() {
  token_monitor_.set_menu_status(token_monitor_hermes_connection(), static_cast<bool>(on_wifi_setup),
                                 hal_.speaker != nullptr);
  token_monitor_.set_phone_status(static_cast<bool>(on_phone_pair), phones_paired_ != 0, phone_connected_);
}

bool App::token_monitor_set_source(stopwatch::DataSource source) {
  if ((source == stopwatch::DataSource::Phone && !on_phone_pair) || !hal_.storage) return false;
  if (token_monitor_.data_source() == source) return true;
  if (!hal_.storage->set(kSourceKey, source == stopwatch::DataSource::Phone ? "phone" : "relay")) return false;
  token_monitor_.set_data_source(source);
  tm_http_status_ = 0;
  return true;
}

bool App::token_monitor_touch(bool down, int x, int y, uint32_t when, bool allow_start) {
  if (tm_touch_wake_) {
    if (!down) tm_touch_wake_ = false;
    return true;
  }
  if (!token_monitor_.touching()) {
    if (!down || !allow_start || !token_monitor_rendered_) return false;
    if (touch_ignored()) return false;
    if (wake_display()) {
      tm_touch_wake_ = true;
      return true;
    }
  }
  if (!token_monitor_rendered_ && token_monitor_.touching()) {
    if (!down) token_monitor_.cancel_touch();
    return true;
  }
  activity_at_ = now();
  clock_showing_ = false;
  std::string_view provider;
  const auto action = token_monitor_.touch(down, x, y, when, provider);
  switch (action) {
    case stopwatch::TouchAction::HermesSettings:
      open_settings();
      break;
    case stopwatch::TouchAction::WifiSetup:
      start_wifi_setup();
      break;
    case stopwatch::TouchAction::Brightness:
      open_settings_at(Menu::Brightness);
      break;
    case stopwatch::TouchAction::Volume:
      open_settings_at(Menu::Volume);
      break;
    case stopwatch::TouchAction::SourceRelay:
    case stopwatch::TouchAction::SourcePhone:
      token_monitor_set_source(action == stopwatch::TouchAction::SourcePhone ? stopwatch::DataSource::Phone
                                                                             : stopwatch::DataSource::Relay);
      break;
    case stopwatch::TouchAction::SaveDeviceOrder: {
      const bool saved = !tm_endpoint_.empty() && hal_.storage &&
          hal_.storage->set(device_order_key(tm_endpoint_),
                            encode_device_order(tm_endpoint_, token_monitor_.device_order_draft()));
      token_monitor_.finish_device_order(saved);
      break;
    }
    case stopwatch::TouchAction::PairPhone:
      start_phone_pairing();
      break;
    case stopwatch::TouchAction::ForgetPhone:
      if (on_phone_forget) on_phone_forget();
      on_phone_status(0, false);
      if (token_monitor_.using_phone()) token_monitor_.reset();
      break;
    case stopwatch::TouchAction::Language:
      token_monitor_set_language(token_monitor_.language() == stopwatch::Language::English
                                     ? stopwatch::Language::Chinese : stopwatch::Language::English);
      break;
    case stopwatch::TouchAction::Interval:
      token_monitor_set_interval(stopwatch::next_refresh_seconds(token_monitor_.refresh_seconds()));
      break;
    case stopwatch::TouchAction::AmbientMode: {
      using Mode = stopwatch::AmbientMode;
      const auto mode = token_monitor_.ambient_settings().mode;
      token_monitor_set_ambient_mode(mode == Mode::Off ? Mode::Always : mode == Mode::Always ? Mode::UsbOnly : Mode::Off);
      break;
    }
    case stopwatch::TouchAction::AmbientDelay:
    case stopwatch::TouchAction::AmbientDuration: {
      const bool duration = action == stopwatch::TouchAction::AmbientDuration;
      const auto& settings = token_monitor_.ambient_settings();
      const uint32_t seconds = duration ? settings.duration_seconds : settings.delay_seconds;
      token_monitor_set_ambient_seconds(duration, stopwatch::next_ambient_seconds(duration, seconds));
      break;
    }
    case stopwatch::TouchAction::PowerLed: {
      const auto previous = token_monitor_.power_led();
      if (!previous.has_value() || !hal_.storage || !on_token_monitor_power_led) break;
      const bool on = !*previous;
      if (!on_token_monitor_power_led(on)) break;
      if (hal_.storage->set(kPowerLedKey, on ? "on" : "off") || !on_token_monitor_power_led(*previous))
        token_monitor_.set_power_led(on);
      break;
    }
    case stopwatch::TouchAction::RingProvider:
      if (provider == token_monitor_.ring_provider() ||
          (hal_.storage && hal_.storage->set("tm_ring_src", provider))) {
        token_monitor_.set_ring_provider(provider, now());
        token_monitor_.open_settings(true);
      }
      break;
    case stopwatch::TouchAction::ShortQuotas:
    case stopwatch::TouchAction::CycleQuotas: {
      const bool cycle = action == stopwatch::TouchAction::CycleQuotas;
      const std::string_view view = cycle ? "cycle" : "short";
      if (hal_.storage && setting(kQuotaViewKey) != view) hal_.storage->set(kQuotaViewKey, view);
      token_monitor_.set_quota_view(cycle ? stopwatch::QuotaView::Cycle : stopwatch::QuotaView::Short, now());
      break;
    }
    case stopwatch::TouchAction::None:
      break;
  }
  if (!down) update_model();
  return true;
}

bool App::token_monitor_apply(std::string_view body, int status) {
  if (token_monitor_.using_phone()) return false;
  tm_http_status_ = status;
  const bool ok = status == 200 && token_monitor_.ingest(body, now());
  if (status != 200) {
    using State = stopwatch::RelayState;
    token_monitor_.failure(status == 401 || status == 403 ? State::AuthFailed : State::Unavailable);
  }
  update_model();
  return ok;
}

bool App::token_monitor_apply_phone(std::string_view body) {
  if (!token_monitor_phone_source() || !phone_connected_) return false;
  const bool applied = token_monitor_.ingest(body, now());
  update_model();
  return applied;
}

std::string App::token_monitor_command(std::string_view args) {
#if !defined(ESP_PLATFORM)
  if (args == "mode combined" || args == "mode watch" || args == "mode off") {
    token_monitor_enable(args != "mode off", args != "mode watch");
    token_monitor_load();
    load_settings();
    update_model();
    return "@ok simulator mode";
  }
#endif
  if (!token_monitor_.enabled()) return "@error Token Monitor is unavailable";
  if (args.empty() || args == "status") {
    auto result = json::Value::object();
    result.set("page", token_monitor_.page_name())
        .set("dashboard_page", token_monitor_.dashboard_page())
        .set("detail_page", static_cast<int>(token_monitor_.detail_page()))
        .set("visible", token_monitor_rendered_)
        .set("data", token_monitor_.has_data())
        .set("snapshot_as_of", token_monitor_.snapshot_as_of())
        .set("wifi_online", network_up_)
        .set("relay_poll_ready", token_monitor_can_fetch())
        .set("data_source", token_monitor_.using_phone() ? "phone" : "relay")
        .set("device_order_count", static_cast<int>(token_monitor_.device_order_count()))
        .set("phone_connected", phone_connected_)
        .set("relay_state", stopwatch::relay_state_name(
            token_monitor_.relay_state(now(), network_up_, !tm_endpoint_.empty())))
        .set("hermes_state", stopwatch::hermes_connection_name(token_monitor_hermes_connection()))
        .set("relay_configured", !tm_endpoint_.empty())
        .set("authenticated", !tm_token_.empty())
        .set("language", token_monitor_.language() == stopwatch::Language::Chinese ? "zh" : "en")
        .set("quota_view", token_monitor_.cycle_quotas() ? "cycle" : "short")
        .set("quota_count", static_cast<int>(token_monitor_.quota_count()))
        .set("ring_provider", token_monitor_.ring_provider())
        .set("interval_seconds", token_monitor_.refresh_seconds())
        .set("ambient_mode", stopwatch::ambient_mode_name(token_monitor_.ambient_settings().mode))
        .set("ambient_delay_seconds", token_monitor_.ambient_settings().delay_seconds)
        .set("ambient_duration_seconds", token_monitor_.ambient_settings().duration_seconds)
        .set("power_led", token_monitor_.power_led().has_value()
            ? json::Value(*token_monitor_.power_led()) : json::Value())
        .set("display_mode", display_sleeping_ ? "off" : tm_ambient_ ? "ambient" : "active")
        .set("status", tm_http_status_)
        .set("refresh_requested", token_monitor_.refresh_id());
    return "@tm " + result.dump();
  }
  if (args == "refresh") token_monitor_.refresh();
  else if (args == "settings" || args == "back") token_monitor_.open_settings(args == "settings");
  else if (args == "source relay" || args == "source phone") {
    if (!token_monitor_set_source(args == "source phone" ? stopwatch::DataSource::Phone : stopwatch::DataSource::Relay))
      return "@error unable to select data source";
  }
  else if (args == "language en" || args == "language zh") {
    if (!token_monitor_set_language(args == "language zh" ? stopwatch::Language::Chinese
                                                          : stopwatch::Language::English))
      return "@error unable to store language";
  } else if (args.substr(0, 9) == "interval ") {
    const auto seconds = refresh_seconds(args.substr(9));
    if (!seconds) return "@error refresh interval must be 30, 60, 120, 300 or 900 seconds";
    if (!token_monitor_set_interval(seconds)) return "@error unable to store refresh interval";
  } else if (args.substr(0, 8) == "ambient ") {
    const auto mode = parse_ambient_mode(args.substr(8));
    if (!mode) return "@error ambient mode must be off, always or usb";
    if (!token_monitor_set_ambient_mode(*mode)) return "@error unable to store ambient mode";
  } else if (args.substr(0, 14) == "ambient-delay " || args.substr(0, 17) == "ambient-duration ") {
    const bool duration = args.substr(0, 17) == "ambient-duration ";
    const auto seconds = parse_seconds(args.substr(duration ? 17 : 14));
    if (!seconds || !stopwatch::valid_ambient_seconds(duration, *seconds))
      return "@error unsupported ambient time";
    if (!token_monitor_set_ambient_seconds(duration, *seconds)) return "@error unable to store ambient time";
  } else if (args == "next") token_monitor_.next(1);
  else if (args == "previous") token_monitor_.next(-1);
  else if (args == "detail") token_monitor_.detail();
  else if (args == "show" || args == "hide") token_monitor_.hide(args == "hide");
#if !defined(ESP_PLATFORM)
  else if (args == "phone-link up" || args == "phone-link down") {
    on_phone_status(1, args == "phone-link up");
  }
  else if (args.substr(0, 13) == "inject-phone ")
    return token_monitor_apply_phone(args.substr(13)) ? "@ok snapshot" : "@error invalid phone snapshot";
  else if (args.substr(0, 7) == "inject ")
    return token_monitor_apply(args.substr(7), 200) ? "@ok snapshot" : "@error invalid snapshot";
  else if (args == "inject-start") {
    token_monitor_refresh_started();
    update_model();
    return "@ok simulated relay refresh";
  } else if (args == "inject-error" || args.substr(0, 14) == "inject-status ") {
    const auto status = args == "inject-error" ? std::optional<uint32_t>(503) : parse_seconds(args.substr(14));
    if (!status || *status < 400 || *status > 599) return "@error invalid simulated HTTP status";
    token_monitor_apply({}, static_cast<int>(*status));
    return "@ok simulated relay failure";
  }
#endif
  else if (args.substr(0, 9) == "endpoint " || args.substr(0, 4) == "lab " || args == "clear-endpoint") {
    const bool lab = args.substr(0, 4) == "lab ";
    const auto endpoint = args == "clear-endpoint" ? std::string_view() : args.substr(lab ? 4 : 9);
    if (!tm_token_.empty() && endpoint != tm_endpoint_)
      return "@error clear the device token before changing endpoints";
    if (!endpoint.empty() && !endpoint_valid(endpoint, lab))
      return "@error HTTPS endpoint or private lab HTTP without a token is required";
    if (!hal_.storage || !hal_.storage->set("tm_endpoint", endpoint))
      return "@error unable to store endpoint";
    tm_endpoint_ = endpoint;
    token_monitor_.set_device_order(read_device_order(tm_endpoint_, setting(device_order_key(tm_endpoint_))));
    tm_http_status_ = 0;
    if (!token_monitor_.using_phone()) token_monitor_.reset();
  } else if (args.substr(0, 6) == "token " || args == "clear-token") {
    const auto token = args == "clear-token" ? std::string_view() : args.substr(6);
    if (!clean_token(token) || (!token.empty() && tm_endpoint_.substr(0, 8) != "https://"))
      return "@error a valid token and HTTPS endpoint are required";
    if (!hal_.storage || !hal_.storage->set("tm_token", token))
      return "@error unable to store token";
    tm_token_ = token;
    tm_http_status_ = 0;
    if (!token_monitor_.using_phone()) token_monitor_.reset();
  } else {
    return "@error tm status | endpoint <HTTPS URL> | lab <private HTTP URL> | token <value> | "
           "clear-token | clear-endpoint | settings | back | language en/zh | "
           "interval <seconds> | ambient off/always/usb | ambient-delay <seconds> | ambient-duration <seconds> | "
           "source relay/phone | refresh | next | previous | detail | show | hide";
  }
  update_model();
  return "@ok Token Monitor";
}

}  // namespace hg
