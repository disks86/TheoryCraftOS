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

// A PCI bus with one Turing-or-later function, modelled from the PCI and PCI Express specifications and docs/Hardware/Nvidia/
// TuringAndLater.md 4.1 (written for the NvTuring tests; it does not read the unit's PCI code).
//
// Assumptions of this model:
//   - BARs: a memory BAR keeps the address bits above its size and its type bits; writing all-ones and reading back gives the size mask
//     (the PCI sizing rule). A 64-bit BAR's upper register keeps the bits above its size's upper half. BAR 0 is 32-bit, BAR1 and BAR2 of
//     4.1 are 64-bit prefetchable at indices 1 and 3 unless a test lays them out otherwise.
//   - The command register keeps bits 0 to 2 and 10; the status register (bits 31:16 of dword 4) reads 0x0010 (capability list) and is
//     write-one-to-clear for bits 15:8 of the half (none are set here, so a write of ones to it is recorded as a violation).
//   - Capabilities: power management at 0x40, MSI (64-bit, no masking) at 0x50, PCI Express at 0x70 (Device Capabilities bit 28 FLR
//     when `flr_capable`); the Resizable BAR extended capability at 0x100 when `rebar_entries` > 0.
//   - Device Status bit 5 (Transactions Pending) reads `transactions_pending` (write-one-to-clear bits of the half are not modelled
//     beyond the violation check).
//   - A function level reset (Device Control bit 15 written as 1) clears the BARs, the command register and MSI; the function then reads
//     all-ones until `flr_ready_us` has passed on the test clock, and `on_flr` is called (the board resets its BAR0 model there).
//   - Configuration accesses are dword-wide and aligned (the IPciBus contract); anything else is a violation.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace nvturingtest {

using hardware::PciAddress;
using hardware::PciDeviceInfo;

struct FakeBar {
  uint64_t base = 0;
  uint64_t bytes = 0;      // 0: not implemented
  bool wide = false;
  bool prefetchable = false;
  bool io = false;
};

class FakeNvTuringPci final : public hardware::IPciBus {
 public:
  static constexpr uint16_t kPm = 0x40, kMsi = 0x50, kExpress = 0x70, kRebar = 0x100;

  explicit FakeNvTuringPci(drivertest::FakeDriverTime* time = nullptr) : time_(time) {
    info_.address = PciAddress{3, 0, 0};
    info_.vendor_id = 0x10de;
    info_.device_id = 0x2204;
    info_.class_code = 0x03;
    info_.subclass = 0x00;
    info_.prog_if = 0x00;
    bars_[0] = {0xf0000000u, 0x1000000, false, false, false};
    bars_[1] = {0x4000000000ull, 0x10000000, true, true, false};   // 256 MiB at index 1 (takes 1 and 2)
    bars_[3] = {0x4010000000ull, 0x2000000, true, true, false};    // 32 MiB at index 3 (takes 3 and 4)
    reload_bars();
  }

  // ---- configuration of the model (before the driver runs) ----
  PciDeviceInfo info_{};
  FakeBar bars_[6];
  bool flr_capable = true;
  bool transactions_pending = false;
  uint64_t flr_ready_us = 50'000;    // how long after the FLR the function reads all-ones
  bool flr_never_ready = false;
  bool dead = false;
  bool command_sticks_off = false;   // the memory decode bit cannot be set
  uint32_t rebar_entries = 0;        // Resizable BAR entries (BAR1, then BAR2)
  uint32_t rebar_supported[2] = {0x3ff0u, 0x3ff0u};   // capability dwords (bits 31:4: sizes 1 MiB << n)
  uint8_t rebar_index[2] = {1, 3};
  int32_t rebar_current_override[2] = {-1, -1};       // a size code that disagrees with the BAR
  bool no_express = false;
  std::function<void()> on_flr;

