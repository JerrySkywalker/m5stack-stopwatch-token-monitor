// StopWatch Token Monitor dashboard. Runs in the same task as the Hermes UI.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hg/hal.hpp"
#include "hg/json.hpp"

namespace hg { class Canvas; }

namespace stopwatch {

constexpr size_t kMaxSnapshot = 8192;
constexpr uint32_t kDefaultRefreshSeconds = 60;
constexpr size_t kSavedDeviceIds = 24;
using DeviceOrder = std::vector<std::string>;
bool valid_device_id(std::string_view id);

enum class Language { English, Chinese };
enum class DataSource : uint8_t { Relay, Phone };
enum class AmbientMode : uint8_t { Off, Always, UsbOnly };
enum class QuotaView : uint8_t { Automatic, Short, Cycle };
enum class HermesConnection : uint8_t { NotConfigured, Offline, Connecting, Pairing, Online, AuthFailed, Error };
enum class RelayState : uint8_t {
  NotConfigured, Offline, Waiting, Refreshing, Current, Cached, AuthFailed, Unavailable, InvalidData,
};
const char* hermes_connection_name(HermesConnection connection);
const char* relay_state_name(RelayState state);
enum class TouchAction {
  None, HermesSettings, WifiSetup, Brightness, Volume, Language, Interval, RingProvider,
  AmbientMode, AmbientDelay, AmbientDuration, PowerLed, ShortQuotas, CycleQuotas,
  SourceRelay, SourcePhone, PairPhone, ForgetPhone,
  SaveDeviceOrder,
};

struct AmbientSettings {
  AmbientMode mode = AmbientMode::Off;
  uint32_t delay_seconds = 30;
  uint32_t duration_seconds = 0;
};

bool valid_refresh_seconds(uint32_t seconds);
uint32_t next_refresh_seconds(uint32_t seconds);
bool valid_ambient_seconds(bool duration, uint32_t seconds);
uint32_t next_ambient_seconds(bool duration, uint32_t seconds);
const char* ambient_mode_name(AmbientMode mode);

class TokenMonitor {
 public:
  void enable(bool enabled, bool combined);
  bool enabled() const { return enabled_; }
  bool combined() const { return combined_; }
  bool hidden() const { return hidden_; }
  void hide(bool hidden);
  bool ingest(std::string_view body, uint32_t now);
  void failure(RelayState result);
  void refresh_started();
  void network_changed(bool up);
  RelayState relay_state(uint32_t now, bool network, bool configured) const;
  void reset();
  void next(int step);
  void detail();
  void set_quota_view(QuotaView view, uint32_t now);
  bool cycle_quotas() const { return cycle_quotas_; }
  size_t quota_count() const;
  void open_settings(bool open);
  bool settings_open() const { return settings_page_ != SettingsPage::Closed; }
  void set_language(Language language);
  Language language() const { return language_; }
  void set_refresh_seconds(uint32_t seconds);
  uint32_t refresh_seconds() const { return refresh_seconds_; }
  const AmbientSettings& ambient_settings() const { return ambient_settings_; }
  void set_ambient_settings(AmbientSettings settings);
  std::optional<bool> power_led() const { return power_led_; }
  void set_power_led(bool on) { power_led_ = on; dirty_ = true; }
  DataSource data_source() const { return data_source_; }
  bool using_phone() const { return data_source_ == DataSource::Phone; }
  void set_data_source(DataSource source);
  void set_phone_status(bool available, bool paired, bool connected);
  void set_device_order(DeviceOrder order);
  const DeviceOrder& device_order_draft() const { return device_order_draft_; }
  size_t device_order_count() const { return device_order_.size(); }
  void finish_device_order(bool saved);
  void set_ring_provider(std::string_view provider, uint32_t now);
  const std::string& ring_provider() const { return ring_provider_; }
  void refresh();
  uint32_t refresh_id() const { return refresh_id_; }
  bool has_data() const { return data_.is_object(); }
  int64_t snapshot_as_of() const { return data_["asOf"].as_int(); }
  const char* page_name() const;
  const char* dashboard_page() const;
  size_t detail_page() const { return detail_; }
  void set_menu_status(HermesConnection connection, bool wifi_setup, bool speaker);
  void set_menu_battery(std::optional<uint8_t> percent, bool charging);
  void draw(hg::Display& display, uint32_t now, bool network, bool relay_configured, bool force, bool ambient);
  TouchAction touch(bool down, int x, int y, uint32_t now, std::string_view& provider);
  void cancel_touch() { touching_ = false; }
  bool touching() const { return touching_; }

 private:
  enum class SettingsPage { Closed, General, Ring, Ambient, Source, Devices };
  enum class MenuPage { Closed, Main, Monitor, Hermes, Device };

  struct MenuButton {
    int x;
    int y;
    int width;
    int height;

    bool contains(int px, int py) const {
      return px >= x && px < x + width && py >= y && py < y + height;
    }
  };

  int menu_button_count() const;
  MenuButton menu_button(int index) const;
  void menu_back();
  TouchAction menu_select(int row);
  void draw_menu(hg::Canvas& canvas, bool zh, bool network, RelayState relay) const;
  void update_quota_view(uint32_t now);
  bool snapshot_stale(uint32_t now, bool network) const;

  hg::json::Value data_;
  std::string ring_provider_;
  uint32_t received_at_ = 0;
  uint32_t refresh_id_ = 0;
  uint32_t last_frame_ = 0;
  uint32_t refresh_seconds_ = kDefaultRefreshSeconds;
  AmbientSettings ambient_settings_;
  std::optional<bool> power_led_;
  DataSource data_source_ = DataSource::Relay;
  bool phone_available_ = false, phone_paired_ = false, phone_connected_ = false;
  bool confirm_forget_phone_ = false;
  Language language_ = Language::English;
  int page_ = 0;
  size_t detail_ = 0;
  bool enabled_ = false;
  bool combined_ = true;
  bool hidden_ = false;
  MenuPage menu_page_ = MenuPage::Closed;
  HermesConnection hermes_connection_ = HermesConnection::NotConfigured;
  std::optional<uint8_t> menu_battery_;
  bool menu_charging_ = false;
  bool wifi_setup_ = false;
  bool speaker_ = false;
  SettingsPage settings_page_ = SettingsPage::Closed;
  DeviceOrder device_order_;
  DeviceOrder device_order_draft_;
  size_t device_order_page_ = 0;
  bool device_order_save_failed_ = false;
  size_t provider_page_ = 0;
  QuotaView quota_view_ = QuotaView::Automatic;
  bool cycle_quotas_ = false;
  bool dirty_ = true;
  bool last_ambient_ = false;
  RelayState relay_result_ = RelayState::Waiting;
  bool refreshing_ = false;
  bool network_ = false;
  bool touching_ = false;
  uint32_t touch_at_ = 0;
  int first_x_ = 0, first_y_ = 0, last_x_ = 0, last_y_ = 0;
};

}  // namespace stopwatch
