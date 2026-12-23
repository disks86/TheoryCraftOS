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

// Host tests only: a model of the Tegra DPAUX block and the sink on its AUX channel (docs/Hardware/Nvidia/Tegra.md 12.12, Tegra.DisplayRegisters.md
// "dpaux"), with literal word offsets.
//
// What it does:
// - Words read what was last written; DPAUX_INTR_AUX (0x005) is write-1-to-clear; DPAUX_DP_AUXSTAT (0x031) bits 11:8 are cleared by a write of 0xf00.
// - Setting AUXCTL.TRANSACTREQ (0x02d bit 16) runs the transaction the registers describe: command (bits 15:12), ADDRESS_ONLY (bit 8), CMDLEN
//   (bits 7:0), AUXADDR (0x029), AUXDATA_WRITE (0x009 + 4x). The sink has 1 MiB of DPCD (native) and a 256-byte EDID at I2C address 0x50. The reply goes
//   to AUXSTAT (type in 19:16, byte count in 7:0, HPD in bit 28) and read data to AUXDATA_READ (0x019 + 4x); TRANSACTREQ clears and AUX_DONE (bit 3) is
//   raised in INTR_AUX, then `on_done` runs (a test attaches the interrupt line there). Script: `defers` DEFER replies first, then `nacks` NACKs,
//   `error_bits` ORed into AUXSTAT once, `short_reads` reads that return one byte fewer, `silent` (no AUX_DONE at all).
// - Every transaction is kept in `transactions`. Any access while unpowered (`clock_on`, `out_of_reset`) is a violation.
//
// Assumptions (from the same agent as the driver): one transaction completes before the driver reads AUXSTAT; MOT keeps no I2C state.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraDpaux final : public hardware::driver::IRegisterSpace {
 public:
  struct Transaction {
    uint32_t command, address, length;
    bool address_only;
  };

  explicit FakeNvTegraDpaux(EventLog* log) : dpcd(1u << 20, 0), log_(log) {
    for (uint32_t i = 0; i < 256; ++i) edid[i] = static_cast<uint8_t>(i * 7 + 1);
  }

  bool clock_on = false, out_of_reset = false;
  bool hpd = true;
  uint32_t defers = 0, nacks = 0, short_reads = 0, error_bits = 0;
  bool silent = false;
  std::vector<uint8_t> dpcd;
  uint8_t edid[256];
  uint32_t edid_offset = 0;
  std::vector<Transaction> transactions;
  std::vector<std::string> violations;
  std::function<void()> on_done;

  uint64_t length() const override { return 0x200; }

  uint64_t read(uint64_t offset, uint8_t) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    check(word);
    if (word == 0x031) return (get(word) & ~(1u << 28)) | (hpd ? 1u << 28 : 0);
    return get(word);
  }
  void write(uint64_t offset, uint8_t, uint64_t value64) override {
    std::function<void()> after;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      const uint32_t word = static_cast<uint32_t>(offset / 4);
      const uint32_t value = static_cast<uint32_t>(value64);
      check(word);
      char text[48];
      snprintf(text, sizeof(text), "x 0x%x 0x%x", word, value);
      if (log_) log_->add(text);
      if (word == 0x005) {
        regs_[word] = get(word) & ~value;
        return;
      }
      if (word == 0x031) {
        if (value == 0xF00) regs_[word] = get(word) & ~0xF00u;
        return;
      }
      regs_[word] = value;
      if (word == 0x02d && (value & (1u << 16))) {
        run(value);
        if (!silent) after = on_done;
      }
    }
    if (after) after();
  }

  uint32_t reg(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(word);
  }
  void raise(uint32_t bits) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[0x005] = get(0x005) | bits;
  }
  void set_power(bool clock, bool reset_released) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    clock_on = clock;
    out_of_reset = reset_released;
  }

 private:
  uint32_t get(uint32_t word) const {
    const auto found = regs_.find(word);
    return found == regs_.end() ? 0 : found->second;
  }
  void check(uint32_t word) {
    if (!clock_on || !out_of_reset) violations.push_back("access while unpowered at word " + std::to_string(word));
  }
  void run(uint32_t ctl) {
    const uint32_t command = (ctl >> 12) & 0xF;
    const bool address_only = (ctl & 0x100) != 0;
    const uint32_t length = address_only ? 0 : (ctl & 0xFF) + 1;
    const uint32_t address = get(0x029);
    transactions.push_back({command, address, length, address_only});
    regs_[0x02d] = ctl & ~(1u << 16);
    if (silent) return;
    uint32_t status = 0;
    uint8_t data[16] = {};
    uint32_t count = 0;
    const bool native = command == 0x8 || command == 0x9;
    if (length > 16) violations.push_back("CMDLEN above 15");
    if (defers > 0) {
      --defers;
      status = (native ? 2u : 8u) << 16;
    } else if (nacks > 0) {
      --nacks;
      status = (native ? 1u : 4u) << 16;
    } else {
      const bool is_read = command == 0x9 || command == 0x1 || command == 0x5;
      if (native && address + length > dpcd.size()) {
        status = 1u << 16;
      } else if (!native && address != 0x50) {
        status = 4u << 16;   // no I2C device there
      } else if (is_read) {
        for (uint32_t i = 0; i < length && i < 16; ++i) data[i] = native ? dpcd[address + i] : edid[(edid_offset + i) & 0xFF];
        if (!native) edid_offset += length;
        count = length;
        if (short_reads > 0 && count > 0) {
          --short_reads;
          --count;
        }
        for (uint32_t w = 0; w < 4; ++w)
          regs_[0x019 + 4 * w] = uint32_t{data[4 * w]} | uint32_t{data[4 * w + 1]} << 8 | uint32_t{data[4 * w + 2]} << 16 | uint32_t{data[4 * w + 3]} << 24;
      } else if (length > 0) {
        for (uint32_t i = 0; i < length && i < 16; ++i) {
          const uint8_t byte = static_cast<uint8_t>(get(0x009 + 4 * (i / 4)) >> (8 * (i % 4)));
          if (native) dpcd[address + i] = byte;
          else if (i == 0) edid_offset = byte;   // an I2C write of the EDID offset
        }
      }
    }
    status |= count;
    status |= error_bits;
    error_bits = 0;
    regs_[0x031] = status;
    regs_[0x005] = get(0x005) | 0x8;
  }

  EventLog* log_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
};

}  // namespace drivertest
