#pragma once

#include <cstdint>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

namespace stopwatch {

constexpr size_t kBleSnapshotBytes = 8192;
constexpr size_t kBleWriteBytes = 512;

inline uint16_t ble_u16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
inline uint32_t ble_u32(const uint8_t* p) { return uint32_t(ble_u16(p)) | (uint32_t(ble_u16(p + 2)) << 16); }

inline uint32_t snapshot_crc32(std::string_view payload) {
  uint32_t result = 0xffffffff;
  for (const auto byte : payload) {
    result ^= static_cast<uint8_t>(byte);
    for (int i = 0; i < 8; ++i)
      result = (result >> 1) ^ (0xedb88320u & (0u - (result & 1u)));
  }
  return ~result;
}

struct BleSnapshot {
  std::unique_ptr<char[]> data;
  size_t size = 0;
  uint16_t sequence = 0;
  std::string_view body() const { return {data.get(), size}; }
};

class BleSnapshotReceiver {
 public:
  enum class Result { Invalid, Staged, Complete };

  Result frame(const uint8_t* bytes, size_t size, uint32_t now, BleSnapshot& complete) {
    expire(now);
    if (size < 4 || size > kBleWriteBytes || bytes[0] != 1) return invalid();
    const uint16_t sequence = ble_u16(bytes + 2);
    if (bytes[1] == 1) {
      if (size != 10) return invalid();
      const size_t length = ble_u16(bytes + 4);
      if (!length || length > kBleSnapshotBytes) return invalid();
      reset();
      pending_ = {std::unique_ptr<char[]>(new (std::nothrow) char[length]), length, sequence};
      if (!pending_.data) return invalid();
      checksum_ = ble_u32(bytes + 6);
      last_at_ = now;
      return Result::Staged;
    }
    if (!pending_.data || sequence != pending_.sequence) return invalid();
    if (bytes[1] == 2) {
      if (size <= 6 || ble_u16(bytes + 4) != received_ || size - 6 > pending_.size - received_)
        return invalid();
      for (size_t i = 6; i < size; ++i) pending_.data[received_++] = static_cast<char>(bytes[i]);
      last_at_ = now;
      return Result::Staged;
    }
    if (bytes[1] != 3 || size != 4 || received_ != pending_.size || snapshot_crc32(pending_.body()) != checksum_)
      return invalid();
    complete = std::move(pending_);
    reset();
    return Result::Complete;
  }

  void expire(uint32_t now) {
    if (pending_.data && now - last_at_ >= 8000) reset();
  }

  void reset() {
    pending_ = {};
    received_ = 0;
  }

 private:
  Result invalid() {
    reset();
    return Result::Invalid;
  }

  BleSnapshot pending_;
  size_t received_ = 0;
  uint32_t checksum_ = 0;
  uint32_t last_at_ = 0;
};

}  // namespace stopwatch
