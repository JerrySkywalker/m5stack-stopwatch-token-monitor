#include "hg/token_monitor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

#include "hg/canvas.hpp"
#include "hg/font.hpp"
#include "hg/font_cjk.hpp"

namespace stopwatch {
namespace {

using hg::Canvas;
using hg::json::Value;

constexpr size_t kQuotaRows = 4;
constexpr size_t kLegacyQuotaRows = 12;
constexpr int kQuotaTabsY = 118;
constexpr int kQuotaTabsHeight = 30;
constexpr size_t kDeviceRows = 4;
constexpr size_t kDeviceLimit = 12;
constexpr int kDeviceOrderTop = 357;
constexpr int kDeviceOrderHeight = 29;
constexpr const char* kPages[] = {"Overview", "Quotas", "Trend", "Devices"};
constexpr const char* kPagesZh[] = {"总览", "剩余额度", "趋势", "设备"};
constexpr std::array<uint32_t, 5> kIntervals{30, kDefaultRefreshSeconds, 120, 300, 900};
constexpr std::array<uint32_t, 6> kAmbientDelays{10, 15, 30, 60, 120, 300};
constexpr std::array<uint32_t, 7> kAmbientDurations{15, 30, 60, 120, 300, 900, 0};
constexpr int kSettingsTop = 126;
constexpr int kSettingsStep = 54;
constexpr int kSettingsHeight = 45;
constexpr int kMenuButtonX = 108;
constexpr int kSettingsButtonX = 358;
constexpr int kHeaderButtonY = 92;
constexpr int kHeaderButtonWidth = 58;
constexpr int kHeaderButtonHeight = 46;
constexpr int kReturnLeft = 154;
constexpr int kReturnTop = 392;
constexpr int kReturnWidth = 158;
constexpr int kReturnHeight = 48;
constexpr int kPickerTop = 124;
constexpr int kPickerStep = 39;
constexpr int kPickerHeight = 33;
constexpr size_t kProviderRows = 6;
constexpr uint16_t kBackground = hg::rgb565(0, 0, 0);
constexpr uint16_t kPanel = hg::rgb565(16, 21, 31);
constexpr uint16_t kTrack = hg::rgb565(39, 47, 63);
constexpr uint16_t kBright = hg::rgb565(240, 244, 252);
constexpr uint16_t kMuted = hg::rgb565(155, 170, 192);
constexpr uint16_t kAccent = hg::rgb565(169, 191, 221);
constexpr uint16_t kNeutral = hg::rgb565(121, 137, 161);
constexpr uint16_t kHealthy = hg::rgb565(102, 217, 158);
constexpr uint16_t kWarning = hg::rgb565(255, 126, 112);

struct SourceStyle {
  uint16_t color;
  const char* label;
};

SourceStyle source_style(std::string_view source) {
  source = source.substr(0, source.find(" #"));
  std::string key;
  for (char ch : source) {
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) key += ch;
  }
  if (key == "openai") return {hg::rgb565(88, 217, 234), "OpenAI"};
  if (key == "codex" || key == "codexcli" || key == "openaicodex")
    return {hg::rgb565(88, 217, 234), "Codex"};
  if (key == "cursor" || key == "cursorcli") return {hg::rgb565(196, 155, 255), "Cursor"};
  if (key == "gemini" || key == "geminicli") return {hg::rgb565(113, 156, 255), "Gemini"};
  if (key == "opencode" || key == "opencodecli") return {hg::rgb565(255, 130, 183), "OpenCode"};
  if (key == "githubcopilot" || key == "copilot" || key == "githubcopilotcli" || key == "copilotcli")
    return {hg::rgb565(244, 209, 110), "GitHub Copilot"};
  if (key == "antigravity") return {hg::rgb565(145, 215, 137), "Antigravity"};
  return {kNeutral, nullptr};
}

#include "token_monitor_glyphs.inc"

const uint8_t* dashboard_glyph(char32_t character) {
  if (character < 128) return nullptr;
  const auto* point = std::lower_bound(std::begin(kDashboardCodepoints), std::end(kDashboardCodepoints), character);
  if (point == std::end(kDashboardCodepoints) || *point != character) return nullptr;
  return kDashboardBitmaps[point - kDashboardCodepoints];
}

struct TextMeasure {
  size_t bytes;
  size_t columns;
};

TextMeasure measure_text(std::string_view text, size_t limit) {
  TextMeasure measured{0, 0};
  for (size_t next = 0; next < text.size();) {
    const auto character = hg::font::next(text, next);
    const size_t width = dashboard_glyph(character) ? 2 : hg::font::columns(character);
    if (measured.columns + width > limit) break;
    measured = {next, measured.columns + width};
  }
  return measured;
}

int text_width(std::string_view text, int scale) {
  if (text.empty()) return 0;
  return static_cast<int>(measure_text(text, text.size() * 2).columns) * hg::font::kCellWidth * scale - scale;
}

std::string compact(const Value& value) {
  const double amount = value.as_number(-1);
  if (amount < 0 || !std::isfinite(amount)) return "--";
  char text[32];
  if (amount >= 1e12) std::snprintf(text, sizeof(text), "%.2fT", amount / 1e12);
  else if (amount >= 1e9) std::snprintf(text, sizeof(text), "%.2fB", amount / 1e9);
  else if (amount >= 1e6) std::snprintf(text, sizeof(text), "%.2fM", amount / 1e6);
  else if (amount >= 1e3) std::snprintf(text, sizeof(text), "%.1fK", amount / 1e3);
  else std::snprintf(text, sizeof(text), "%.0f", amount);
  return text;
}

std::string usd(const Value& value) {
  const double cost = value.as_number(-1);
  if (cost < 0 || !std::isfinite(cost)) return "--";
  char text[32];
  if (cost < 1000) std::snprintf(text, sizeof(text), "$%.2f", cost);
  else return "$" + compact(value);
  return text;
}

const char* tr(bool zh, const char* english, const char* chinese) {
  return zh ? chinese : english;
}

std::string age(int64_t seconds, bool zh) {
  if (seconds < 0) return "--";
  const char* mins = tr(zh, "m", "分");
  const char* hours = tr(zh, "h", "时");
  if (seconds < 60) return tr(zh, "<1m", "<1分");
  if (seconds < 3600) return std::to_string(seconds / 60) + mins;
  if (seconds < 86400) return std::to_string(seconds / 3600) + hours + " " +
                               std::to_string((seconds / 60) % 60) + mins;
  return std::to_string(seconds / 86400) + tr(zh, "d", "天") + " " +
         std::to_string((seconds / 3600) % 24) + hours;
}

void text_at(Canvas& c, int x, int y, std::string_view text, int scale, uint16_t color) {
  constexpr int size = hg::font::kCjkSize;
  for (size_t i = 0; i < text.size();) {
    const size_t start = i;
    const auto character = hg::font::next(text, i);
    if (const uint8_t* glyph = dashboard_glyph(character)) {
      for (int bit = 0; bit < size * size; ++bit) {
        if ((glyph[bit >> 3] >> (7 - (bit & 7))) & 1)
          c.fill_rect(x + (bit % size) * scale, y + (bit / size - 3) * scale, scale, scale, color);
      }
      x += size * scale;
    } else {
      x = c.text(x, y - hg::font::kAsciiYOffset * scale, text.substr(start, i - start), scale, color);
    }
  }
}

void centered(Canvas& c, int y, std::string_view text, int scale, uint16_t color, int dx = 0) {
  text_at(c, (c.width() - text_width(text, scale)) / 2 + dx, y, text, scale, color);
}

void right(Canvas& c, int x, int y, std::string_view text, int scale, uint16_t color) {
  text_at(c, x - text_width(text, scale), y, text, scale, color);
}

void name_at(Canvas& c, int x, int y, std::string_view title, size_t columns, uint16_t color = kBright) {
  if (measure_text(title, columns).bytes < title.size()) {
    const auto cropped = std::string(title.substr(0, measure_text(title, columns - 1).bytes)) + "~";
    text_at(c, x, y, cropped, 2, color);
    return;
  }
  text_at(c, x, y, title, 2, color);
}

void card(Canvas& c, int y, int height) {
  c.fill_round_rect(76, y, 314, height, 9, kPanel);
}

void gear(Canvas& c, int x, int y, uint16_t color, uint16_t background) {
  c.fill_rect(x - 3, y - 15, 7, 31, color);
  c.fill_rect(x - 15, y - 3, 31, 7, color);
  for (int dx : {-9, 9}) {
    for (int dy : {-9, 9}) c.fill_rect(x + dx - 3, y + dy - 3, 7, 7, color);
  }
  c.fill_circle(x, y, 11, color);
  c.fill_circle(x, y, 5, background);
}

void header_button(Canvas& c, int x) {
  c.fill_round_rect(x - kHeaderButtonWidth / 2, kHeaderButtonY - kHeaderButtonHeight / 2,
                    kHeaderButtonWidth, kHeaderButtonHeight, 13, kPanel);
}

void settings_icon(Canvas& c) {
  header_button(c, kSettingsButtonX);
  gear(c, kSettingsButtonX, kHeaderButtonY, kAccent, kPanel);
}

void navigation_icon(Canvas& c, bool back) {
  constexpr int x = kMenuButtonX, y = kHeaderButtonY;
  header_button(c, x);
  if (back) {
    c.fill_rect(x - 13, y - 2, 31, 5, kBright);
    for (int offset = 0; offset <= 13; ++offset) {
      c.fill_rect(x - 15 + offset, y - offset - 1, 4, 3, kBright);
      c.fill_rect(x - 15 + offset, y + offset - 1, 4, 3, kBright);
    }
  } else {
    for (int offset : {-10, 0, 10}) c.fill_round_rect(x - 16, y + offset - 2, 32, 5, 2, kBright);
  }
}

bool header_button_hit(int x, int y, int center) {
  return std::abs(x - center) <= kHeaderButtonWidth / 2 + 4 &&
         y >= kHeaderButtonY - kHeaderButtonHeight / 2 - 6 && y < kQuotaTabsY;
}

void chevron(Canvas& c, int x, int y) {
  for (int offset = 0; offset <= 8; ++offset) {
    c.fill_rect(x - offset, y - offset - 1, 3, 3, kAccent);
    c.fill_rect(x - offset, y + offset - 1, 3, 3, kAccent);
  }
}

enum class MenuIcon { Monitor, Hermes, Settings };

void draw_menu_battery(Canvas& c, std::optional<uint8_t> percent, bool charging) {
  constexpr auto kCharging = hg::rgb565(113, 215, 250);
  constexpr int kLowBatteryPercent = 20;
  constexpr uint8_t kBolt[] = {0x0c, 0x1c, 0x18, 0x30, 0x60, 0xfe, 0x7e,
                               0x0c, 0x18, 0x10, 0x30, 0x20};
  const int level = std::min(100, static_cast<int>(percent.value_or(0)));
  const bool low = percent.has_value() && level <= kLowBatteryPercent;
  const auto gauge_color = charging ? kCharging : low ? kWarning : kHealthy;
  const auto label_color = charging || low ? gauge_color : percent ? kBright : kMuted;
  const auto label = percent ? std::to_string(level) + "%" : "--%";
  const int mid = c.width() / 2;
  const int content_width = 46 + 12 + text_width(label, 2) + (charging ? 17 : 0);
  const int x = mid - content_width / 2;
  c.fill_round_rect(mid - 74, 34, 148, 34, 17, kPanel);
  c.fill_round_rect(x, 42, 42, 17, 4, kMuted);
  c.fill_round_rect(x + 2, 44, 38, 13, 2, kTrack);
  c.fill_round_rect(x + 43, 47, 3, 7, 1, kMuted);
  const int fill = level ? std::max(1, (38 * level + 50) / 100) : 0;
  if (fill) c.fill_round_rect(x + 2, 44, fill, 13, 2, gauge_color);
  text_at(c, x + 58, 44, label, 2, label_color);
  if (charging) c.bitmap1(x + content_width - 8, 45, 8, 12, kBolt, kCharging);
}

void app_card(Canvas& c, int x, int y, int width, int height, MenuIcon icon,
              std::string_view title, std::string_view status = {}, uint16_t status_color = kMuted) {
  constexpr int icon_x = 94;
  const int mid = y + height / 2;
  c.fill_round_rect(x, y, width, height, 16, kPanel);
  uint16_t tint, background;
  switch (icon) {
    case MenuIcon::Monitor:
      tint = hg::rgb565(118, 212, 251);
      background = hg::rgb565(27, 49, 65);
      break;
    case MenuIcon::Hermes:
      tint = kHealthy;
      background = hg::rgb565(24, 53, 46);
      break;
    default:
      tint = hg::rgb565(194, 185, 248);
      background = hg::rgb565(43, 37, 65);
      break;
  }
  c.fill_round_rect(icon_x - 22, mid - 22, 44, 44, 11, background);
  switch (icon) {
    case MenuIcon::Monitor:
      c.fill_round_rect(icon_x - 12, mid + 1, 6, 12, 2, tint);
      c.fill_round_rect(icon_x - 3, mid - 5, 6, 18, 2, tint);
      c.fill_round_rect(icon_x + 6, mid - 13, 6, 26, 2, tint);
      break;
    case MenuIcon::Hermes:
      c.fill_round_rect(icon_x - 14, mid - 12, 29, 22, 6, tint);
      c.fill_round_rect(icon_x - 10, mid - 8, 21, 14, 3, background);
      c.fill_rect(icon_x - 9, mid + 7, 5, 7, tint);
      for (int dx : {-5, 0, 5}) c.fill_circle(icon_x + dx, mid - 1, 1, tint);
      break;
    case MenuIcon::Settings:
      gear(c, icon_x, mid, tint, background);
      break;
  }
  text_at(c, 127, status.empty() ? mid - 10 : mid - 22, title, 3, kBright);
  if (!status.empty()) text_at(c, 127, mid + 11, status, 2, status_color);
  chevron(c, x + width - 19, mid);
}

const char* hermes_status_text(bool zh, HermesConnection status) {
  switch (status) {
    case HermesConnection::Online: return tr(zh, "Paired online", "已配对在线");
    case HermesConnection::Pairing: return tr(zh, "Pairing", "等待配对");
    case HermesConnection::Connecting: return tr(zh, "Connecting", "正在连接");
    case HermesConnection::Offline: return tr(zh, "Offline", "离线");
    case HermesConnection::NotConfigured: return tr(zh, "Not set", "未设置");
    case HermesConnection::AuthFailed: return tr(zh, "Auth failed", "鉴权失败");
    case HermesConnection::Error: return tr(zh, "Connection error", "连接错误");
  }
  return "";
}

const char* relay_status_text(bool zh, RelayState state) {
  switch (state) {
    case RelayState::NotConfigured: return tr(zh, "Relay: Not set", "中继：未配置");
    case RelayState::Offline: return tr(zh, "Relay: Paused", "中继：等待网络");
    case RelayState::Waiting: return tr(zh, "Relay: Waiting", "中继：等待数据");
    case RelayState::Refreshing: return tr(zh, "Relay: Refreshing", "中继：刷新中");
    case RelayState::Current: return tr(zh, "Relay: Updated", "中继：已更新");
    case RelayState::Cached: return tr(zh, "Relay: Cached", "中继：缓存数据");
    case RelayState::AuthFailed: return tr(zh, "Relay: Auth failed", "中继：鉴权失败");
    case RelayState::Unavailable: return tr(zh, "Relay: Unavailable", "中继：不可用");
    case RelayState::InvalidData: return tr(zh, "Relay: Invalid data", "中继：数据无效");
  }
  return "";
}

const char* source_status_text(bool zh, RelayState state, bool phone) {
  if (!phone) return relay_status_text(zh, state);
  switch (state) {
    case RelayState::Current: return tr(zh, "Phone: Updated", "手机：已更新");
    case RelayState::Cached: return tr(zh, "Phone: Cached", "手机：缓存数据");
    case RelayState::Offline: return tr(zh, "Phone: Disconnected", "手机：未连接");
    case RelayState::InvalidData: return tr(zh, "Phone: Invalid data", "手机：数据无效");
    default: return tr(zh, "Phone: Waiting", "手机：等待数据");
  }
}

bool relay_failed(RelayState state) {
  return state == RelayState::AuthFailed || state == RelayState::Unavailable || state == RelayState::InvalidData;
}

void usage_band(Canvas& c, const Value& data, const Value& rows) {
  constexpr int left = 90, y = 210, width = 286;
  const double total = data["today"]["tokens"].as_number();
  if (total <= 0 || !std::isfinite(total) || !rows.size()) return;
  c.fill_rect(left, y, width, 5, kTrack);
  double used = 0;
  int start = 0;
  for (const auto& row : rows.elements()) {
    const double amount = row["tokens"].as_number();
    if (amount <= 0 || !std::isfinite(amount)) continue;
    used = std::min(total, used + amount);
    const int end = static_cast<int>(std::round(width * (used / total)));
    if (end > start) {
      c.fill_rect(left + start, y, std::max(1, end - start - 2), 5,
                  source_style(row["label"].as_string()).color);
      start = end;
    }
  }
}

void overview(Canvas& c, const Value& data, bool models, bool zh) {
  centered(c, 120, tr(zh, "TODAY TOKENS", "今日用量"), 2, kMuted);
  centered(c, 145, compact(data["today"]["tokens"]), 5, kBright);
  centered(c, 185, usd(data["today"]["cost"]) + tr(zh, " est.", " 预估"), 2, kAccent);
  if (!models) usage_band(c, data, data["tools"]);
  card(c, 225, 31);
  text_at(c, 91, 233, tr(zh, "MONTH", "本月"), 2, kMuted);
  right(c, 376, 233, compact(data["month"]["tokens"]) + " / " + usd(data["month"]["cost"]), 2, kBright);
  text_at(c, 87, 270, models ? tr(zh, "TOP MODELS", "模型排行") : tr(zh, "TOP TOOLS", "工具排行"), 2, kMuted);
  const auto& rows = data[models ? "models" : "tools"];
  if (rows.size() == 0) centered(c, 298, tr(zh, "No breakdown", "暂无明细"), 2, kMuted);
  for (size_t index = 0; index < rows.size(); ++index) {
    const int y = 292 + static_cast<int>(index) * 18;
    const auto label = rows[index]["label"].as_string();
    const auto style = models ? SourceStyle{kNeutral, nullptr} : source_style(label);
    c.fill_circle(92, y + 6, 4, style.color);
    name_at(c, 104, y, style.label ? std::string_view(style.label) : std::string_view(label), 15);
    right(c, 378, y, compact(rows[index]["tokens"]), 2, kBright);
  }
  centered(c, 369, models ? tr(zh, "Tap to see tools", "点按切换到工具")
                          : tr(zh, "Tap to see models", "点按切换到模型"), 2, kMuted);
}

std::string_view quota_period(const Value& row) {
  const auto& period = row["period"].as_string();
  if (!period.empty()) return period;

  // Older relays only sent the combined title. Match explicit period words,
  // and leave generic windows unclassified.
  const std::string_view label = row["label"].as_string();
  const auto account = label.find(" #");
  const auto window = account == label.npos ? label.npos : label.find(' ', account + 2);
  if (window == label.npos) return "unknown";
  std::string suffix(label.substr(window + 1));
  for (auto& ch : suffix) {
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  }
  if (suffix == "session" || suffix == "5h" || suffix.find("5-hour") != suffix.npos) return "session";
  if (suffix == "day" || suffix == "daily") return "day";
  if (suffix == "week" || suffix.find("weekly") != suffix.npos) return "week";
  if (suffix == "month" || suffix.find("monthly") != suffix.npos) return "month";
  if (suffix == "billing") return "billing";
  return "unknown";
}

struct QuotaRows {
  std::array<const Value*, 2 * kLegacyQuotaRows> rows{};
  size_t count = 0;
};

QuotaRows quota_rows(const Value& data, bool cycle) {
  QuotaRows result;
  for (auto field : {"limits", "limitsMore"}) {
    for (const auto& row : data[field].elements()) {
      const auto period = quota_period(row);
      const bool matches = cycle ? (period == "week" || period == "month" || period == "billing" || period == "cycle")
                                 : (period == "session" || period == "day");
      if (matches && result.count < result.rows.size()) result.rows[result.count++] = &row;
    }
  }
  return result;
}

bool quota_stale(const Value& row, int64_t now) {
  const int64_t reset = row["reset"].as_int();
  return row["stale"].as_bool() || (reset && reset <= now);
}

std::string_view quota_provider(const Value& row) {
  const std::string_view label = row["label"].as_string();
  const auto style = source_style(label);
  return style.label ? std::string_view(style.label) : label.substr(0, label.find(" #"));
}

std::vector<std::string_view> ring_providers(const Value& data) {
  std::vector<std::string_view> providers{std::string_view{}};
  for (const bool cycle : {false, true}) {
    const auto rows = quota_rows(data, cycle);
    for (size_t index = 0; index < rows.count; ++index) {
      const auto provider = quota_provider(*rows.rows[index]);
      if (std::find(providers.begin(), providers.end(), provider) == providers.end())
        providers.push_back(provider);
    }
  }
  std::sort(providers.begin() + 1, providers.end());
  return providers;
}

const Value* lowest_quota(const Value& data, std::string_view provider, bool cycle, int64_t now) {
  const Value* lowest = nullptr;
  double remaining = 101;
  const auto quotas = quota_rows(data, cycle);
  for (size_t index = 0; index < quotas.count; ++index) {
    const auto& row = *quotas.rows[index];
    const double percent = row["pct"].as_number(-1);
    if (percent >= 0 && percent <= 100 && percent < remaining &&
        !quota_stale(row, now) && quota_provider(row) == provider) {
      lowest = &row;
      remaining = percent;
    }
  }
  return lowest;
}

void quota_ring(Canvas& c, std::string_view provider, const Value* quota, bool cycle, bool zh,
                int dx = 0, int dy = 0) {
  constexpr int radius = 222;
  constexpr int start = 120;
  constexpr int sweep = 300;
  constexpr float radians_per_degree = 0.0174532925f;
  const double remaining = quota ? (*quota)["pct"].as_number() : 0;
  const int filled = static_cast<int>(std::round(sweep * remaining / 100));
  const auto style = source_style(provider);
  const auto paint = [&](int through, uint16_t color, int thickness) {
    for (int degree = 0; degree <= through; ++degree) {
      const float angle = (start + degree) * radians_per_degree;
      const int x = 233 + dx + static_cast<int>(std::round(radius * std::cos(angle)));
      const int y = 233 + dy + static_cast<int>(std::round(radius * std::sin(angle)));
      c.fill_circle(x, y, thickness, color);
    }
  };
  paint(sweep, kTrack, 3);
  if (filled > 0) paint(filled, style.color, 4);
  const auto* window = cycle ? tr(zh, "CYCLE", "周期") : tr(zh, "SHORT", "短时");
  const int summary_y = zh ? 53 : 57;
  std::string summary(window);
  if (provider == "GitHub Copilot") provider = "Copilot";
  summary += ' ';
  constexpr size_t provider_columns = 11;
  if (measure_text(provider, provider_columns).bytes < provider.size()) {
    summary += provider.substr(0, measure_text(provider, provider_columns - 1).bytes);
    summary += '~';
  } else {
    summary += provider;
  }
  summary += quota ? " " + std::to_string(static_cast<int>(std::round(remaining))) + "%" : " --";
  centered(c, summary_y + dy, summary, 2, !quota ? kMuted : remaining <= 10 ? kWarning : style.color, dx);
}

std::string quota_caption(const Value& row, bool zh) {
  const auto period = quota_period(row);
  const auto minutes = row["minutes"].as_int();
  if (period == "day") return tr(zh, "Daily", "每日");
  if (period == "week") return tr(zh, "Weekly", "每周");
  if (period == "month") return tr(zh, "Monthly", "月度");
  if (period == "billing") return tr(zh, "Billing", "账期");
  if (period == "cycle")
    return minutes >= 1440 ? std::to_string(minutes / 1440) + "d" : tr(zh, "Cycle", "周期");
  if (minutes <= 0) return tr(zh, "Session", "会话");
  if (minutes < 60) return std::to_string(minutes) + "m";
  const auto rest = minutes % 60;
  return std::to_string(minutes / 60) + "h" + (rest ? std::to_string(rest) + "m" : "");
}

void quota_tabs(Canvas& c, bool cycle, bool zh) {
  c.fill_round_rect(91, kQuotaTabsY, 284, kQuotaTabsHeight, 8, kTrack);
  c.fill_round_rect(cycle ? 233 : 93, kQuotaTabsY + 2, 140, kQuotaTabsHeight - 4, 6,
                    hg::rgb565(58, 74, 98));
  const auto short_label = tr(zh, "Short-term", "短时");
  const auto cycle_label = tr(zh, "Cycle", "周期");
  text_at(c, 163 - text_width(short_label, 2) / 2, kQuotaTabsY + 8, short_label, 2, cycle ? kMuted : kBright);
  text_at(c, 303 - text_width(cycle_label, 2) / 2, kQuotaTabsY + 8, cycle_label, 2, cycle ? kBright : kMuted);
}

void quotas(Canvas& c, const Value& data, size_t block, int64_t now, bool cycle, bool zh) {
  quota_tabs(c, cycle, zh);
  auto rows = quota_rows(data, cycle);
  if (!rows.count) {
    centered(c, 218, cycle ? tr(zh, "No cycle windows", "暂无周期额度")
                           : tr(zh, "No short-term windows", "暂无短时额度"), 2, kMuted);
    return;
  }
  std::stable_sort(rows.rows.begin(), rows.rows.begin() + rows.count, [now](const Value* left, const Value* right) {
    const bool left_stale = quota_stale(*left, now), right_stale = quota_stale(*right, now);
    if (left_stale != right_stale) return !left_stale;
    return (*left)["pct"].as_number(101) < (*right)["pct"].as_number(101);
  });
  const size_t start = block * kQuotaRows;
  for (size_t index = start; index < std::min(rows.count, start + kQuotaRows); ++index) {
    const auto& row = *rows.rows[index];
    const int y = 154 + static_cast<int>(index - start) * 53;
    const int64_t reset = row["reset"].as_int();
    const bool stale = quota_stale(row, now);
    const double pct = row["pct"].as_number(-1);
    const bool known = pct >= 0 && pct <= 100;
    const bool low = known && pct < 25;
    const auto& label = row["label"].as_string();
    const auto style = source_style(label);
    const auto account = label.find(" #");
    const auto title = style.label && account != label.npos ? style.label + label.substr(account) : label;
    card(c, y, 47);
    c.fill_round_rect(82, y + 7, 4, 29, 2, style.color);
    name_at(c, 92, y + 4, title, 25);
    const int status_y = y + 25;
    const std::string amount = known
        ? std::string(low && !stale ? "! " : "") + std::to_string(static_cast<int>(std::round(pct))) + "%"
        : "--";
    right(c, 378, status_y, amount, 2, stale || low ? kWarning : kBright);
    auto status = quota_caption(row, zh);
    if (stale) status += tr(zh, " / Stale", " / 已过期");
    else if (reset) status += " / " + age(reset - now, zh);
    name_at(c, 92, status_y, status, 17, stale ? kWarning : kMuted);
    c.fill_rect(92, y + 43, 286, 2, kTrack);
    if (known && !stale) {
      const int filled = static_cast<int>(286 * pct / 100);
      c.fill_rect(92, y + 43, filled, 2, low ? kWarning : style.color);
    }
  }
  if (rows.count > kQuotaRows) {
    const auto page = std::to_string(block + 1) + "/" + std::to_string((rows.count + kQuotaRows - 1) / kQuotaRows);
    centered(c, 374, page + tr(zh, "  Swipe up", "  上滑翻页"), 2, kMuted);
  }
}

void trend(Canvas& c, const Value& rows, size_t detail, bool zh) {
  const size_t count = detail % 2 ? 30 : 7;
  const std::string_view field = detail >= 2 ? "cost" : "tokens";
  centered(c, 126, std::to_string(count) + tr(zh, " DAYS / ", " 天 / ") +
           (detail >= 2 ? tr(zh, "EST. COST", "预估费用") : tr(zh, "TOKENS", "用量")), 2, kMuted);
  if (rows.size() == 0) {
    centered(c, 217, tr(zh, "No history data", "暂无历史数据"), 2, kMuted);
    return;
  }
  const size_t start = rows.size() > count ? rows.size() - count : 0;
  double largest = 0, total = 0;
  int known = 0;
  for (size_t i = start; i < rows.size(); ++i) {
    const double amount = rows[i][field].as_number(-1);
    if (amount >= 0) {
      largest = std::max(largest, amount);
      total += amount;
      ++known;
    }
  }
  centered(c, 155, !known ? "--" : detail >= 2 ? usd(Value(total)) : compact(Value(total)), 4, kBright);
  constexpr int bottom = 310;
  c.fill_rect(86, bottom, 294, 1, kTrack);
  const int step = 294 / static_cast<int>(count);
  for (size_t i = start; i < rows.size(); ++i) {
    const double amount = rows[i][field].as_number(-1);
    const int x = 86 + static_cast<int>(i - start) * step;
    const int width = std::max(2, step - 3);
    if (amount < 0) {
      c.fill_rect(x, bottom + 3, width, 2, kWarning);
    } else {
      const int h = largest > 0 ? std::max(1, static_cast<int>(100 * amount / largest)) : 1;
      c.fill_rect(x, bottom - h, width, h, kAccent);
    }
  }
  name_at(c, 86, 329, rows[start]["day"].as_string(), 5, kMuted);
  right(c, 380, 329, rows[rows.size() - 1]["day"].as_string(), 2, kMuted);
  centered(c, 365, known < static_cast<int>(count) ? tr(zh, "Gaps = no reading", "短线表示缺少数据")
             : tr(zh, "Tap for range / cost", "点按切换时段和费用"), 2, kMuted);
}

struct DeviceRows {
  std::array<const Value*, kDeviceLimit> rows{};
  size_t count = 0;
};

DeviceRows ordered_devices(const Value& rows, const DeviceOrder& order) {
  DeviceRows result;
  std::array<bool, kDeviceLimit> used{};
  const size_t count = std::min(rows.size(), kDeviceLimit);
  for (const auto& id : order) {
    for (size_t i = 0; i < count; ++i) {
      if (!used[i] && rows[i]["id"].as_string() == id) {
        result.rows[result.count++] = &rows[i];
        used[i] = true;
        break;
      }
    }
  }
  for (size_t i = 0; i < count; ++i) if (!used[i]) result.rows[result.count++] = &rows[i];
  return result;
}

bool editable_devices(const Value& rows) {
  if (rows.size() == 0) return false;
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& id = rows[i]["id"].as_string();
    if (!valid_device_id(id)) return false;
    for (size_t j = 0; j < i; ++j) if (rows[j]["id"].as_string() == id) return false;
  }
  return true;
}

