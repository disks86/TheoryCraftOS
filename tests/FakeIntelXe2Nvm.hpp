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

// A model of the on-card SPI flash window of Battlemage and Crescent Island (docs/Hardware/Intel/Xe2Xe3.md 15.8), written from the
// document, as the BAR 0 register space of the IntelXe2Nvm host test.
//
// Assumptions (readings of the document, not measurements):
//  1. The trigger register (window + 0x00) reads or writes 4 or 8 bytes at the address register's byte address inside the region the
//     region register selects. A 4-byte access must be 4-byte aligned; an 8-byte access that is not 8-byte aligned and crosses a 1 KiB
//     boundary fails (15.8 step 4). Any 8-byte access that is not 8-byte aligned is also counted (the driver must never make one).
//  2. A failed access sets the access-error register (window + 0x70) to 1 and the address-error register to the address; the access
//     error is write-1-to-clear in bits 2:0. Failures: an absent region, an access past the region's end, a misaligned access, a write
//     to a region without write permission while the override is off.
//  3. A write stores the value (program semantics of NOR flash, which can only clear bits, are not modelled).
//  4. The valid-signature register (window + 0x10) reads the dword at offset 0x10 of region 0 while region 0 is selected, else 0.
//  5. The erase register (window + 0x48) erases (fills with 0xFF) the 4 KiB block at the address register when its size field is 0x10
//     and the address is 4 KiB aligned (otherwise an access error). With non-posted erase the debug register (0x101018) bit 23 reads
//     set after `erase_busy_reads` reads (never with kNever); it is write-1-to-clear.
//  6. GU_CNTL_PROTECTED (0x10100C) and Battlemage HECI2 FWSTS2 (0x374C48) are plain values the test sets.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeIntelXe2Nvm final : public hardware::driver::IRegisterSpace {
 public:
  static constexpr uint64_t kWindow = 0x102040, kDebug = 0x101018, kProtected = 0x10100C, kFwsts2 = 0x374C48;
  static constexpr uint32_t kNever = 0xFFFFFFFFu;

  struct Region {
    uint32_t base_block = 0, limit_block = 0;   // the region-table fields (4 KiB units)
  };

  // A flash of `bytes` (0xFF), a descriptor in region 0 with the signature, FLMAP1 pointing the master section at 0x100, the access map
  // there, and the region table at 0x40.
  explicit FakeIntelXe2Nvm(uint32_t bytes = 64 * 1024) : flash_(bytes, 0xFF) {}

  void set_layout(const std::vector<std::pair<uint32_t, Region>>& regions, uint32_t access_map) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint32_t n = 0; n < 16; ++n) put32_locked(0x40 + 4 * n, 0);
    for (const auto& [n, r] : regions) {
      regions_[n] = r;
      put32_locked(0x40 + 4 * n, r.base_block | (r.limit_block << 16));
    }
    put32_locked(0x10, 0x0FF0A55A);
    put32_locked(0x18, 0x10);   // FLMAP1: master section at 0x10 * 16
    put32_locked(0x100 + 0x0C, access_map);
    access_map_ = access_map;
  }

  uint8_t& byte(uint32_t address) { return flash_[address]; }
  std::vector<uint8_t>& flash() { return flash_; }
  uint32_t get32(uint32_t address) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return get32_locked(address);
  }
  void put32(uint32_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    put32_locked(address, value);
  }

  // Behaviour switches.
  bool override_on = false;          // the hardware's write-protection override (jumper or FDO)
  bool non_posted = false;
  uint32_t erase_busy_reads = 2;
  uint32_t fail_access_number = 0;   // make the n-th trigger access (1-based) fail; 0: never
  bool dead = false;
  uint32_t protected_value = 0, fwsts2_value = 0;

  struct Stats {
    uint32_t reads32 = 0, reads64 = 0, writes32 = 0, writes64 = 0, erases = 0, unaligned64 = 0, errors = 0;
  };
  Stats stats() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return stats_;
  }
  uint32_t access_error() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return access_error_;
  }
  uint32_t debug() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return debug_;
  }
  std::vector<uint32_t> debug_writes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return debug_writes_;
  }

  // --- IRegisterSpace
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (dead) return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;
    if (offset == kWindow) return trigger_read_locked(bytes);
    if (offset == kWindow + 0x10) return select_ == 0 ? get32_locked(0x10) : 0;
    if (offset == kWindow + 0x40) return address_;
    if (offset == kWindow + 0x44) return select_;
    if (offset == kWindow + 0x70) return access_error_;
    if (offset == kWindow + 0x74) return address_error_;
    if (offset == kProtected) return protected_value;
    if (offset == kFwsts2) return fwsts2_value;
    if (offset == kDebug) {
      if (erase_pending_ && erase_left_ != kNever) {
        if (erase_left_ > 0) {
          --erase_left_;
        } else {
          erase_pending_ = false;
          debug_ |= 1u << 23;
        }
      }
      return debug_;
    }
    const auto found = other_.find(offset);
    return found == other_.end() ? 0 : found->second;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (dead) return;
    if (offset == kWindow) return trigger_write_locked(bytes, value);
    if (offset == kWindow + 0x40) {
      address_ = static_cast<uint32_t>(value);
      return;
    }
    if (offset == kWindow + 0x44) {
      select_ = static_cast<uint32_t>(value);
      return;
    }
    if (offset == kWindow + 0x48) return erase_locked(static_cast<uint32_t>(value));
    if (offset == kWindow + 0x70) {
      access_error_ &= ~(static_cast<uint32_t>(value) & 7u);
      return;
    }
    if (offset == kDebug) {
      debug_writes_.push_back(static_cast<uint32_t>(value));
      debug_ &= ~static_cast<uint32_t>(value);
      return;
    }
    other_[offset] = value;
  }
  uint64_t length() const override { return 16u << 20; }

 private:
  uint32_t get32_locked(uint32_t a) const {
    return uint32_t{flash_[a]} | uint32_t{flash_[a + 1]} << 8 | uint32_t{flash_[a + 2]} << 16 | uint32_t{flash_[a + 3]} << 24;
  }
  void put32_locked(uint32_t a, uint32_t v) {
    for (int i = 0; i < 4; ++i) flash_[a + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  bool region_of_locked(uint32_t* base, uint32_t* size) const {
    const auto found = regions_.find(select_);
    if (found == regions_.end() || found->second.base_block >= found->second.limit_block) return false;
    *base = found->second.base_block << 12;
    *size = ((found->second.limit_block << 12) | 0xFFF) - *base + 1;
    return true;
  }
  void fail_locked() {
    access_error_ = 1;
    address_error_ = address_;
    ++stats_.errors;
  }
  // The flash address of an access, or false (and the error set).
  bool check_locked(uint8_t bytes, bool write, uint32_t* physical) {
    ++accesses_;
    if (fail_access_number != 0 && accesses_ == fail_access_number) {
      fail_locked();
      return false;
    }
    uint32_t base = 0, size = 0;
    if (!region_of_locked(&base, &size) || uint64_t{address_} + bytes > size) {
      fail_locked();
      return false;
    }
    if (bytes == 8 && (address_ & 7u) != 0) {
      ++stats_.unaligned64;
      if ((address_ & ~1023u) != ((address_ + 7) & ~1023u)) {
        fail_locked();
        return false;
      }
    }
    if (bytes == 4 && (address_ & 3u) != 0) {
      fail_locked();
      return false;
    }
    if (write && !override_on && !writable_locked(select_)) {
      fail_locked();
      return false;
    }
    *physical = base + address_;
    return true;
  }
  bool writable_locked(uint32_t n) const { return ((access_map_ >> (n < 12 ? 20 + n : 4 + (n - 12))) & 1u) != 0; }
  uint64_t trigger_read_locked(uint8_t bytes) {
    uint32_t at = 0;
    if (bytes == 8) ++stats_.reads64; else ++stats_.reads32;
    if (!check_locked(bytes, false, &at)) return 0;
    uint64_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{flash_[at + i]} << (8 * i);
    return v;
  }
  void trigger_write_locked(uint8_t bytes, uint64_t value) {
    uint32_t at = 0;
    if (bytes == 8) ++stats_.writes64; else ++stats_.writes32;
    if (!check_locked(bytes, true, &at)) return;
    for (uint32_t i = 0; i < bytes; ++i) flash_[at + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  void erase_locked(uint32_t value) {
    ++stats_.erases;
    const uint32_t region = value >> 24;
    const uint32_t saved = select_;
    select_ = region;
    uint32_t base = 0, size = 0;
    const bool ok = (value & 0xFFFFu) == 0x10 && (address_ & 0xFFFu) == 0 && region_of_locked(&base, &size) && address_ < size &&
                    (override_on || writable_locked(region));
    select_ = saved;
    if (!ok) {
      fail_locked();
      return;
    }
    for (uint32_t i = 0; i < 4096; ++i) flash_[base + address_ + i] = 0xFF;
    if (non_posted) {
      erase_pending_ = true;
      erase_left_ = erase_busy_reads;
    }
  }

  mutable std::mutex mutex_;
  std::vector<uint8_t> flash_;
  std::map<uint32_t, Region> regions_;
  std::map<uint64_t, uint64_t> other_;
  uint32_t access_map_ = 0;
  uint32_t address_ = 0, select_ = 0, access_error_ = 0, address_error_ = 0, debug_ = 0;
  uint32_t accesses_ = 0;
  bool erase_pending_ = false;
  uint32_t erase_left_ = 0;
  Stats stats_;
  std::vector<uint32_t> debug_writes_;
};

}  // namespace drivertest
