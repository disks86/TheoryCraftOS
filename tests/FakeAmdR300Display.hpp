/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Display fakes of the R300 unit's tests: EDID blocks built from a timing (EDID 1.3: header, digital flag, established timings, one
// detailed timing, dummy descriptors, checksum), a DDC bus per connector that serves an EDID the way a monitor's EEPROM answers at 0x50
// (the offset written, then read; nothing answers without an EDID), DAC load detection by table, and host memory as video memory.
#pragma once
#include <stdint.h>
#include <string.h>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Connectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Screen.hpp"

namespace drivertest {

struct EdidTimingSpec {
  uint32_t clock_khz;
  uint16_t hactive, hblank, hsync_offset, hsync_width;
  uint16_t vactive, vblank, vsync_offset, vsync_width;
  bool hpos, vpos;
};

inline std::vector<uint8_t> make_edid(bool digital, const EdidTimingSpec& t, uint8_t established1 = 0, uint8_t established2 = 0) {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  memcpy(e.data(), header, 8);
  e[8] = 0x10, e[9] = 0xAC;            // a manufacturer id
  e[18] = 1, e[19] = 3;                // EDID 1.3
  e[20] = digital ? 0x80 : 0x00;
  e[0x23] = established1, e[0x24] = established2;
  for (uint32_t i = 0x26; i < 0x36; ++i) e[i] = 0x01;   // standard timings unused
  uint8_t* d = e.data() + 54;
  const uint32_t clk = t.clock_khz / 10;
  d[0] = static_cast<uint8_t>(clk), d[1] = static_cast<uint8_t>(clk >> 8);
  d[2] = static_cast<uint8_t>(t.hactive), d[3] = static_cast<uint8_t>(t.hblank);
  d[4] = static_cast<uint8_t>(((t.hactive >> 8) << 4) | ((t.hblank >> 8) & 0xF));
  d[5] = static_cast<uint8_t>(t.vactive), d[6] = static_cast<uint8_t>(t.vblank);
  d[7] = static_cast<uint8_t>(((t.vactive >> 8) << 4) | ((t.vblank >> 8) & 0xF));
  d[8] = static_cast<uint8_t>(t.hsync_offset), d[9] = static_cast<uint8_t>(t.hsync_width);
  d[10] = static_cast<uint8_t>(((t.vsync_offset & 0xF) << 4) | (t.vsync_width & 0xF));
  d[11] = static_cast<uint8_t>(((t.hsync_offset >> 8) << 6) | (((t.hsync_width >> 8) & 3) << 4) | (((t.vsync_offset >> 4) & 3) << 2) |
                               ((t.vsync_width >> 4) & 3));
  d[17] = static_cast<uint8_t>(0x18 | (t.vpos ? 0x04 : 0) | (t.hpos ? 0x02 : 0));
  for (uint32_t slot = 1; slot < 4; ++slot) e[54 + slot * 18 + 3] = 0x10;   // dummy descriptors
  uint8_t sum = 0;
  for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}
// VESA 1280x1024 at 60 Hz (108 MHz) and 1024x768 at 60 Hz (65 MHz) as EDID detailed timings.
inline EdidTimingSpec edid_1280x1024() { return {108000, 1280, 408, 48, 112, 1024, 42, 1, 3, true, true}; }
inline EdidTimingSpec edid_1024x768() { return {65000, 1024, 320, 24, 136, 768, 38, 3, 6, false, false}; }
// Established timings I and II: 640x480 at 60 Hz (byte 0x23 bit 5), 800x600 at 60 Hz (byte 0x23 bit 0), 1024x768 at 60 Hz (0x24 bit 3).
inline constexpr uint8_t kEst640x480 = 0x20, kEst800x600 = 0x01, kEst1024x768 = 0x08;

// A monitor's EEPROM at 0x50: a write sets the offset, a read returns the bytes from it.
class FakeEdidBus final : public hardware::II2cBus {
 public:
  bool transfer(ArrayView<Message> messages) override {
    std::lock_guard<std::mutex> g(lock_);
    ++transfers;
    if (edid.empty()) return false;   // no monitor: the address is not acknowledged
    for (const Message& m : messages) {
      if (m.address == 0x30) {
        if (!m.read && m.data.size() > 0) segment_ = m.data[0];
        continue;
      }
      if (m.address != 0x50) return false;
      if (!m.read) {
        if (m.data.size() > 0) offset_ = m.data[0];
        continue;
      }
      for (uint64_t i = 0; i < m.data.size(); ++i) {
        const size_t at = segment_ * 256u + offset_ + i;
        m.data[i] = at < edid.size() ? edid[at] : 0xFF;
      }
    }
    segment_ = 0;
    return true;
  }
  std::vector<uint8_t> edid;
  uint32_t transfers = 0;

 private:
  std::mutex lock_;
  uint32_t offset_ = 0, segment_ = 0;
};

class FakeDdcBuses final : public hardware::amd_r300::IAmdR300DdcBuses {
 public:
  hardware::II2cBus* select(uint32_t index) override {
    ++selects;
    return index < 8 && present[index] ? &bus[index] : nullptr;
  }
  bool select_clock_data(uint32_t index) override {
    ++clock_data_selects;
    last_clock_data = index;
    return !fail_clock_data;
  }
  FakeEdidBus bus[8];
  bool present[8] = {};
  uint32_t selects = 0, clock_data_selects = 0, last_clock_data = 0xFF;
  bool fail_clock_data = false;
};

class FakeLoadDetect final : public hardware::amd_r300::IAmdR300LoadDetect {
 public:
  hardware::amd_r300::DetectStatus load_detect(const hardware::amd_r300::ScreenConnector& c) override {
    ++calls;
    for (uint32_t i = 0; i < 8; ++i) {
      if (devices[i] != 0 && (devices[i] & c.analog_devices) != 0) return status[i];
    }
    return hardware::amd_r300::DetectStatus::Disconnected;
  }
  uint32_t devices[8] = {};   // analogue device bits ...
  hardware::amd_r300::DetectStatus status[8] = {};   // ... and what their load detection finds
  uint32_t calls = 0;
};

// Video memory in host memory, GPU addresses from `base`.
class FakeScanoutMemory final : public hardware::amd_r300::IAmdR300ScanoutMemory {
 public:
  explicit FakeScanoutMemory(uint64_t base, uint64_t bytes = 64u << 20) : base_(base), memory_(bytes, 0xCC) {}
  bool allocate(uint64_t bytes, Block* out) override {
    ++allocations;
    if (fail || live_ == 2 || bytes > memory_.size() / 2) return false;
    const uint32_t slot = used_[0] ? 1 : 0;
    used_[slot] = true;
    ++live_;
    out->gpu_address = base_ + slot * (memory_.size() / 2);
    out->cpu = ByteView(memory_.data() + slot * (memory_.size() / 2), bytes);
    out->token = slot + 1;
    return true;
  }
  void release(Block& block) override {
    if (block.token == 0 || block.token > 2 || !used_[block.token - 1]) {
      ++bad_releases;
      return;
    }
    used_[block.token - 1] = false;
    --live_;
    ++releases;
    block = Block();
  }
  uint32_t live() const { return live_; }
  uint8_t byte(uint64_t gpu) const { return memory_[gpu - base_]; }
  bool fail = false;
  uint32_t allocations = 0, releases = 0, bad_releases = 0;

 private:
  uint64_t base_;
  std::vector<uint8_t> memory_;
  bool used_[2] = {};
  uint32_t live_ = 0;
};

}  // namespace drivertest