void move_device(DeviceOrder& order, const DeviceRows& rows, size_t from, size_t to) {
  DeviceOrder visible;
  for (size_t i = 0; i < rows.count; ++i) visible.emplace_back((*rows.rows[i])["id"].as_string());
  for (const auto& id : visible) {
    if (std::find(order.begin(), order.end(), id) == order.end()) order.push_back(id);
  }
  DeviceOrder moved = visible;
  std::swap(moved[from], moved[to]);
  auto next = moved.begin();
  for (auto& id : order) {
    if (std::find(visible.begin(), visible.end(), id) != visible.end()) id = *next++;
  }
  while (order.size() > kSavedDeviceIds) {
    const auto absent = std::find_if(order.begin(), order.end(), [&](const std::string& id) {
      return std::find(visible.begin(), visible.end(), id) == visible.end();
    });
    order.erase(absent);
  }
}

std::string device_label(const Value& row, bool zh) {
  const auto& label = row["label"].as_string();
  if (zh && !row["named"].as_bool() && label.substr(0, 7) == "Device ") return "设备 " + label.substr(7);
  return label;
}

void devices(Canvas& c, const DeviceRows& rows, size_t block, int64_t now, bool zh, bool order_button) {
  if (!rows.count) centered(c, 213, tr(zh, "No device data", "暂无设备数据"), 2, kMuted);
  const size_t start = block * kDeviceRows;
  for (size_t index = start; index < std::min(rows.count, start + kDeviceRows); ++index) {
    const auto& row = *rows.rows[index];
    const int y = 125 + static_cast<int>(index - start) * 58;
    const int64_t seen = row["updated"].as_int();
    card(c, y, 52);
    const int title_y = y + (zh ? 6 : 7);
    const int status_y = y + (zh ? 32 : 29);
    const auto tokens = compact(row["tokens"]);
    const int available = 377 - 88 - 12 - text_width(tokens, 2);
    name_at(c, 88, title_y, device_label(row, zh),
            static_cast<size_t>(available / (hg::font::kCellWidth * 2)));
    right(c, 377, y + 7, tokens, 2, kBright);
    const bool stale = row["stale"].as_bool();
    c.fill_circle(92, status_y + 6, 4, stale ? kWarning : kHealthy);
    text_at(c, 105, status_y, stale ? tr(zh, "Stale", "已过期") : tr(zh, "Reporting", "上报正常"), 2,
            stale ? kWarning : kHealthy);
    right(c, 377, status_y, !seen ? "--" : age(std::max<int64_t>(0, now - seen), zh) + tr(zh, " ago", "前"), 2, kMuted);
  }
  if (order_button) {
    c.fill_round_rect(141, kDeviceOrderTop, 184, kDeviceOrderHeight, 9, kPanel);
    centered(c, 365, tr(zh, "Device order", "设备顺序"), 2, kAccent);
  } else if (rows.count > kDeviceRows) {
    centered(c, 365, tr(zh, "Swipe up for more", "上滑查看更多"), 2, kMuted);
  }
}

