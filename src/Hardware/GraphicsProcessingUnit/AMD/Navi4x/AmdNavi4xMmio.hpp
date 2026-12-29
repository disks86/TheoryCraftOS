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

// Register access for GC 12.0.x (docs/Hardware/AMD/Navi4x.md sections 4, 5 and 6):
//
// - every register is (block, segment, index); its dword address is base[block][segment] + index, with the bases taken from the IP
//   discovery table and never from constants;
// - an address beyond the mapped register BAR goes through the NBIF pair BIF_BX_PF0_RSMU_INDEX / _DATA (byte address to the index,
//   then the data register), serialised by one lock;
// - the banked selections of 6.1 (GRBM_GFX_CNTL: one lock for every access through the selector, restored to 0) and 6.2
//   (GRBM_GFX_INDEX, restored to broadcast 0xE0000000), as scoped objects that hold their lock;
// - RLC safe mode (6.3), counted so that nested users enter and leave the hardware state once;
// - the SMUIO GPU clock counter and ROM reads (6.6);
// - polls of 1 us steps up to the device time-out of 100 ms (6.8), timed by the ITimeSource.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint64_t kDeviceTimeoutUs = 100'000;   // 6.8
inline constexpr uint64_t kPollIntervalUs = 1;
inline constexpr uint64_t kMesTimeoutUs = 2'100'000;
inline constexpr uint32_t kGfxIndexBroadcast = 0xE0000000u;
inline constexpr uint32_t kNoWord = 0xFFFFFFFFu;

inline constexpr uint32_t kMaxSegments = amd_core::kMaxSegments;

struct SegmentBases {
  uint32_t base[reg::kBlockCount][kMaxSegments] = {};
  uint8_t count[reg::kBlockCount] = {};   // segments known per block; 0: the block is absent
  bool has(reg::Block block, uint8_t segment) const { return segment < count[static_cast<uint32_t>(block)]; }
};

// The discovery slot that holds each block's bases.
amd_core::Ip discovery_slot(reg::Block block);
// Whether bring-up cannot go without the block (LSDMA and PCIE are optional: ASPM and LSDMA clears are skipped without them).
bool block_required(reg::Block block);
// Instance 0 of every block from the parsed table. False, with `missing` set, when a required block is absent.
[[nodiscard]] bool bases_from_discovery(const amd_core::DiscoveryTable& table, SegmentBases* out, reg::Block* missing);

class AmdNavi4xMmio {
 public:
  AmdNavi4xMmio(driver::IRegisterSpace& registers, driver::ITimeSource& time, const SegmentBases& bases);
  AmdNavi4xMmio(const AmdNavi4xMmio&) = delete;
  AmdNavi4xMmio& operator=(const AmdNavi4xMmio&) = delete;

  driver::IRegisterSpace& space() const { return registers_; }
  driver::ITimeSource& time() const { return time_; }
  const SegmentBases& bases() const { return bases_; }

  // The dword address of a register, or kNoWord when its block or segment is absent.
  uint32_t word(reg::Reg r) const;
  bool has(reg::Reg r) const { return word(r) != kNoWord; }

  // A register of an absent block reads 0xFFFFFFFF and a write to it is dropped (as a bus read of a missing register would); bring-up
  // checks the required blocks once (bases_from_discovery) so that this cannot happen on that path.
  uint32_t read(reg::Reg r);
  void write(reg::Reg r, uint32_t value);
  // Read-modify-write of the bits in `mask`. The caller serialises it with other writers of the register. Returns the old value.
  uint32_t update(reg::Reg r, uint32_t mask, uint32_t value);
  uint32_t read_field(reg::Reg r, driver::RegisterField field) { return field.take(read(r)); }
  uint32_t write_field(reg::Reg r, driver::RegisterField field, uint32_t value) { return update(r, field.mask(), field.place(value)); }
  // Read-modify-write that skips the write when the value does not change (15.3).
  void update_if_changed(reg::Reg r, uint32_t mask, uint32_t value);

  // Dword address access (for addresses a table computes: the IMU register RAM, the RSMU path).
  uint32_t read_word(uint32_t word);
  void write_word(uint32_t word, uint32_t value);

  // Reads every 1 us until (value & mask) == expected or `timeout_us` passed. `last` gets the last value read.
  [[nodiscard]] bool poll(reg::Reg r, uint32_t mask, uint32_t expected, uint64_t timeout_us = kDeviceTimeoutUs, uint32_t* last = nullptr);
  void delay_us(uint64_t us) { time_.delay_us(us); }

