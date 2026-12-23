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

// What every Nv30 host test shares: the CHECK macro, the end-of-test report, a chip description by chipset number, and a BAR0 model whose
// VGA CRTC index/data ports (0x6013d4/0x6013d5, +0x2000 for head 1) behave as indexed registers (docs/Hardware/Nvidia/NV30NV40.md
// section 6). Everything else of BAR0 is a plain RegisterModel (tests/RegisterModel.hpp).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <array>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "RegisterModel.hpp"

namespace nv30test {

inline int g_failed = 0;

inline int report(const char* name) {
  if (g_failed == 0) {
    printf("%s: all passed\n", name);
    return 0;
  }
  printf("%s: %d failed\n", name, g_failed);
  return 1;
}

inline hardware::nv_nv30::Nv30Chip chip(uint8_t chipset) {
  const auto c = hardware::nv_nv30::nv30_describe_chip(chipset);
  if (!c.has_value()) {
    printf("test set-up: chipset 0x%x unknown\n", chipset);
    ++g_failed;
    return {};
  }
  return c.value();
}

// The chipsets of the chip table (section 1).
inline constexpr uint8_t kChipsets[] = {0x30, 0x31, 0x34, 0x35, 0x36, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45,
                                        0x46, 0x47, 0x49, 0x4a, 0x4b, 0x4c, 0x4e, 0x63, 0x67, 0x68};

// A part of BAR0 that a richer model answers (VRAM behind PRAMIN and PEEPHOLE, FakeNv30Vram.hpp). Called with the BAR0 model's lock not
// held; true when the hook took the access.
class Bar0Hook {
 public:
  virtual bool hook_read(uint64_t offset, uint8_t bytes, uint64_t* value) = 0;
  virtual bool hook_write(uint64_t offset, uint8_t bytes, uint64_t value) = 0;

 protected:
  ~Bar0Hook() = default;
};

// BAR0 of an NV30/NV40 chip: a RegisterModel for every 32-bit register plus the CRTC files of both heads behind their index/data ports.
// Assumptions of this model: the CRTC index port keeps the last index written (8 bits) and the data port reads and writes the register it
// selects; no CRTC register has side effects; writes of the data port are logged as (index, value) per head.
class Bar0Model final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint64_t kBytes = 0x1000000;
  static constexpr uint64_t kCrtcIndex = 0x6013d4, kCrtcData = 0x6013d5;

  Bar0Model() : registers("bar0", kBytes) {}

  drivertest::RegisterModel registers;

  Bar0Hook* hook = nullptr;

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    uint64_t hooked = 0;
    if (hook && !is_dead() && hook->hook_read(offset, bytes, &hooked)) return hooked;
    const int head = crtc_head(offset);
    if (head >= 0 && bytes == 1) {
      std::lock_guard<std::mutex> guard(mutex_);
      if (dead_) return 0xff;
      if (offset == kCrtcIndex + 0x2000u * head) return index_[head];
      return crtc_[head][index_[head]];
    }
    return registers.read(offset, bytes);
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (hook && !is_dead() && hook->hook_write(offset, bytes, value)) return;
    const int head = crtc_head(offset);
    if (head >= 0 && bytes == 1) {
      std::lock_guard<std::mutex> guard(mutex_);
      if (offset == kCrtcIndex + 0x2000u * head) {
        index_[head] = static_cast<uint8_t>(value);
      } else {
        crtc_[head][index_[head]] = static_cast<uint8_t>(value);
        crtc_writes_[head].push_back({index_[head], static_cast<uint8_t>(value)});
      }
      return;
    }
    registers.write(offset, bytes, value);
  }

  uint64_t length() const override { return kBytes; }

  uint8_t cr(int head, uint8_t index) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return crtc_[head][index];
  }
  void set_cr(int head, uint8_t index, uint8_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    crtc_[head][index] = value;
  }
  struct CrWrite {
    uint8_t index, value;
  };
  std::vector<CrWrite> cr_writes(int head) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return crtc_writes_[head];
  }
  bool is_dead() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return dead_;
  }
  // All-ones on every access, like a device that fell off the bus.
  void set_dead(bool dead) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      dead_ = dead;
    }
    registers.set_dead(dead);
  }

 private:
  static int crtc_head(uint64_t offset) {
    if (offset == kCrtcIndex || offset == kCrtcData) return 0;
    if (offset == kCrtcIndex + 0x2000u || offset == kCrtcData + 0x2000u) return 1;
    return -1;
  }
  mutable std::mutex mutex_;
  uint8_t index_[2] = {0, 0};
  std::array<std::array<uint8_t, 256>, 2> crtc_{};
  std::vector<CrWrite> crtc_writes_[2];
  bool dead_ = false;
};

}  // namespace nv30test

#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      ++nv30test::g_failed;                                        \
    }                                                              \
  } while (0)
