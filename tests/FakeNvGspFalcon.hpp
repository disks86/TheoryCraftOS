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

// Host tests only: a falcon (GSP or SEC2) on a RegisterModel, written from docs/Hardware/Nvidia/Falcon.md sections 5 and 6 and GspRm.md 5.1.
// It keeps IMEM (with a tag and a secure bit per 256-byte block) and DMEM, executes IMEM and DMEM PIO through IMEMC/IMEMT/IMEMD and
// DMEMC/DMEMD with auto-increment, executes physical DMA transfers (DMATRFBASE/BASE1 + FBOFFS from bus memory, which in host tests is the
// DmaArena pointer itself) and records a start (CPUCTL or CPUCTL_ALIAS bit 1) by calling `on_start`, after which the CPU reads as halted.
// What the "firmware" does when started is the test's: it inspects the memories and registers and sets mailboxes and status registers.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNvGspFalcon {
 public:
  static constexpr uint32_t kImemBytes = 0x10000;
  static constexpr uint32_t kDmemBytes = 0x10000;

  FakeNvGspFalcon(RegisterModel& bar0, uint32_t base) : bar0_(bar0), base_(base), imem_(kImemBytes), dmem_(kDmemBytes), tags_(kImemBytes / 256), secure_(kImemBytes / 256) {
    bar0_.define(base_ + 0x180).on_write([this](uint64_t v) {   // IMEMC
      imem_pos_ = static_cast<uint32_t>(v) & 0xfffc;
      imem_secure_ = (v & (1u << 28)) != 0;
    });
    bar0_.define(base_ + 0x188).on_write([this](uint64_t v) { tags_[(imem_pos_ / 256) % tags_.size()] = static_cast<uint32_t>(v); });   // IMEMT
    bar0_.define(base_ + 0x184).on_write([this](uint64_t v) {   // IMEMD
      if (imem_pos_ + 4 > kImemBytes) {
        ++overflows;
        return;
      }
      store(imem_, imem_pos_, static_cast<uint32_t>(v));
      secure_[imem_pos_ / 256] = imem_secure_;
      imem_pos_ += 4;
    });
    bar0_.define(base_ + 0x1c0).on_write([this](uint64_t v) { dmem_pos_ = static_cast<uint32_t>(v) & 0xfffc; });   // DMEMC
    bar0_.define(base_ + 0x1c4)
        .on_write([this](uint64_t v) {   // DMEMD
          if (dmem_pos_ + 4 > kDmemBytes) {
            ++overflows;
            return;
          }
          store(dmem_, dmem_pos_, static_cast<uint32_t>(v));
          dmem_pos_ += 4;
        })
        .on_read([this](uint64_t) -> uint64_t {
          if (dmem_pos_ + 4 > kDmemBytes) return 0;
          const uint32_t value = load(dmem_, dmem_pos_);
          dmem_pos_ += 4;
          return value;
        });
    bar0_.define(base_ + 0x118).on_write([this](uint64_t v) { dma(static_cast<uint32_t>(v)); });   // DMATRFCMD
    bar0_.define(base_ + 0x100).on_write([this](uint64_t v) {   // CPUCTL
      if (v & 2) started();
    });
    bar0_.define(base_ + 0x130).on_write([this](uint64_t v) {   // CPUCTL_ALIAS
      if (v & 2) started();
    });
  }

  std::vector<uint8_t>& imem() { return imem_; }
  std::vector<uint8_t>& dmem() { return dmem_; }
  uint32_t tag(uint32_t address) const { return tags_[(address / 256) % tags_.size()]; }
  bool secure(uint32_t address) const { return secure_[(address / 256) % secure_.size()]; }
  uint32_t dmem32(uint32_t at) const { return load(dmem_, at); }
  uint64_t dmem64(uint32_t at) const { return load(dmem_, at) | uint64_t{load(dmem_, at + 4)} << 32; }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(bar0_.peek(base_ + offset)); }
  void set(uint32_t offset, uint32_t value) { bar0_.poke(base_ + offset, value); }

  std::function<void(FakeNvGspFalcon&)> on_start;
  bool halt_on_start = true;
  uint32_t starts = 0;
  uint32_t dma_transfers = 0;
  uint32_t overflows = 0;

 private:
  static void store(std::vector<uint8_t>& memory, uint32_t at, uint32_t value) { memcpy(memory.data() + at, &value, 4); }
  static uint32_t load(const std::vector<uint8_t>& memory, uint32_t at) {
    uint32_t value = 0;
    if (at + 4 <= memory.size()) memcpy(&value, memory.data() + at, 4);
    return value;
  }

  void started() {
    ++starts;
    if (on_start) on_start(*this);
    if (halt_on_start) bar0_.poke_bits(base_ + 0x100, 1u << 4);
  }

  // Falcon.md 6: 256-byte chunks; FBOFFS doubles as the IMEM tag.
  void dma(uint32_t command) {
    const uint64_t base = (uint64_t{reg(0x110)} << 8) | (uint64_t{reg(0x128)} << 40);
    const uint32_t offset = reg(0x11c);
    const uint32_t target = reg(0x114);
    const bool to_imem = (command & (1u << 4)) != 0;
    std::vector<uint8_t>& memory = to_imem ? imem_ : dmem_;
    if (target + 256 > memory.size()) {
      ++overflows;
    } else {
      memcpy(memory.data() + target, reinterpret_cast<const uint8_t*>(base + offset), 256);
      if (to_imem) {
        tags_[target / 256] = offset >> 8;
        secure_[target / 256] = (command & (1u << 2)) != 0;
      }
    }
    ++dma_transfers;
    bar0_.poke_bits(base_ + 0x118, 1u << 1);   // idle
  }

  RegisterModel& bar0_;
  uint32_t base_;
  std::vector<uint8_t> imem_, dmem_;
  std::vector<uint32_t> tags_;
  std::vector<bool> secure_;
  uint32_t imem_pos_ = 0, dmem_pos_ = 0;
  bool imem_secure_ = false;
};

}  // namespace drivertest
