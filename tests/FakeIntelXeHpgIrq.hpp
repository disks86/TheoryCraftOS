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

// Host tests only: a model of the interrupt tree of an Xe-HPG / Xe-LPG device (docs/Hardware/Intel/XeHPG.md section 14), on the BAR 0
// register model of FakeIntelXeHpgGt.hpp. Written from the document's register table and handler description, not from the driver.
//
// What it models:
//  - GT_INTR_DW0/1 (0x190018/c): one bit per source, set by raise_engine(), write one to clear;
//  - IIR_REG_SELECTOR(b) (0x190070/4): a write of one bit latches that source's identity into INTR_IDENTITY_REG(b) (0x190060/4) with bit
//    31 (valid) set, after `identity_delay_reads` reads that still see it invalid; the identity register is write one to clear;
//  - GFX_MSTR_IRQ (0x190010): bits 0 / 1 follow GT_INTR_DW0 / 1 (level); bits 16 (display), 26 to 28 (hardware errors), 29 (GU_MISC) are
//    latched by the raise_* calls and cleared by writing one;
//  - DG1_MSTR_TILE_INTR (0x190008): bit 31 the stored enable; bit 0 (tile 0) reads 1 while GFX_MSTR_IRQ has any source bit;
//  - DEV_ERR_STAT of each severity (0x10017c, 0x100178, 0x100174) and GU_MISC IIR (0x444f8): write one to clear;
//  - the enables and masks: plain storage (the tests read what the driver left there).
// `line_asserted()` is what the PCI interrupt line would do: the tile master enabled and a tile bit pending.
//
// Assumptions of this model:
//  - the tile bit is a level of GFX_MSTR_IRQ (14.2 writes it back "to clear": with a level a clear has no effect, and the order of the
//    writes is what the tests check);
//  - an identity whose source bit was raised several times before the selector write holds the OR of the event bits.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "RegisterModel.hpp"

namespace xehpgtest {

class FakeXeHpgIrq {
 public:
  static constexpr uint32_t kTile = 0x190008, kMaster = 0x190010;
  static constexpr uint32_t kDw[2] = {0x190018, 0x19001c};
  static constexpr uint32_t kIdentity[2] = {0x190060, 0x190064};
  static constexpr uint32_t kSelector[2] = {0x190070, 0x190074};
  static constexpr uint32_t kDevErr[3] = {0x10017c, 0x100178, 0x100174};
  static constexpr uint32_t kGuMiscIir = 0x444f8;

  explicit FakeXeHpgIrq(drivertest::RegisterModel& regs) : regs_(regs) {
    for (uint32_t b = 0; b < 2; ++b) {
      regs_.define(kDw[b]).write_one_to_clear();
      regs_.define(kIdentity[b]).write_one_to_clear().on_read([this, b](uint64_t value) -> uint64_t {
        std::lock_guard<std::mutex> guard(mutex_);
        if (delay_left_[b] > 0) {
          --delay_left_[b];
          return 0;
        }
        if (latched_[b]) {
          latched_[b] = false;
          return value | pending_identity_[b];
        }
        return value;
      });
      regs_.define(kSelector[b]).on_write([this, b](uint64_t v) {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(v | (uint64_t{1} << 63)));
        std::lock_guard<std::mutex> guard(mutex_);
        ++selector_writes_;
        if (__builtin_popcountll(v) != 1) {
          ++bad_selector_writes_;
          return;
        }
        auto found = identities_[b].find(bit);
        if (found == identities_[b].end() || never_valid) return;
        pending_identity_[b] = found->second | (1u << 31);
        identities_[b].erase(found);
        latched_[b] = true;
        delay_left_[b] = identity_delay_reads;
      });
    }
    regs_.define(kMaster).on_read([this](uint64_t) -> uint64_t { return master_all_ones ? 0xFFFFFFFFu : master_value(); }).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      latched_master_ &= ~static_cast<uint32_t>(v);
      ++master_writes_;
    });
    regs_.define(kTile).on_read([this](uint64_t stored) -> uint64_t {
      return (stored & (1u << 31)) | (master_value() & ~(1u << 31) ? 1u : 0u);
    }).on_write([this](uint64_t v) { regs_.poke(kTile, v & (1u << 31)); });
    for (uint32_t s = 0; s < 3; ++s) regs_.define(kDevErr[s]).write_one_to_clear();
    regs_.define(kGuMiscIir).write_one_to_clear();
  }

  // An engine (or class 4) source: bank b, GT_INTR_DW bit, identity class and instance, the 16 event bits.
  void raise_engine(uint32_t bank, uint32_t bit, uint32_t engine_class, uint32_t instance, uint16_t events) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      identities_[bank][bit] |= (instance << 20) | (engine_class << 16) | events;
    }
    regs_.poke_bits(kDw[bank], 1u << bit);
  }
  void raise_error(uint32_t severity, uint32_t sources) {
    regs_.poke_bits(kDevErr[severity], sources);
    std::lock_guard<std::mutex> guard(mutex_);
    latched_master_ |= 1u << (26 + severity);
  }
  // A hardware error bit with a blank source register.
  void raise_blank_error(uint32_t severity) {
    std::lock_guard<std::mutex> guard(mutex_);
    latched_master_ |= 1u << (26 + severity);
  }
  void raise_gu_misc(uint32_t bits) {
    regs_.poke_bits(kGuMiscIir, bits);
    std::lock_guard<std::mutex> guard(mutex_);
    latched_master_ |= 1u << 29;
  }
  void raise_display() {
    std::lock_guard<std::mutex> guard(mutex_);
    latched_master_ |= 1u << 16;
  }

  bool line_asserted() {
    return (regs_.peek(kTile) & (1u << 31)) != 0 && (master_value() & ~(1u << 31)) != 0;
  }
  bool master_enabled() const { return (regs_.peek(kTile) & (1u << 31)) != 0; }
  uint32_t pending_identities() {
    std::lock_guard<std::mutex> guard(mutex_);
    return static_cast<uint32_t>(identities_[0].size() + identities_[1].size());
  }
  uint32_t bad_selector_writes() {
    std::lock_guard<std::mutex> guard(mutex_);
    return bad_selector_writes_;
  }

  // --- failure switches
  uint32_t identity_delay_reads = 0;   // reads of a latched identity that still see it invalid
  bool never_valid = false;            // the identity never becomes valid
  bool master_all_ones = false;        // GFX_MSTR_IRQ reads all-ones (PCIe downstream-port containment) while the rest answers

 private:
  uint32_t master_value() {
    uint32_t value = 0;
    value |= regs_.peek(kDw[0]) ? 1u : 0u;
    value |= regs_.peek(kDw[1]) ? 2u : 0u;
    std::lock_guard<std::mutex> guard(mutex_);
    return value | latched_master_;
  }

  drivertest::RegisterModel& regs_;
  std::mutex mutex_;
  std::map<uint32_t, uint32_t> identities_[2];
  uint32_t pending_identity_[2] = {};
  bool latched_[2] = {};
  uint32_t delay_left_[2] = {};
  uint32_t latched_master_ = 0;
  uint32_t selector_writes_ = 0, bad_selector_writes_ = 0, master_writes_ = 0;
};

}  // namespace xehpgtest
