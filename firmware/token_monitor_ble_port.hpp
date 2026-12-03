#pragma once

#include <cstdint>

namespace hg { class App; }
struct ble_gatt_access_ctxt;

namespace hgp {
int token_monitor_ble_access(ble_gatt_access_ctxt* context);
void token_monitor_ble_reset();
void token_monitor_ble_tick(hg::App& app);
}  // namespace hgp