  // Puts the BAR registers to the configured bases (also after a test changed bars_).
  void reload_bars() {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint32_t i = 0; i < 6; ++i) bar_reg_[i] = 0;
    for (uint32_t i = 0; i < 6; ++i) {
      const FakeBar& b = bars_[i];
      if (b.bytes == 0) continue;
      bar_reg_[i] = static_cast<uint32_t>(b.base) | (b.io ? 1u : 0u) | (b.wide ? 4u : 0u) | (b.prefetchable ? 8u : 0u);
      if (b.wide && i < 5) bar_reg_[i + 1] = static_cast<uint32_t>(b.base >> 32);
    }
  }

  // ---- what the driver did ----
  struct Access {
    uint16_t offset;
    uint32_t value;
    bool write;
  };
  std::vector<Access> accesses() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return accesses_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  uint32_t flr_count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return flrs_;
  }
  uint16_t command() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return command_;
  }
  bool msi_enabled() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return (msi_control_ & 1) != 0;
  }
  uint32_t msi_data() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return msi_data_;
  }
  uint64_t bar_register(uint32_t index) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return bar_reg_[index];
  }
  // The command register's memory bit was off at every all-ones write to a BAR (the sizing rule).
  bool sized_with_decoding_off() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return !sized_while_decoding_;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    accesses_.clear();
  }

  // ---- IPciBus ----
  const char* name() const override { return "fake-nvturing-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info_;
    return true;
  }

  uint32_t read32(PciAddress address, uint16_t offset) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!same(address) || (offset & 3) != 0 || offset >= 4096) {
      violations_.push_back("read32 misaligned or outside " + std::to_string(offset));
      return 0xffffffffu;
    }
    const uint32_t value = read_locked(offset);
    accesses_.push_back({offset, value, false});
    return value;
  }

  void write32(PciAddress address, uint16_t offset, uint32_t value) const override {
    bool reset = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!same(address) || (offset & 3) != 0 || offset >= 4096) {
        violations_.push_back("write32 misaligned or outside " + std::to_string(offset));
        return;
      }
      accesses_.push_back({offset, value, true});
      if (dead || !ready_locked()) return;
      reset = write_locked(offset, value);
    }
    if (reset && on_flr) on_flr();   // (outside the lock: the board touches its own models)
  }

  uint64_t memory_bar(PciAddress address, uint8_t index) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!same(address) || index > 5 || (bar_reg_[index] & 1)) return 0;
    uint64_t base = bar_reg_[index] & ~0xfull;
    if ((bar_reg_[index] & 6) == 4 && index < 5) base |= uint64_t{bar_reg_[index + 1]} << 32;
    return base;
  }

  uint16_t find_capability(PciAddress address, uint8_t id) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!same(address) || dead) return 0;
    if (id == 0x01) return kPm;
    if (id == 0x05) return kMsi;
    if (id == 0x10 && !no_express) return kExpress;
    return 0;
  }

 private:
  bool same(PciAddress a) const { return a.bus == info_.address.bus && a.device == info_.address.device && a.function == info_.address.function; }
  bool ready_locked() const {
    if (!in_flr_) return true;
    if (flr_never_ready || !time_ || time_->now_us() < flr_done_us_) return false;
    in_flr_ = false;
    return true;
  }
  uint32_t read_locked(uint16_t offset) const {
    if (dead || !ready_locked()) return 0xffffffffu;
    switch (offset) {
      case 0x00: return uint32_t{info_.vendor_id} | (uint32_t{info_.device_id} << 16);
      case 0x04: return command_ | (0x0010u << 16);
      case 0x08: return (uint32_t{info_.class_code} << 24) | (uint32_t{info_.subclass} << 16) | (uint32_t{info_.prog_if} << 8) | 0xa1;
      case 0x2c: return 0x12345678u;
      case 0x34: return kPm;
      case kPm: return 0x0001u | (uint32_t{kMsi} << 8) | (0x0003u << 16);
      case kPm + 4: return pmcsr_;
      case kMsi: return 0x05u | ((no_express ? 0u : uint32_t{kExpress}) << 8) | (uint32_t{msi_control_} << 16);
      case kMsi + 4: return msi_address_lo_;
      case kMsi + 8: return msi_address_hi_;
      case kMsi + 12: return msi_data_;
      case kExpress: return 0x10u | (0x0002u << 16);
      case kExpress + 4: return flr_capable ? (1u << 28) : 0;
      case kExpress + 8: return devctl_ | (uint32_t{transactions_pending ? 0x20u : 0u} << 16);
      default: break;
    }
    if (offset >= 0x10 && offset < 0x28) return bar_reg_[(offset - 0x10) / 4];
    if (offset >= kRebar && rebar_entries > 0) {
      const uint32_t at = offset - kRebar;
      if (at == 0) return 0x0015u | (1u << 16);   // the only extended capability: next 0
      if (at >= 4 && at < 4 + 8 * rebar_entries) {
        const uint32_t entry = (at - 4) / 8;
        if (((at - 4) % 8) == 0) return rebar_supported[entry];
        const uint32_t bar = rebar_index[entry];
        uint32_t code = 0;
        uint64_t bytes = bars_[bar].bytes >> 20;
        while (bytes > 1) {
          bytes >>= 1;
          ++code;
        }
        if (rebar_current_override[entry] >= 0) code = static_cast<uint32_t>(rebar_current_override[entry]);
        return bar | (entry == 0 ? (rebar_entries << 5) : 0) | (code << 8);
      }
      return 0;
    }
    return 0;
  }
  // True when the write started a function level reset.
  bool write_locked(uint16_t offset, uint32_t value) const {
    if (offset == 0x04) {
      uint16_t wanted = static_cast<uint16_t>(value & 0x0407);
      if (command_sticks_off) wanted &= static_cast<uint16_t>(~0x2u);
      command_ = wanted;
      if ((value >> 16) != 0) violations_.push_back("command write sets write-one-to-clear status bits");
      return false;
    }
    if (offset >= 0x10 && offset < 0x28) {
      const uint32_t i = (offset - 0x10) / 4;
      // The upper half of a 64-bit BAR belongs to the BAR below it.
      if (i > 0 && bars_[i].bytes == 0 && bars_[i - 1].wide && bars_[i - 1].bytes != 0) {
        const uint64_t mask = ~(bars_[i - 1].bytes - 1);
        bar_reg_[i] = value & static_cast<uint32_t>(mask >> 32);
        return false;
      }
      const FakeBar& b = bars_[i];
      if (b.bytes == 0) return false;   // not implemented: reads 0
      if (value == 0xffffffffu && (command_ & 0x2) != 0) sized_while_decoding_ = true;
      const uint32_t type = (b.io ? 1u : 0u) | (b.wide ? 4u : 0u) | (b.prefetchable ? 8u : 0u);
      const uint64_t mask = ~(b.bytes - 1);
      bar_reg_[i] = (value & static_cast<uint32_t>(mask) & ~0xfu) | type;
      return false;
    }
    if (offset == kPm + 4) {
      pmcsr_ = value & 0x3;
      return false;
    }
    if (offset == kMsi) {
      msi_control_ = static_cast<uint16_t>((value >> 16) & 0x0071) | 0x0080;   // 64-bit capable, enable and vectors given writable
      return false;
    }
    if (offset == kMsi + 4) { msi_address_lo_ = value; return false; }
    if (offset == kMsi + 8) { msi_address_hi_ = value; return false; }
    if (offset == kMsi + 12) { msi_data_ = value; return false; }
    if (offset == kExpress + 8) {
      if ((value >> 16) & 0x20) violations_.push_back("device control write clears Transactions Pending");
      devctl_ = static_cast<uint16_t>(value & 0x7fff);
      if ((value & 0x8000) && flr_capable) {
        ++flrs_;
        for (uint32_t& r : bar_reg_) r = 0;
        command_ = 0;
        msi_control_ = 0x0080;
        devctl_ = 0;
        in_flr_ = true;
        flr_done_us_ = (time_ ? time_->now_us() : 0) + flr_ready_us;
        return true;
      }
      return false;
    }
    return false;
  }

  drivertest::FakeDriverTime* time_;
  mutable std::mutex mutex_;
  mutable uint32_t bar_reg_[6] = {};
  mutable uint16_t command_ = 0;
  mutable uint32_t pmcsr_ = 0;
  mutable uint16_t msi_control_ = 0x0080;
  mutable uint32_t msi_address_lo_ = 0, msi_address_hi_ = 0, msi_data_ = 0;
  mutable uint16_t devctl_ = 0;
  mutable bool in_flr_ = false;
  mutable uint64_t flr_done_us_ = 0;
  mutable uint32_t flrs_ = 0;
  mutable bool sized_while_decoding_ = false;
  mutable std::vector<Access> accesses_;
  mutable std::vector<std::string> violations_;
};

}  // namespace nvturingtest
