#include "token_monitor_ble_port.hpp"

#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_HG_BOARD_STOPWATCH
#include <mutex>

#include "esp_timer.h"
#include "hg/app.hpp"
#include "hg/token_monitor_ble.hpp"
#include "host/ble_hs.h"

namespace {
enum class Receipt : uint8_t { Idle, Pending, Applied, Rejected };

std::mutex mailbox;
stopwatch::BleSnapshotReceiver receiver;
stopwatch::BleSnapshot committed;
Receipt receipt = Receipt::Idle;
bool accepting = false;
uint16_t last_sequence = 0;
uint32_t refresh = 0;
uint32_t generation = 0;

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void reset_locked() {
  receiver.reset();
  committed = {};
  receipt = Receipt::Idle;
  ++generation;
}
}  // namespace

namespace hgp {

int token_monitor_ble_access(ble_gatt_access_ctxt* context) {
  std::lock_guard<std::mutex> guard(mailbox);
  if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
    const uint8_t status[] = {
        1, static_cast<uint8_t>(accepting), static_cast<uint8_t>(receipt),
        static_cast<uint8_t>(last_sequence), static_cast<uint8_t>(last_sequence >> 8),
        static_cast<uint8_t>(refresh), static_cast<uint8_t>(refresh >> 8),
        static_cast<uint8_t>(refresh >> 16), static_cast<uint8_t>(refresh >> 24),
    };
    return os_mbuf_append(context->om, status, sizeof(status)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
  }
  if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR || !accepting) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
  if (receipt == Receipt::Pending) return BLE_ATT_ERR_INSUFFICIENT_RES;
  uint8_t bytes[stopwatch::kBleWriteBytes];
  uint16_t size = OS_MBUF_PKTLEN(context->om);
  if (size > sizeof(bytes) || ble_hs_mbuf_to_flat(context->om, bytes, sizeof(bytes), &size) != 0) {
    receiver.reset();
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  }
  using Frame = stopwatch::BleSnapshotReceiver::Result;
  switch (receiver.frame(bytes, size, now_ms(), committed)) {
    case Frame::Invalid: return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    case Frame::Complete:
      last_sequence = committed.sequence;
      receipt = Receipt::Pending;
      break;
    case Frame::Staged:
      if (bytes[1] == 1) receipt = Receipt::Idle;
      break;
  }
  return 0;
}

void token_monitor_ble_reset() {
  std::lock_guard<std::mutex> guard(mailbox);
  reset_locked();
}

void token_monitor_ble_tick(hg::App& app) {
  stopwatch::BleSnapshot snapshot;
  uint32_t revision;
  {
    std::lock_guard<std::mutex> guard(mailbox);
    const bool phone = app.token_monitor_phone_source();
    if (accepting != phone) {
      reset_locked();
      accepting = phone;
    }
    refresh = app.token_monitor_refresh_id();
    receiver.expire(now_ms());
    if (!committed.data) return;
    snapshot = std::move(committed);
    revision = generation;
  }
  const bool applied = app.token_monitor_apply_phone(snapshot.body());
  {
    std::lock_guard<std::mutex> guard(mailbox);
    if (generation == revision) receipt = applied ? Receipt::Applied : Receipt::Rejected;
  }
}

}  // namespace hgp
#else
namespace hgp {
int token_monitor_ble_access(ble_gatt_access_ctxt*) { return 0; }
void token_monitor_ble_reset() {}
void token_monitor_ble_tick(hg::App&) {}
}  // namespace hgp
#endif