void draw_device_order(Canvas& c, const DeviceRows& rows, bool editable, bool failed, size_t page, bool zh) {
  centered(c, 82, tr(zh, "Device order", "设备顺序"), 3, kBright);
  if (!editable) {
    centered(c, 210, tr(zh, "Waiting for device IDs", "等待中继提供设备标识"), 2, kMuted);
  } else {
    const size_t start = page * kDeviceRows;
    for (size_t i = start; i < std::min(rows.count, start + kDeviceRows); ++i) {
      const int y = kSettingsTop + static_cast<int>(i - start) * kSettingsStep;
      card(c, y, kSettingsHeight);
      name_at(c, 88, y + 14, device_label(*rows.rows[i], zh), 13);
      centered(c, y + 14, tr(zh, "Up", "上移"), 2, i > 0 ? kAccent : kMuted, 45);
      centered(c, y + 14, tr(zh, "Down", "下移"), 2, i + 1 < rows.count ? kAccent : kMuted, 113);
    }
    if (rows.count > kDeviceRows && !failed) {
      const auto total = (rows.count + kDeviceRows - 1) / kDeviceRows;
      centered(c, 358, tr(zh, "Swipe  ", "上下滑动  ") + std::to_string(page + 1) + "/" +
                       std::to_string(total), 2, kMuted);
    }
  }
  if (failed) centered(c, 358, tr(zh, "Save failed", "保存失败"), 2, kWarning);
  centered(c, 399, tr(zh, "Cancel", "取消"), 2, kBright, -103);
  centered(c, 399, tr(zh, "Reset", "默认"), 2, editable ? kBright : kMuted);
  centered(c, 399, tr(zh, "Save", "保存"), 2, editable ? kAccent : kMuted, 103);
}

