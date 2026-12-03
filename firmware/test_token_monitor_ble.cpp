#include "check.hpp"
#include "hg/token_monitor_ble.hpp"

#include <array>
#include <limits>

namespace {
using stopwatch::BleSnapshotReceiver;
using stopwatch::BleSnapshot;
using Result = BleSnapshotReceiver::Result;
constexpr std::array<uint8_t, 10> start{1, 1, 0x34, 0x12, 9, 0, 0x26, 0x39, 0xf4, 0xcb};
constexpr std::array<uint8_t, 11> first{1, 2, 0x34, 0x12, 0, 0, '1', '2', '3', '4', '5'};
constexpr std::array<uint8_t, 10> second{1, 2, 0x34, 0x12, 5, 0, '6', '7', '8', '9'};
constexpr std::array<uint8_t, 4> commit{1, 3, 0x34, 0x12};

template <size_t N>
Result send(BleSnapshotReceiver& receiver, BleSnapshot& message, const std::array<uint8_t, N>& frame,
            uint32_t now = 0) {
  return receiver.frame(frame.data(), frame.size(), now, message);
}
}  // namespace

TEST("StopWatch BLE accepts ordered little-endian snapshot frames with the Kotlin CRC fixture") {
  BleSnapshotReceiver receiver;
  BleSnapshot message;
  CHECK(send(receiver, message, start) == Result::Staged);
  CHECK(send(receiver, message, first) == Result::Staged);
  CHECK(send(receiver, message, second) == Result::Staged);
  CHECK(!message.data);
  CHECK(send(receiver, message, commit) == Result::Complete);
  CHECK_EQ(message.sequence, 0x1234);
  CHECK(message.body() == "123456789");
  CHECK(send(receiver, message, commit) == Result::Invalid);
}

TEST("StopWatch BLE clears an invalid, truncated, corrupted, or expired snapshot") {
  BleSnapshotReceiver receiver;
  BleSnapshot message;
  auto wrong = first;
  wrong[2] = 0x35;
  CHECK(send(receiver, message, start) == Result::Staged);
  CHECK(send(receiver, message, wrong) == Result::Invalid);
  CHECK(send(receiver, message, first) == Result::Invalid);
  CHECK(send(receiver, message, start) == Result::Staged);
  CHECK(send(receiver, message, second) == Result::Invalid);
  CHECK(send(receiver, message, start) == Result::Staged);
  CHECK(send(receiver, message, first) == Result::Staged);
  CHECK(send(receiver, message, commit) == Result::Invalid);
  wrong = first;
  wrong[6] = '0';
  CHECK(send(receiver, message, start) == Result::Staged);
  CHECK(send(receiver, message, wrong) == Result::Staged);
  CHECK(send(receiver, message, second) == Result::Staged);
  CHECK(send(receiver, message, commit) == Result::Invalid);
  CHECK(send(receiver, message, start, std::numeric_limits<uint32_t>::max() - 500) == Result::Staged);
  CHECK(send(receiver, message, first, 8000) == Result::Invalid);
  CHECK(!message.data);
}