  // SMN (system management network) through the NBIO pair BIF_BX0_PCIE_INDEX / _DATA: the byte address to the index, read back to post
  // it, then the data register; the pair under one lock shared by every user (the PSP device, the UMC counters of 15.8).
  uint32_t smn_read32(uint32_t address);
  void smn_write32(uint32_t address, uint32_t value);

  // The register BAR's length in dwords.
  uint64_t words() const { return registers_.length() / 4; }

 private:
  bool direct(uint32_t word) const { return uint64_t{word} < words(); }
  [[nodiscard]] bool rsmu(uint32_t word, uint32_t* value, bool write);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  SegmentBases bases_;
  uint32_t rsmu_index_ = kNoWord, rsmu_data_ = kNoWord;
  kernel::Mutex rsmu_lock_;
  kernel::Mutex smn_lock_;
};

// 6.1: the GRBM_GFX_CNTL selector and its lock. One per device.
class GrbmBanks {
 public:
  explicit GrbmBanks(AmdNavi4xMmio& mmio) : mmio_(mmio) {}

  // Holds the bank lock and the selection for its lifetime; writes GRBM_GFX_CNTL = 0 and unlocks at the end.
  class Selection {
   public:
    Selection(GrbmBanks& banks, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    ~Selection();
    Selection(const Selection&) = delete;
    Selection& operator=(const Selection&) = delete;
    // Selects another bank without letting the lock go (a walk over VMIDs or pipes).
    void reselect(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);

   private:
    GrbmBanks& banks_;
  };

  static uint32_t value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
  AmdNavi4xMmio& mmio() const { return mmio_; }

  // The selector as amd_core::IGrbmSelect for the AmdgpuCore helpers. They select and restore themselves; the caller holds lock().
  class CoreSelect final : public amd_core::IGrbmSelect {
   public:
    explicit CoreSelect(GrbmBanks& banks) : banks_(banks) {}
    void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) override;

   private:
    GrbmBanks& banks_;
  };
  kernel::Mutex& lock() { return lock_; }

 private:
  AmdNavi4xMmio& mmio_;
  kernel::Mutex lock_;
};

// 6.2: GRBM_GFX_INDEX. Broadcast is restored (0xE0000000) at the end of every selection.
class GfxIndex {
 public:
  explicit GfxIndex(AmdNavi4xMmio& mmio) : mmio_(mmio) {}
  static constexpr uint32_t kBroadcast = 0xFFFFFFFFu;   // as an argument: broadcast that level
  // The GRBM_GFX_INDEX value for (se, sa, instance); kBroadcast at a level sets its broadcast bit instead of the index.
  static uint32_t value(uint32_t se, uint32_t sa, uint32_t instance);

  class Selection {
   public:
    Selection(GfxIndex& index, uint32_t se, uint32_t sa, uint32_t instance);
    ~Selection();
    Selection(const Selection&) = delete;
    Selection& operator=(const Selection&) = delete;
    void reselect(uint32_t se, uint32_t sa, uint32_t instance);

   private:
    GfxIndex& index_;
  };
  AmdNavi4xMmio& mmio() const { return mmio_; }

 private:
  AmdNavi4xMmio& mmio_;
  kernel::Mutex lock_;
};

// 6.3: RLC safe mode, counted.
class RlcSafeMode {
 public:
  explicit RlcSafeMode(AmdNavi4xMmio& mmio) : mmio_(mmio) {}
  // The first enter writes CMD | MESSAGE 1 and polls CMD = 0 (device time-out); later ones only count. False on a time-out (the count
  // is not taken then).
  [[nodiscard]] bool enter();
  // The last leave writes CMD only (message 0); no wait.
  void leave();
  uint32_t depth() const;

 private:
  AmdNavi4xMmio& mmio_;
  mutable kernel::Mutex lock_;
  uint32_t depth_ = 0;
};

// 6.6: the 64-bit GPU clock counter (upper, lower, upper again; lower again when the upper half moved).
uint64_t read_gpu_clock(AmdNavi4xMmio& mmio);
// 6.6: `out.size()` dwords of the video BIOS ROM from dword `index`: ROM_INDEX once, then ROM_DATA repeatedly. Callers serialise it.
void read_rom(AmdNavi4xMmio& mmio, uint32_t index, ArrayView<uint32_t> out);

}  // namespace hardware::amd_navi4x