const char* ambient_mode_text(bool zh, AmbientMode mode) {
  switch (mode) {
    case AmbientMode::Always: return tr(zh, "Always", "息屏常显");
    case AmbientMode::UsbOnly: return tr(zh, "USB only", "USB 时常显");
    default: return tr(zh, "Off", "常显关闭");
  }
}

std::string settings_time(bool zh, uint32_t seconds) {
  if (!seconds) return tr(zh, "Unlimited", "不限时");
  return seconds < 60 ? std::to_string(seconds) + tr(zh, " sec", " 秒")
                      : std::to_string(seconds / 60) + tr(zh, " min", " 分钟");
}

void ambient_settings_menu(Canvas& c, bool zh, const AmbientSettings& settings, std::optional<bool> power_led) {
  const auto row = [&](int index, std::string_view title, std::string_view value) {
    const int y = kSettingsTop + index * kSettingsStep;
    card(c, y, kSettingsHeight);
    text_at(c, 94, y + 14, title, 2, kBright);
    right(c, 371, y + 14, value, 2, kAccent);
  };
  row(0, tr(zh, "Idle display", "息屏显示"), ambient_mode_text(zh, settings.mode));
  row(1, tr(zh, "Idle delay", "息屏延时"), settings_time(zh, settings.delay_seconds));
  row(2, tr(zh, "Display time", "显示时长"), settings_time(zh, settings.duration_seconds));
  if (power_led.has_value()) row(3, tr(zh, "Power LED", "电源绿灯"),
                                *power_led ? tr(zh, "On", "开启") : tr(zh, "Off", "关闭"));
  centered(c, 367, tr(zh, "< Back", "< 返回"), 2, kBright);
}

void source_menu(Canvas& c, bool zh, bool phone, bool paired, bool connected, bool confirm) {
  const auto row = [&](int index, std::string_view title, std::string_view value) {
    const int y = kSettingsTop + index * kSettingsStep;
    card(c, y, kSettingsHeight);
    text_at(c, 94, y + 14, title, 2, kBright);
    right(c, 372, y + 14, value, 2, kAccent);
  };
  row(0, tr(zh, "Wi-Fi relay", "Wi-Fi 直连"), phone ? "" : tr(zh, "Selected", "已选择"));
  row(1, tr(zh, "Phone BLE", "手机蓝牙"), phone ? tr(zh, "Selected", "已选择") : "");
  if (paired)
    row(2, confirm ? tr(zh, "Tap to confirm", "再点一次确认") : tr(zh, "Forget phone", "解除配对"),
        connected ? tr(zh, "Connected", "已连接") : tr(zh, "Paired", "已配对"));
  else row(2, tr(zh, "Pair phone", "配对手机"), ">");
  centered(c, 367, tr(zh, "< Back", "< 返回"), 2, kBright);
}

