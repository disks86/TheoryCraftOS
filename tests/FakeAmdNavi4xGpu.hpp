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

// Host tests only: the register BAR of a Navi 4x GPU (docs/Hardware/AMD/Navi4x.md sections 4 and 5) as a drivertest::RegisterModel.
//
// - The BAR is 512 KiB (0x20000 dwords). The segment bases are made up (the real ones come from the discovery table, section 19) and
//   chosen so that no two registers of the generated table share a dword, and so that three blocks lie beyond the window: NBIO segment
//   5 (RCC_DEV0_EPF2_STRAP2), PCIE segment 1 (the PCIE_LC registers) and MP1 segment 7. Those are reached only through the RSMU pair.
// - The RSMU pair (BIF_BX_PF0_RSMU_INDEX / _DATA, NBIO segment 1) is modelled: the index holds a byte address, the data register reads
//   and writes a second store, `far`, whose accesses are logged in order.
// - `at(reg)` is a register's byte offset in the BAR for the RegisterModel calls; `far_*` work on registers beyond the window.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

namespace navi4x = hardware::amd_navi4x;

inline navi4x::SegmentBases fake_navi4x_bases() {
  using navi4x::reg::Block;
  navi4x::SegmentBases b;
  auto set = [&](Block block, std::initializer_list<uint32_t> bases) {
    uint32_t i = 0;
    for (uint32_t base : bases) b.base[static_cast<uint32_t>(block)][i++] = base;
    b.count[static_cast<uint32_t>(block)] = static_cast<uint8_t>(i);
  };
  set(Block::kGc, {0x1260, 0xA000});
  set(Block::kMmhub, {0x1A000});
  set(Block::kAthub, {0x0C00});
  set(Block::kOsssys, {0x4260});
  set(Block::kNbio, {0x0000, 0x0014, 0x0D20, 0x10400, 0x0241B000, 0x04040000});
  set(Block::kHdp, {0x0F20});
  set(Block::kLsdma, {0x5A00});
  set(Block::kSmuio, {0x16800, 0x16A00});
  set(Block::kMp0, {0x16000});
  set(Block::kMp1, {0x16200, 0x16400, 0x16600, 0x16700, 0x16780, 0x167A0, 0x167C0, 0x1C000});
  set(Block::kPcie, {0x0000, 0x30000});
  return b;
}

class FakeNavi4xGpu {
 public:
  static constexpr uint64_t kBarBytes = 0x80000;

  explicit FakeNavi4xGpu(navi4x::SegmentBases bases = fake_navi4x_bases())
      : regs("bar5", kBarBytes, &log), time(nullptr), bases_(bases), mmio(regs, time, bases_) {
    const uint64_t index = at(navi4x::reg::kBifBxPf0RsmuIndex), data = at(navi4x::reg::kBifBxPf0RsmuData);
    regs.define(index);
    regs.define(data)
        .on_read([this, index](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(far_mutex_);
          const uint32_t word = static_cast<uint32_t>(regs.peek(index)) / 4;
          far_log_.push_back({word, false, far_[word]});
          return far_[word];
        })
        .on_write([this, index](uint64_t value) {
          std::lock_guard<std::mutex> guard(far_mutex_);
          const uint32_t word = static_cast<uint32_t>(regs.peek(index)) / 4;
          far_[word] = static_cast<uint32_t>(value);
          far_log_.push_back({word, true, static_cast<uint32_t>(value)});
        });
  }

  uint32_t word(navi4x::reg::Reg r) const { return mmio.word(r); }
  uint64_t at(navi4x::reg::Reg r) const { return uint64_t{mmio.word(r)} * 4; }

  // --- registers beyond the window
  struct FarAccess {
    uint32_t word;
    bool write;
    uint32_t value;
  };
  void far_poke(navi4x::reg::Reg r, uint32_t value) {
    std::lock_guard<std::mutex> guard(far_mutex_);
    far_[mmio.word(r)] = value;
  }
  uint32_t far_peek(navi4x::reg::Reg r) {
    std::lock_guard<std::mutex> guard(far_mutex_);
    return far_[mmio.word(r)];
  }
  std::vector<uint32_t> far_writes(navi4x::reg::Reg r) {
    std::lock_guard<std::mutex> guard(far_mutex_);
    std::vector<uint32_t> out;
    for (const FarAccess& a : far_log_)
      if (a.write && a.word == mmio.word(r)) out.push_back(a.value);
    return out;
  }
  uint64_t far_write_count() {
    std::lock_guard<std::mutex> guard(far_mutex_);
    uint64_t n = 0;
    for (const FarAccess& a : far_log_) n += a.write;
    return n;
  }

  EventLog log;
  RegisterModel regs;
  FakeDriverTime time;

 private:
  navi4x::SegmentBases bases_;

 public:
  navi4x::AmdNavi4xMmio mmio;

 private:
  std::mutex far_mutex_;
  std::map<uint32_t, uint32_t> far_;
  std::vector<FarAccess> far_log_;
};

}  // namespace drivertest
