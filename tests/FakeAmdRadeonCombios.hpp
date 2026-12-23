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

// Host test stand-ins for the COMBIOS parts of the Radeon KMS core (RadeonKmsCore/AmdRadeonCombios*): a builder for made-up COMBIOS
// images laid out as docs/Hardware/AMD/RadeonKmsCore.Combios.md sections 1 and 2 describe (signature, PCI data structure, BIOS header
// at 0x100 with its size byte, 16-bit table pointers), a PLL register file behind CLOCK_CNTL_INDEX/DATA, video memory of a chosen size
// behind MM_INDEX bit 31 / MM_DATA (addresses wrap at the size, as a board with less memory than the probe assumes), and an I2C recorder.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class CombiosRomBuilder {
 public:
  static constexpr uint32_t kHeader = 0x100;
  static constexpr uint32_t kHeaderSize = 0x74;   // covers every pointer of section 2 (the last is I2C_INFO at 0x70)

  explicit CombiosRomBuilder(uint32_t size = 0x2000) : image(size, 0) {
    image[0] = 0x55;
    image[1] = 0xaa;
    put16(0x18, 0x1c0);                // PCI data structure
    image[0x1c0] = 'P'; image[0x1c1] = 'C'; image[0x1c2] = 'I'; image[0x1c3] = 'R';
    put16(0x48, kHeader);
    image[kHeader + 4] = 'A'; image[kHeader + 5] = 'T';   // not "ATOM": a COMBIOS
    image[kHeader + 6] = kHeaderSize;
  }

  void put8(uint32_t at, uint8_t v) { image.at(at) = v; }
  void put16(uint32_t at, uint16_t v) { put8(at, v & 0xff); put8(at + 1, v >> 8); }
  void put32(uint32_t at, uint32_t v) { put16(at, v & 0xffff); put16(at + 2, v >> 16); }
  void put(uint32_t at, const std::vector<uint8_t>& bytes) { for (size_t i = 0; i < bytes.size(); ++i) put8(at + i, bytes[i]); }

  // Reserves `bytes` at the next free place (16-byte aligned, from 0x200) and returns its offset.
  uint32_t reserve(uint32_t bytes) {
    const uint32_t at = cursor_;
    cursor_ = (cursor_ + bytes + 15) & ~15u;
    return at;
  }
  // A table of `bytes` bytes (zeroed) whose absolute pointer is the word at header + `p`.
  uint32_t table(uint8_t p, uint32_t bytes) {
    const uint32_t at = reserve(bytes);
    put16(kHeader + p, at);
    return at;
  }

  ::ConstByteView view() const { return ::ConstByteView(image.data(), image.size()); }
  hardware::amd_radeon::AmdRadeonCombios rom(const hardware::amd_radeon::AmdRadeonChip& chip) const {
    return hardware::amd_radeon::AmdRadeonCombios(view(), kHeader, chip);
  }

  std::vector<uint8_t> image;

 private:
  uint32_t cursor_ = 0x200;
};

// The 64 PLL registers behind CLOCK_CNTL_INDEX (0x08, bits 5:0 register, bit 7 write enable) and CLOCK_CNTL_DATA (0x0c). Every PLL
// write is recorded in order.
class FakeAmdRadeonPll {
 public:
  explicit FakeAmdRadeonPll(RegisterModel& mmio) : mmio_(mmio) {
    mmio.define(0x000c)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          const uint32_t reg = static_cast<uint32_t>(mmio_.peek(0x0008)) & 0x3f;
          auto script = scripts.find(reg);
          if (script != scripts.end() && !script->second.empty()) {
            const uint32_t v = script->second.front();
            script->second.erase(script->second.begin());
            return v;
          }
          ++reads[reg];
          return regs[reg];
        })
        .on_write([this](uint64_t value) {
          std::lock_guard<std::mutex> guard(mutex_);
          const uint32_t index = static_cast<uint32_t>(mmio_.peek(0x0008));
          if ((index & 0x80) == 0) {
            ++violations;   // data written without the write-enable bit
            return;
          }
          regs[index & 0x3f] = static_cast<uint32_t>(value) & ~done_at_once[index & 0x3f];
          writes.push_back({index & 0x3f, static_cast<uint32_t>(value)});
        });
  }
  struct Write {
    uint32_t reg, value;
    bool operator==(const Write& o) const { return reg == o.reg && value == o.value; }
  };
  uint32_t regs[64] = {};
  uint32_t done_at_once[64] = {};   // bits the PLL clears as soon as they are written (an atomic update that completes at once)
  std::map<uint32_t, std::vector<uint32_t>> scripts;   // values a register's next reads return, before regs[]
  std::map<uint32_t, uint32_t> reads;
  std::vector<Write> writes;
  uint32_t violations = 0;

 private:
  RegisterModel& mmio_;
  std::mutex mutex_;
};

// Video memory reached through MM_INDEX with bit 31 set. `megabytes` of memory: an address beyond it wraps, so writing the pattern at
// the top of a larger assumed size overwrites a lower MiB and the probe's read-back of that lower MiB then fails.
class FakeAmdRadeonVram {
 public:
  FakeAmdRadeonVram(RegisterModel& mmio, uint32_t megabytes) : mmio_(mmio), bytes_(uint64_t{megabytes} << 20) {
    mmio.define(0x0004)
        .on_read([this](uint64_t value) -> uint64_t {
          const uint32_t index = static_cast<uint32_t>(mmio_.peek(0x0000));
          if ((index & 0x80000000u) == 0) return value;
          std::lock_guard<std::mutex> guard(mutex_);
          const auto found = memory.find(address(index));
          return found == memory.end() ? 0 : found->second;
        })
        .on_write([this](uint64_t value) {
          const uint32_t index = static_cast<uint32_t>(mmio_.peek(0x0000));
          if ((index & 0x80000000u) == 0) return;
          std::lock_guard<std::mutex> guard(mutex_);
          memory[address(index)] = static_cast<uint32_t>(value);
          ++writes;
        });
  }
  std::map<uint64_t, uint32_t> memory;
  uint32_t writes = 0;

 private:
  uint64_t address(uint32_t index) const { return bytes_ == 0 ? 0 : (index & 0x7fffffffu) % bytes_; }
  RegisterModel& mmio_;
  uint64_t bytes_;
  std::mutex mutex_;
};

class FakeAmdRadeonCombiosI2c final : public hardware::amd_radeon::IAmdRadeonCombiosI2c {
 public:
  struct Write {
    uint8_t bus_id, slave, reg, value;
    bool operator==(const Write& o) const { return bus_id == o.bus_id && slave == o.slave && reg == o.reg && value == o.value; }
  };
  bool write_register(const hardware::amd_radeon::CombiosI2cBus& bus, uint8_t slave, uint8_t reg, uint8_t value) override {
    if (fail_after >= 0 && static_cast<int>(writes.size()) >= fail_after) return false;
    writes.push_back({bus.id, slave, reg, value});
    return true;
  }
  std::vector<Write> writes;
  int fail_after = -1;   // the write with this index (0-based) and every later one fail
};

}  // namespace drivertest