void settings(Canvas& c, bool zh, uint32_t seconds, bool network, std::string_view provider, AmbientMode mode,
              bool phone_available) {
  const auto row_y = [](int row) { return kSettingsTop + row * kSettingsStep; };
  for (int row = 0; row < 5; ++row)
    if (row != 2 || !phone_available) card(c, row_y(row), kSettingsHeight);
  text_at(c, 94, row_y(0) + 14, tr(zh, "Language", "语言"), 2, kBright);
  right(c, 371, row_y(0) + 14, tr(zh, "English", "简体中文"), 2, kAccent);
  text_at(c, 94, row_y(1) + 14, tr(zh, "Refresh interval", "拉取间隔"), 2, kBright);
  right(c, 371, row_y(1) + 14, settings_time(zh, seconds), 2, kAccent);
  if (phone_available) {
    c.fill_round_rect(76, row_y(2), 151, kSettingsHeight, 12, kPanel);
    c.fill_round_rect(239, row_y(2), 151, kSettingsHeight, 12, kPanel);
    text_at(c, 94, row_y(2) + 14, tr(zh, "Data source", "数据来源"), 2, kBright);
    text_at(c, 251, row_y(2) + 14, tr(zh, "Refresh now", "立即刷新"), 2, kBright);
  } else {
    text_at(c, 94, row_y(2) + 14, tr(zh, "Refresh now", "立即刷新"), 2, kBright);
    right(c, 371, row_y(2) + 14, ">", 2, kAccent);
  }
  text_at(c, 94, row_y(3) + 14, tr(zh, "Outer ring", "外圈"), 2, kBright);
  if (provider.empty()) right(c, 347, row_y(3) + 14, tr(zh, "Off", "关闭"), 2, kMuted);
  else name_at(c, 217, row_y(3) + 14, provider == "GitHub Copilot" ? "Copilot" : provider,
               11, source_style(provider).color);
  right(c, 371, row_y(3) + 14, ">", 2, kAccent);
  text_at(c, 94, row_y(4) + 14, tr(zh, "Display / LED", "显示与灯"), 2, kBright);
  right(c, 347, row_y(4) + 14, ambient_mode_text(zh, mode), 2, kAccent);
  right(c, 371, row_y(4) + 14, ">", 2, kAccent);
  centered(c, 399, tr(zh, "< Back", "< 返回"), 2, kBright);
  centered(c, 429, network ? tr(zh, "Network online", "网络已连接")
                            : tr(zh, "Offline", "网络未连接"), 2, network ? kMuted : kWarning);
}

std::string ambient_balance(const Value* quota, bool cycle, bool zh) {
  const std::string label = cycle ? tr(zh, "Cycle", "周期") : tr(zh, "Short", "短时");
  if (!quota) return label + " --";
  const auto percent = static_cast<int>(std::round((*quota)["pct"].as_number()));
  return label + " " + quota_caption(*quota, zh) + " " + std::to_string(percent) + "%";
}

void ambient_face(Canvas& c, const Value& data, std::string_view provider, bool cycle, bool zh,
                  int64_t server_now, bool stale, uint32_t now) {
  // Cycle through nine small offsets to spread static OLED pixels.
  const unsigned position = now / 60000 % 9;
  const int dx = (static_cast<int>(position % 3) - 1) * 2;
  const int dy = (static_cast<int>(position / 3) - 1) * 2;
  const Value* short_quota = stale ? nullptr : lowest_quota(data, provider, false, server_now);
  const Value* cycle_quota = stale ? nullptr : lowest_quota(data, provider, true, server_now);
  if (!provider.empty()) quota_ring(c, provider, cycle ? cycle_quota : short_quota, cycle, zh, dx, dy);
  centered(c, 132 + dy, tr(zh, "TODAY TOKENS", "今日用量"), 2, kMuted, dx);
  centered(c, 163 + dy, data.is_object() ? compact(data["today"]["tokens"]) : "--", 5, kBright, dx);
  if (provider.empty()) {
    const std::string month = tr(zh, "MONTH", "本月");
    centered(c, 225 + dy, month + " " + (data.is_object() ? compact(data["month"]["tokens"]) : "--"), 2, kAccent, dx);
  } else {
    const auto tint = source_style(provider).color;
    centered(c, 225 + dy, ambient_balance(short_quota, false, zh), 2, short_quota && !cycle ? tint : kMuted, dx);
    centered(c, 264 + dy, ambient_balance(cycle_quota, true, zh), 2, cycle_quota && cycle ? tint : kMuted, dx);
  }
  if (stale || !data.is_object())
    centered(c, 318 + dy, data.is_object() ? tr(zh, "Cached data", "缓存数据")
                                          : tr(zh, "Waiting for data", "正在等待数据"), 2, kMuted, dx);
}

void ring_picker(Canvas& c, const std::vector<std::string_view>& options, size_t page,
                 std::string_view selected, bool zh) {
  const size_t start = page * kProviderRows;
  for (size_t i = start; i < std::min(start + kProviderRows, options.size()); ++i) {
    const int y = kPickerTop + static_cast<int>(i - start) * kPickerStep;
    const auto provider = options[i];
    card(c, y, kPickerHeight);
    if (!provider.empty()) c.fill_circle(98, y + 16, 4, source_style(provider).color);
    name_at(c, 113, y + 10, provider.empty() ? tr(zh, "Off", "关闭") : provider, 18);
    if (provider == selected) right(c, 372, y + 10, tr(zh, "Set", "已选"), 2, kHealthy);
  }
  if (options.size() == 1) centered(c, 225, tr(zh, "No quota data", "暂无额度"), 2, kMuted);
  const size_t pages = (options.size() + kProviderRows - 1) / kProviderRows;
  if (pages > 1) {
    const auto label = std::to_string(page + 1) + "/" + std::to_string(pages);
    centered(c, 367, label + tr(zh, "  Swipe up", "  上滑翻页"), 2, kMuted);
  }
  centered(c, 407, tr(zh, "< Back", "< 返回"), 2, kBright);
}

}  // namespace

bool valid_device_id(std::string_view id) {
  return id.size() == 24 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool valid_refresh_seconds(uint32_t seconds) {
  return std::find(kIntervals.begin(), kIntervals.end(), seconds) != kIntervals.end();
}

bool valid_ambient_seconds(bool duration, uint32_t seconds) {
  const auto options = duration ? kAmbientDurations.data() : kAmbientDelays.data();
  const auto size = duration ? kAmbientDurations.size() : kAmbientDelays.size();
  return std::find(options, options + size, seconds) != options + size;
}

uint32_t next_ambient_seconds(bool duration, uint32_t seconds) {
  const auto options = duration ? kAmbientDurations.data() : kAmbientDelays.data();
  const auto size = duration ? kAmbientDurations.size() : kAmbientDelays.size();
  const auto current = std::find(options, options + size, seconds);
  return current == options + size - 1 || current == options + size ? options[0] : current[1];
}

const char* ambient_mode_name(AmbientMode mode) {
  switch (mode) {
    case AmbientMode::Always: return "always";
    case AmbientMode::UsbOnly: return "usb";
    default: return "off";
  }
}

const char* hermes_connection_name(HermesConnection connection) {
  switch (connection) {
    case HermesConnection::NotConfigured: return "not_configured";
    case HermesConnection::Offline: return "offline";
    case HermesConnection::Connecting: return "connecting";
    case HermesConnection::Pairing: return "pairing";
    case HermesConnection::Online: return "online";
    case HermesConnection::AuthFailed: return "auth_failed";
    case HermesConnection::Error: return "error";
  }
  return "";
}

const char* relay_state_name(RelayState state) {
  switch (state) {
    case RelayState::NotConfigured: return "not_configured";
    case RelayState::Offline: return "offline";
    case RelayState::Waiting: return "waiting";
    case RelayState::Refreshing: return "refreshing";
    case RelayState::Current: return "current";
    case RelayState::Cached: return "cached";
    case RelayState::AuthFailed: return "auth_failed";
    case RelayState::Unavailable: return "unavailable";
    case RelayState::InvalidData: return "invalid_data";
  }
  return "";
}

uint32_t next_refresh_seconds(uint32_t seconds) {
  const auto current = std::find(kIntervals.begin(), kIntervals.end(), seconds);
  if (current == kIntervals.end() || current + 1 == kIntervals.end()) return kIntervals.front();
  return *(current + 1);
}

void TokenMonitor::enable(bool enabled, bool combined) {
  enabled_ = enabled;
  combined_ = combined;
  hidden_ = false;
  menu_page_ = MenuPage::Closed;
  settings_page_ = SettingsPage::Closed;
  dirty_ = true;
}

void TokenMonitor::hide(bool hidden) {
  hidden_ = hidden;
  dirty_ = true;
}

bool TokenMonitor::ingest(std::string_view body, uint32_t now) {
  Value next;
  if (body.size() > kMaxSnapshot || !hg::json::parse(body, next, nullptr, 8) ||
      next["version"].as_number() != 1.0 || next["asOf"].as_int() <= 0 ||
      !next["today"].is_object() || !next["month"].is_object() ||
      !next["tools"].is_array() || next["tools"].size() > 4 ||
      !next["models"].is_array() || next["models"].size() > 4 ||
      !next["limits"].is_array() || next["limits"].size() > kLegacyQuotaRows ||
      (!next["limitsMore"].is_null() &&
       (!next["limitsMore"].is_array() || next["limitsMore"].size() > kLegacyQuotaRows)) ||
      !next["trend"].is_array() || next["trend"].size() > 30 ||
      !next["devices"].is_array() || next["devices"].size() > kDeviceLimit) {
    failure(RelayState::InvalidData);
    return false;
  }
  data_ = std::move(next);
  received_at_ = now;
  relay_result_ = RelayState::Current;
  refreshing_ = false;
  update_quota_view(now);
  if (page_ == 1 || page_ == 3) {
    const size_t count = page_ == 1 ? quota_count() : data_["devices"].size();
    const size_t per_page = page_ == 1 ? kQuotaRows : kDeviceRows;
    detail_ = std::min(detail_, count ? (count - 1) / per_page : 0);
  }
  dirty_ = true;
  return true;
}

void TokenMonitor::failure(RelayState result) {
  if (refreshing_ || relay_result_ != result) dirty_ = true;
  refreshing_ = false;
  relay_result_ = result;
}

void TokenMonitor::refresh() {
  ++refresh_id_;
  if (refreshing_) dirty_ = true;
  refreshing_ = false;
}

void TokenMonitor::refresh_started() {
  refreshing_ = true;
  dirty_ = true;
}

void TokenMonitor::network_changed(bool up) {
  if (!up && relay_result_ == RelayState::Current) relay_result_ = RelayState::Cached;
  refresh();
  dirty_ = true;
}

bool TokenMonitor::snapshot_stale(uint32_t now, bool network) const {
  if (using_phone()) network = phone_connected_;
  return !network || relay_result_ != RelayState::Current ||
         data_["stale"].as_bool() ||
         (now - received_at_) / 1000 >= 3 * refresh_seconds_;
}

RelayState TokenMonitor::relay_state(uint32_t now, bool network, bool configured) const {
  if (using_phone()) {
    network = phone_connected_;
    configured = phone_available_;
  }
  if (!network && has_data()) return RelayState::Cached;
  if (!network) return configured ? RelayState::Offline : RelayState::NotConfigured;
  if (refreshing_) return RelayState::Refreshing;
  if (relay_result_ == RelayState::Waiting && !configured) return RelayState::NotConfigured;
  if (relay_result_ == RelayState::Current && snapshot_stale(now, network)) return RelayState::Cached;
  return relay_result_;
}

void TokenMonitor::reset() {
  data_ = Value();
  detail_ = 0;
  update_quota_view(received_at_);
  relay_result_ = RelayState::Waiting;
  dirty_ = true;
  refresh();
}

void TokenMonitor::set_data_source(DataSource source) {
  if (data_source_ == source) return;
  data_source_ = source;
  if (settings_page_ == SettingsPage::Devices) open_settings(false);
  confirm_forget_phone_ = false;
  relay_result_ = has_data() ? RelayState::Cached : RelayState::Waiting;
  refresh();
  dirty_ = true;
}

void TokenMonitor::set_device_order(DeviceOrder order) {
  device_order_ = std::move(order);
  if (settings_page_ == SettingsPage::Devices) open_settings(false);
  dirty_ = true;
}

void TokenMonitor::finish_device_order(bool saved) {
  device_order_save_failed_ = !saved;
  if (saved) {
    set_device_order(std::move(device_order_draft_));
    detail_ = 0;
  }
  dirty_ = true;
}

void TokenMonitor::set_phone_status(bool available, bool paired, bool connected) {
  if (available == phone_available_ && paired == phone_paired_ && connected == phone_connected_) return;
  if (using_phone() && phone_connected_ && !connected && relay_result_ == RelayState::Current)
    relay_result_ = RelayState::Cached;
  phone_available_ = available;
  phone_paired_ = paired;
  phone_connected_ = connected;
  if (!paired) confirm_forget_phone_ = false;
  dirty_ = true;
}

const char* TokenMonitor::page_name() const {
  if (settings_page_ == SettingsPage::Ring) return "Ring";
  if (settings_page_ == SettingsPage::Ambient) return "Ambient";
  if (settings_page_ == SettingsPage::Source) return "DataSource";
  if (settings_page_ == SettingsPage::Devices) return "DeviceOrder";
  if (settings_page_ == SettingsPage::General) return "Settings";
  switch (menu_page_) {
    case MenuPage::Main: return "MainMenu";
    case MenuPage::Monitor: return "MonitorMenu";
    case MenuPage::Hermes: return "HermesMenu";
    case MenuPage::Device: return "DeviceSettings";
    case MenuPage::Closed: return dashboard_page();
  }
  return dashboard_page();
}

const char* TokenMonitor::dashboard_page() const {
  return kPages[page_];
}

void TokenMonitor::set_menu_status(HermesConnection connection, bool wifi_setup, bool speaker) {
  if (connection == hermes_connection_ && wifi_setup == wifi_setup_ && speaker == speaker_) return;
  hermes_connection_ = connection;
  wifi_setup_ = wifi_setup;
  speaker_ = speaker;
  dirty_ = true;
}

void TokenMonitor::menu_back() {
  menu_page_ = menu_page_ == MenuPage::Main ? MenuPage::Closed : MenuPage::Main;
  dirty_ = true;
}

TouchAction TokenMonitor::menu_select(int row) {
  switch (menu_page_) {
    case MenuPage::Main:
      if (row == 0) menu_page_ = MenuPage::Monitor;
      if (combined_ && row == 1) menu_page_ = MenuPage::Hermes;
      if (row == (combined_ ? 2 : 1)) menu_page_ = MenuPage::Device;
      break;
    case MenuPage::Monitor:
      if (row <= 4) {
        if (row > 0 && page_ != row - 1) {
          page_ = row - 1;
          detail_ = 0;
        }
        menu_page_ = MenuPage::Closed;
      } else if (row == 5) {
        open_settings(true);
      }
      break;
    case MenuPage::Hermes:
      if (row == 1) return TouchAction::HermesSettings;
      break;
    case MenuPage::Device:
      if (row == 0) return TouchAction::Language;
      if (row == 1 && wifi_setup_) return TouchAction::WifiSetup;
      if (row == 2) return TouchAction::Brightness;
      if (speaker_ && row == 3) return TouchAction::Volume;
      if (row == (speaker_ ? 4 : 3)) settings_page_ = SettingsPage::Ambient;
      break;
    case MenuPage::Closed:
      break;
  }
  dirty_ = true;
  return TouchAction::None;
}

int TokenMonitor::menu_button_count() const {
  switch (menu_page_) {
    case MenuPage::Main: return combined_ ? 3 : 2;
    case MenuPage::Hermes: return 2;
    case MenuPage::Monitor: return 6;
    case MenuPage::Device: return speaker_ ? 5 : 4;
    case MenuPage::Closed: return 0;
  }
  return 0;
}

TokenMonitor::MenuButton TokenMonitor::menu_button(int index) const {
  constexpr int left = 64, width = 338, gutter = 20;
  constexpr int column = (width - gutter) / 2;
  switch (menu_page_) {
    case MenuPage::Main:
      return {61, (combined_ ? 132 : 173) + index * 85, 344, 67};
    case MenuPage::Hermes:
      return {left, 147 + index * 79, width, 61};
    case MenuPage::Device:
      return {left, 130 + index * 52, width, 44};
    case MenuPage::Monitor:
      if (index == 0) return {left, 132, width, 50};
      if (index == 5) return {left, 333, width, 46};
      // Four page shortcuts share a two-column grid between the two wide actions.
      return {left + (index - 1) % 2 * (column + gutter), 196 + (index - 1) / 2 * 68, column, 54};
    case MenuPage::Closed:
      return {};
  }
  return {};
}

void TokenMonitor::set_menu_battery(std::optional<uint8_t> percent, bool charging) {
  if (menu_battery_ == percent && menu_charging_ == charging) return;
  menu_battery_ = percent;
  menu_charging_ = charging;
  if (menu_page_ == MenuPage::Main) dirty_ = true;
}

void TokenMonitor::draw_menu(Canvas& c, bool zh, bool network, RelayState relay) const {
  navigation_icon(c, true);
  c.fill_round_rect(kReturnLeft, kReturnTop, kReturnWidth, kReturnHeight, 15, kPanel);
  centered(c, kReturnTop + 17, tr(zh, "< Back", "< 返回"), 2, kBright);
  const auto draw_button = [&](int index, std::string_view title, std::string_view value = {},
                               uint16_t value_color = kAccent) {
    const auto button = menu_button(index);
    const int mid = button.y + button.height / 2;
    const int right_edge = button.x + button.width;
    const int inset = button.width < 200 ? 13 : 20;
    c.fill_round_rect(button.x, button.y, button.width, button.height, 12, kPanel);
    text_at(c, button.x + inset, mid - 7, title, 2, kBright);
    if (!value.empty()) right(c, right_edge - inset, mid - 7, value, 2, value_color);
    else chevron(c, right_edge - inset, mid);
  };
  const auto draw_app = [&](int index, MenuIcon icon, std::string_view title, std::string_view status = {},
                            uint16_t status_color = kMuted) {
    const auto button = menu_button(index);
    app_card(c, button.x, button.y, button.width, button.height, icon, title, status, status_color);
  };
  const bool online = hermes_connection_ == HermesConnection::Online;
  const bool hermes_error = hermes_connection_ == HermesConnection::Offline ||
      hermes_connection_ == HermesConnection::AuthFailed || hermes_connection_ == HermesConnection::Error;
  const uint16_t connection_color = online ? kHealthy : hermes_error ? kWarning : kMuted;
  switch (menu_page_) {
    case MenuPage::Main: {
      const bool relay_warning = relay == RelayState::Cached || relay_failed(relay);
      const uint16_t relay_color = relay == RelayState::Current ? kHealthy : relay_warning ? kWarning : kMuted;
      draw_menu_battery(c, menu_battery_, menu_charging_);
      centered(c, 82, tr(zh, "Main menu", "主菜单"), 3, kBright);
      draw_app(0, MenuIcon::Monitor, "Token Monitor", source_status_text(zh, relay, using_phone()), relay_color);
      if (combined_)
        draw_app(1, MenuIcon::Hermes, "Hermes", hermes_status_text(zh, hermes_connection_), connection_color);
      draw_app(menu_button_count() - 1, MenuIcon::Settings, tr(zh, "Settings", "设置"),
               network ? tr(zh, "Wi-Fi connected", "Wi-Fi 已连接") : tr(zh, "Wi-Fi offline", "Wi-Fi 离线"),
               network ? kHealthy : kWarning);
      break;
    }
    case MenuPage::Monitor:
      centered(c, 82, "Token Monitor", 2, kBright);
      draw_button(0, tr(zh, "Resume", "继续看板"), zh ? kPagesZh[page_] : kPages[page_]);
      for (int page = 0; page < 4; ++page) draw_button(page + 1, zh ? kPagesZh[page] : kPages[page]);
      draw_button(5, tr(zh, "Monitor settings", "看板设置"));
      break;
    case MenuPage::Hermes:
      centered(c, 82, "Hermes", 3, kBright);
      draw_button(0, tr(zh, "Status", "状态"), hermes_status_text(zh, hermes_connection_), connection_color);
      draw_button(1, tr(zh, "Hermes settings", "Hermes 设置"));
      if (online) centered(c, 326, tr(zh, "Hold blue to talk", "长按蓝键说话"), 2, kMuted);
      break;
    case MenuPage::Device:
      centered(c, 68, tr(zh, "Device settings", "设备设置"), zh ? 3 : 2, kBright);
      centered(c, 107, network ? tr(zh, "Network online", "网络已连接")
                               : tr(zh, "Offline", "网络未连接"), 2, network ? kMuted : kWarning);
      draw_button(0, tr(zh, "Language", "语言"), tr(zh, "English", "简体中文"));
      draw_button(1, "Wi-Fi", wifi_setup_ ? tr(zh, "Set up >", "配网 >") : tr(zh, "Via USB", "USB 配置"));
      draw_button(2, tr(zh, "Brightness", "亮度"));
      if (speaker_) draw_button(3, tr(zh, "Volume", "音量"));
      draw_button(menu_button_count() - 1, tr(zh, "Display / LED", "显示与灯"));
      break;
    case MenuPage::Closed:
      break;
  }
}

void TokenMonitor::set_quota_view(QuotaView view, uint32_t now) {
  quota_view_ = view;
  update_quota_view(now);
}

void TokenMonitor::update_quota_view(uint32_t now) {
  bool cycle = quota_view_ == QuotaView::Cycle;
  if (quota_view_ == QuotaView::Automatic && has_data() && !ring_provider_.empty()) {
    // Upgrades with just a saved provider start on its available window.
    const int64_t server_now = snapshot_as_of() + (now - received_at_) / 1000;
    cycle = !lowest_quota(data_, ring_provider_, false, server_now) &&
             lowest_quota(data_, ring_provider_, true, server_now);
  }
  if (cycle == cycle_quotas_) return;
  cycle_quotas_ = cycle;
  if (page_ == 1) detail_ = 0;
  dirty_ = true;
}

size_t TokenMonitor::quota_count() const { return quota_rows(data_, cycle_quotas_).count; }

void TokenMonitor::open_settings(bool open) {
  settings_page_ = open ? SettingsPage::General : SettingsPage::Closed;
  provider_page_ = 0;
  confirm_forget_phone_ = false;
  dirty_ = true;
}

void TokenMonitor::set_language(Language language) {
  if (language == language_) return;
  language_ = language;
  dirty_ = true;
}

void TokenMonitor::set_refresh_seconds(uint32_t seconds) {
  if (seconds == refresh_seconds_) return;
  refresh_seconds_ = seconds;
  refresh();
  dirty_ = true;
}

void TokenMonitor::set_ambient_settings(AmbientSettings settings) {
  ambient_settings_ = settings;
  dirty_ = true;
}

void TokenMonitor::set_ring_provider(std::string_view provider, uint32_t now) {
  ring_provider_ = provider;
  update_quota_view(now);
  dirty_ = true;
}

void TokenMonitor::next(int step) {
  if (settings_page_ != SettingsPage::Closed) {
    open_settings(false);
    return;
  }
  if (menu_page_ != MenuPage::Closed) {
    menu_back();
    return;
  }
  page_ = (page_ + step + 4) % 4;
  detail_ = 0;
  dirty_ = true;
}

void TokenMonitor::detail() {
  if (settings_page_ != SettingsPage::Closed || menu_page_ != MenuPage::Closed) return;
  size_t pages = page_ == 2 ? 4 : 2;
  if (page_ == 1 || page_ == 3) {
    const size_t count = page_ == 1 ? quota_count() : data_["devices"].size();
    const size_t per_page = page_ == 1 ? kQuotaRows : kDeviceRows;
    pages = std::max<size_t>(1, (count + per_page - 1) / per_page);
  }
  detail_ = (detail_ + 1) % pages;
  dirty_ = true;
}

TouchAction TokenMonitor::touch(bool down, int x, int y, uint32_t now, std::string_view& provider) {
  if (down) {
    if (!touching_) {
      first_x_ = x;
      first_y_ = y;
      touch_at_ = now;
    }
    touching_ = true;
    last_x_ = x;
    last_y_ = y;
    return TouchAction::None;
  }
  if (!touching_) return TouchAction::None;
  touching_ = false;
  const int dx = last_x_ - first_x_;
  const int dy = last_y_ - first_y_;
  const bool tap = std::abs(dx) < 18 && std::abs(dy) < 18;
  const bool header = first_y_ < 118 && first_x_ >= 96 && first_x_ <= 370;
  const uint32_t held = now - touch_at_;
  const bool short_tap = tap && held < 550;
  if (tap && menu_page_ == MenuPage::Closed && first_y_ < 118 && held >= 650)
    return TouchAction::HermesSettings;
  const bool swipe_back = dx >= 42 && dx > std::abs(dy);
  const bool in_columns = first_x_ >= 76 && first_x_ <= 390;
  if (settings_page_ == SettingsPage::Ring) {
    if (swipe_back || (short_tap && (header || first_y_ >= 395))) {
      open_settings(true);
    } else {
      const auto options = ring_providers(data_);
      const size_t pages = (options.size() + kProviderRows - 1) / kProviderRows;
      provider_page_ = std::min(provider_page_, pages - 1);
      const int offset = first_y_ - kPickerTop;
      if ((std::abs(dy) > 38 && std::abs(dy) > std::abs(dx)) ||
          (short_tap && first_y_ >= 350 && first_y_ < 395)) {
        provider_page_ = (provider_page_ + (dy > 38 ? pages - 1 : 1)) % pages;
        dirty_ = true;
      } else if (short_tap && in_columns && offset >= 0 && offset / kPickerStep < static_cast<int>(kProviderRows) &&
                 offset % kPickerStep < kPickerHeight) {
        const size_t row = provider_page_ * kProviderRows + static_cast<size_t>(offset / kPickerStep);
        if (row < options.size()) {
          provider = options[row];
          return TouchAction::RingProvider;
        }
      }
    }
  } else if (settings_page_ == SettingsPage::Ambient) {
    if (swipe_back || (short_tap && (header || (first_y_ >= 351 && first_y_ < 399)))) {
      open_settings(menu_page_ != MenuPage::Device);
    } else if (short_tap && in_columns && first_y_ >= kSettingsTop) {
      const int offset = first_y_ - kSettingsTop;
      if (offset % kSettingsStep < kSettingsHeight) {
        switch (offset / kSettingsStep) {
          case 0: return TouchAction::AmbientMode;
          case 1: return TouchAction::AmbientDelay;
          case 2: return TouchAction::AmbientDuration;
          case 3: return power_led_.has_value() ? TouchAction::PowerLed : TouchAction::None;
        }
      }
    }
  } else if (settings_page_ == SettingsPage::Source) {
    if (swipe_back || (short_tap && (header || (first_y_ >= 351 && first_y_ < 399)))) {
      open_settings(true);
    } else if (short_tap && in_columns && first_y_ >= kSettingsTop) {
      const int offset = first_y_ - kSettingsTop;
      if (offset % kSettingsStep < kSettingsHeight) {
        switch (offset / kSettingsStep) {
          case 0: return TouchAction::SourceRelay;
          case 1: return TouchAction::SourcePhone;
          case 2:
            if (!phone_paired_) return TouchAction::PairPhone;
            if (confirm_forget_phone_) {
              confirm_forget_phone_ = false;
              return TouchAction::ForgetPhone;
            }
            confirm_forget_phone_ = true;
            dirty_ = true;
            break;
        }
      }
    }
  } else if (settings_page_ == SettingsPage::Devices) {
    const auto rows = ordered_devices(data_["devices"], device_order_draft_);
    const bool editable = !using_phone() && editable_devices(data_["devices"]);
    const size_t pages = (rows.count + kDeviceRows - 1) / kDeviceRows;
    if (swipe_back || (short_tap && (header || (in_columns && first_y_ >= 384 && first_y_ < 427 && first_x_ < 182)))) {
      open_settings(false);
    } else if (editable && short_tap && in_columns && first_y_ >= 384 && first_y_ < 427) {
      if (first_x_ >= 288) return TouchAction::SaveDeviceOrder;
      if (first_x_ >= 182) {
        device_order_draft_.clear();
        device_order_page_ = 0;
        device_order_save_failed_ = false;
        dirty_ = true;
      }
    } else if (editable && pages > 1 && std::abs(dy) > 38 && std::abs(dy) > std::abs(dx)) {
      device_order_page_ = (device_order_page_ + (dy > 0 ? pages - 1 : 1)) % pages;
      dirty_ = true;
    } else if (editable && short_tap && first_x_ >= 246 && first_x_ <= 377 && first_y_ >= kSettingsTop) {
      const int offset = first_y_ - kSettingsTop;
      const auto visible_row = static_cast<size_t>(offset / kSettingsStep);
      const size_t row = device_order_page_ * kDeviceRows + visible_row;
      const int step = first_x_ < 313 ? -1 : 1;
      const int target = static_cast<int>(row) + step;
      if (visible_row < kDeviceRows && offset % kSettingsStep < kSettingsHeight && row < rows.count && target >= 0 &&
          static_cast<size_t>(target) < rows.count) {
        move_device(device_order_draft_, rows, row, static_cast<size_t>(target));
        device_order_page_ = static_cast<size_t>(target) / kDeviceRows;
        device_order_save_failed_ = false;
        dirty_ = true;
      }
    }
  } else if (settings_page_ == SettingsPage::General) {
    if (swipe_back || (short_tap && (header || (first_y_ >= 389 && first_y_ < 423)))) {
      open_settings(false);
    } else if (short_tap && in_columns && first_y_ >= kSettingsTop) {
      const int offset = first_y_ - kSettingsTop;
      if (offset % kSettingsStep < kSettingsHeight) {
        switch (offset / kSettingsStep) {
          case 0: return TouchAction::Language;
          case 1: return TouchAction::Interval;
          case 2:
            if (phone_available_ && first_x_ < 227) {
              settings_page_ = SettingsPage::Source;
              dirty_ = true;
              break;
            }
            if (phone_available_ && first_x_ < 239) break;
            refresh();
            open_settings(false);
            menu_page_ = MenuPage::Closed;
            break;
          case 3:
            provider_page_ = 0;
            settings_page_ = SettingsPage::Ring;
            dirty_ = true;
            break;
          case 4:
            settings_page_ = SettingsPage::Ambient;
            dirty_ = true;
            break;
        }
      }
    }
  } else if (menu_page_ != MenuPage::Closed) {
    const bool return_hit = first_x_ >= kReturnLeft && first_x_ < kReturnLeft + kReturnWidth &&
                            first_y_ >= kReturnTop && first_y_ < kReturnTop + kReturnHeight;
    if (swipe_back || (short_tap && (header_button_hit(first_x_, first_y_, kMenuButtonX) || return_hit))) {
      menu_back();
    } else if (short_tap) {
      const int buttons = menu_button_count();
      for (int index = 0; index < buttons; ++index) {
        if (menu_button(index).contains(first_x_, first_y_)) return menu_select(index);
      }
    }
  } else if (std::abs(dx) >= 42 && std::abs(dx) > std::abs(dy)) {
    next(dx < 0 ? 1 : -1);
  } else if (dy < -38 && std::abs(dy) > std::abs(dx)) {
    detail();
  } else if (tap) {
    if (short_tap && header_button_hit(first_x_, first_y_, kMenuButtonX)) {
      menu_page_ = MenuPage::Main;
      dirty_ = true;
    } else if (short_tap && (header || header_button_hit(first_x_, first_y_, kSettingsButtonX))) open_settings(true);
    else if (page_ == 3 && short_tap && !using_phone() && has_data() && first_x_ >= 141 && first_x_ <= 325 &&
             first_y_ >= kDeviceOrderTop && first_y_ < kDeviceOrderTop + kDeviceOrderHeight) {
      device_order_draft_ = device_order_;
      device_order_page_ = 0;
      device_order_save_failed_ = false;
      settings_page_ = SettingsPage::Devices;
      dirty_ = true;
    } else if (page_ == 1 && short_tap && first_x_ >= 91 && first_x_ < 375 &&
             first_y_ >= kQuotaTabsY && first_y_ < kQuotaTabsY + kQuotaTabsHeight) {
      detail_ = 0;
      dirty_ = true;
      return first_x_ >= 233 ? TouchAction::CycleQuotas : TouchAction::ShortQuotas;
    }
    else if (first_y_ >= 391) refresh();
    else if (held < 550 && first_y_ >= 118) detail();
  }
  return TouchAction::None;
}

void TokenMonitor::draw(hg::Display& display, uint32_t now, bool network, bool relay_configured,
                        bool force, bool ambient) {
  const auto info = display.info();
  if (info.width != 466 || info.height != 466 || display.framebuffer_rows() != 0) return;
  const bool redraw = display.take_redraw_request();
  if (!dirty_ && network == network_ && ambient == last_ambient_ && !force && !redraw &&
      now - last_frame_ < 15000) return;
  dirty_ = false;
  network_ = network;
  last_frame_ = now;
  last_ambient_ = ambient;
  Canvas c(display.framebuffer(), info.width, info.height, info.swap_bytes);
  c.fill_rect(0, 0, info.width, info.height, kBackground);
  const bool zh = language_ == Language::Chinese;
  const bool present = data_.is_object();
  const int64_t elapsed = static_cast<uint32_t>(now - received_at_) / 1000;
  const int64_t server_now = snapshot_as_of() + elapsed;
  const bool source_connected = using_phone() ? phone_connected_ : network;
  const bool stale = present ? snapshot_stale(now, network) : !source_connected || relay_failed(relay_result_);
  const auto relay = relay_state(now, network, relay_configured);
  if (ambient) {
    ambient_face(c, data_, ring_provider_, cycle_quotas_, zh, server_now, stale, now);
    display.flush(0, info.height);
    return;
  }
  const char* title = zh ? kPagesZh[page_] : page_ == 1 ? "Quota left" : kPages[page_];
  if (settings_page_ != SettingsPage::Closed) {
    if (settings_page_ == SettingsPage::Ring) {
      centered(c, 82, tr(zh, "Outer ring", "外圈"), 3, kBright);
      const auto providers = ring_providers(data_);
      provider_page_ = std::min(provider_page_, (providers.size() - 1) / kProviderRows);
      ring_picker(c, providers, provider_page_, ring_provider_, zh);
    } else if (settings_page_ == SettingsPage::Ambient) {
      centered(c, 82, tr(zh, "Display and LED", "显示与指示灯"), 3, kBright);
      ambient_settings_menu(c, zh, ambient_settings_, power_led_);
    } else if (settings_page_ == SettingsPage::Source) {
      centered(c, 82, tr(zh, "Data source", "数据来源"), 3, kBright);
      source_menu(c, zh, using_phone(), phone_paired_, phone_connected_, confirm_forget_phone_);
    } else if (settings_page_ == SettingsPage::Devices) {
      const auto rows = ordered_devices(data_["devices"], device_order_draft_);
      if (rows.count == 0) device_order_page_ = 0;
      else device_order_page_ = std::min(device_order_page_, (rows.count - 1) / kDeviceRows);
      draw_device_order(c, rows, !using_phone() && editable_devices(data_["devices"]),
                        device_order_save_failed_, device_order_page_, zh);
    } else {
      centered(c, 82, tr(zh, "Settings", "设置"), 3, kBright);
      settings(c, zh, refresh_seconds_, network, ring_provider_, ambient_settings_.mode, phone_available_);
    }
    display.flush(0, info.height);
    return;
  }
  if (menu_page_ != MenuPage::Closed) {
    draw_menu(c, zh, network, relay);
    display.flush(0, info.height);
    return;
  }
  if (!ring_provider_.empty()) {
    const auto* quota = present && !stale ? lowest_quota(data_, ring_provider_, cycle_quotas_, server_now) : nullptr;
    quota_ring(c, ring_provider_, quota, cycle_quotas_, zh);
  }
  centered(c, 82, title, 3, kBright);
  navigation_icon(c, false);
  settings_icon(c);

  if (present) {
    switch (page_) {
      case 0: overview(c, data_, detail_ != 0, zh); break;
      case 1: quotas(c, data_, detail_, server_now, cycle_quotas_, zh); break;
      case 2: trend(c, data_["trend"], detail_, zh); break;
      case 3: {
        const DeviceOrder no_order;
        const auto rows = ordered_devices(data_["devices"], using_phone() ? no_order : device_order_);
        devices(c, rows, detail_, server_now, zh, !using_phone());
        break;
      }
    }
  } else {
    centered(c, 190, source_status_text(zh, relay, using_phone()), 2, kBright);
    if (using_phone())
      centered(c, 224, tr(zh, "Open Companion on phone", "请在手机上打开 Companion"), 2, kMuted);
    else if (!network)
      centered(c, 224, tr(zh, "Connect Wi-Fi", "请连接 Wi-Fi"), 2, kMuted);
    else if (relay == RelayState::NotConfigured || relay == RelayState::AuthFailed)
      centered(c, 224, tr(zh, "Check relay via USB", "通过 USB 检查中继"), 2, kMuted);
    centered(c, 252, tr(zh, "Tap title for settings", "点按标题进入设置"), 2, kMuted);
  }
  for (int i = 0; i < 4; ++i) c.fill_circle(209 + 16 * i, 392, i == page_ ? 4 : 2, i == page_ ? kAccent : kMuted);
  centered(c, 406, !present ? (source_connected ? tr(zh, "Tap to refresh", "点按刷新")
                                       : tr(zh, "Offline", "离线"))
                            : (stale ? tr(zh, "Cached ", "缓存 ") : tr(zh, "Updated ", "更新 ")) +
                                  age(elapsed, zh) + tr(zh, " ago", "前"),
           2, stale ? kWarning : kMuted);
  display.flush(0, info.height);
}

}  // namespace stopwatch
