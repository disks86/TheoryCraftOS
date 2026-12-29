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

// Register access of the GFX6 / GFX7 chips (docs/Hardware/AMD/SouthernSeaIslands.md section 6):
//   - direct 32-bit access inside the mapped register window, and MM_INDEX (0x0) / MM_DATA (0x4) beyond it (6.1);
//   - the index/data spaces of 6.2 (SMC, PCIE, PCIE port, PIF PHY0/1, CG, UVD context, DIDT, MC I/O debug), each with its own lock, index
//     first, with the read-backs the document gives;
//   - the ROM read through ROM_INDEX / ROM_DATA (GFX6 direct; GFX7 inside the SMC space, AtomBios.md 5.2 and 7.1.2);
//   - the banked selections of 6.3 (GRBM_GFX_INDEX, SRBM_GFX_CNTL) as scoped objects that restore the broadcast / zero value;
//   - the register wait of 6.6 (1 us polls, 100000 of them) through the ITimeSource.
//
// Locking: one kernel::Mutex per index/data pair, one for MM_INDEX, one for each banked selection. A selection holds its lock for its whole
// lifetime; while it is held the caller may use the other accessors (they take other locks). Never wait (delay) with the MM_INDEX or a pair lock
// held; the selections may be held across a wait.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// Registers of section 6 that the Registers companion does not list.
inline constexpr uint32_t kMmIndex = 0x0;
inline constexpr uint32_t kMmData = 0x4;
inline constexpr uint32_t kRomIndexGfx6 = 0xA8;
inline constexpr uint32_t kRomDataGfx6 = 0xAC;
inline constexpr uint32_t kSmcRomIndex = 0xC0600010;   // GFX7, SMC space (AtomBios.md 5.2)
inline constexpr uint32_t kSmcRomData = 0xC0600014;
inline constexpr uint32_t kGrbmGfxIndexGfx6 = 0x802C;
inline constexpr uint32_t kGrbmGfxIndexGfx7 = 0x30800;
inline constexpr uint32_t kSrbmGfxCntl = 0xE44;          // GFX7 only (5.2)
inline constexpr uint32_t kGrbmBroadcast = 0xE0000000;   // SE, SH and instance broadcast (5.2)

// 6.6: every "wait for bit" loop polls once per microsecond, 100000 times.
inline constexpr uint32_t kRegisterTimeoutPolls = 100000;

enum class IndirectSpace : uint8_t {
  Smc,         // 0x200 / 0x204, both generations
  Pcie,        // GFX6 0x30 / 0x34; GFX7 0x38 / 0x3C (one space for both groups, index and data read back)
  PciePort,    // GFX6 0x38 / 0x3C, 8-bit index, index and data read back
  PifPhy0,     // GFX6 0x8 / 0xC, 16-bit index
  PifPhy1,     // GFX6 0x10 / 0x14, 16-bit index
  ClockGen,    // GFX6 0x8F8 / 0x8FC, 16-bit index
  UvdContext,  // 0xF4A0 / 0xF4A4, 9-bit index
  Didt,        // GFX7 0xCA00 / 0xCA04
  McIoDebug,   // MC_SEQ_IO_DEBUG_INDEX 0x2A44 / _DATA 0x2A48
  Count,
};
inline constexpr uint32_t kIndirectSpaceCount = static_cast<uint32_t>(IndirectSpace::Count);
const char* indirect_space_name(IndirectSpace space);

class AmdSiRegisterAccess {
 public:
  AmdSiRegisterAccess(driver::IRegisterSpace& bar, Generation generation, driver::ITimeSource& time)
      : bar_(bar), generation_(generation), time_(time) {}
  AmdSiRegisterAccess(const AmdSiRegisterAccess&) = delete;
  AmdSiRegisterAccess& operator=(const AmdSiRegisterAccess&) = delete;

  Generation generation() const { return generation_; }
  driver::ITimeSource& time() { return time_; }

  // 6.1. Offsets are bytes from the start of the register BAR, dword aligned.
  uint32_t read(uint32_t offset);
  void write(uint32_t offset, uint32_t value);
  // Read-modify-write: clears `mask`, ORs `value & mask`; returns the old value. Not atomic against other writers of the same register.
  uint32_t update(uint32_t offset, uint32_t mask, uint32_t value);
  // Writes only when the register does not already hold `value` (section 7.3, 15.1: "written only when the value changes").
  void write_if_changed(uint32_t offset, uint32_t value);

  // 6.2. False when the space does not exist on this generation (nothing is accessed).
  [[nodiscard]] bool available(IndirectSpace space) const;
  [[nodiscard]] bool indirect_read(IndirectSpace space, uint32_t index, uint32_t* value);
  [[nodiscard]] bool indirect_write(IndirectSpace space, uint32_t index, uint32_t value);
  [[nodiscard]] bool indirect_update(IndirectSpace space, uint32_t index, uint32_t mask, uint32_t value);
  // The SMC space exists on both generations: shorthands that cannot fail.
  uint32_t smc_read(uint32_t address);
  void smc_write(uint32_t address, uint32_t value);
  uint32_t smc_update(uint32_t address, uint32_t mask, uint32_t value);
  // 8.4 step 2: index = `address`, auto-increment on in SMC_IND_ACCESS_CNTL (0x228 GFX6, 0x240 GFX7), `words` to SMC_IND_DATA_0, auto-increment
  // off; all under the SMC pair's lock.
  void smc_write_auto_increment(uint32_t address, ArrayView<const uint32_t> words);
  // The same for a byte stream: each word assembled most significant byte first. False (nothing written) when the size is not a multiple of 4.
  [[nodiscard]] bool smc_upload_big_endian(uint32_t address, ConstByteView bytes);

  // 6.2 ROM: index 0 once, then one ROM_DATA read per dword. GFX6: ROM_INDEX 0xA8 / ROM_DATA 0xAC under the MM_INDEX lock. GFX7: the pair
  // lives in the SMC space (AtomBios.md 5.2, 7.1.2: ixROM_INDEX 0xC0600010, ixROM_DATA 0xC0600014): 0 is written to ROM_INDEX, the SMC index
  // is left on ROM_DATA and the SMC data register read once per dword, all under the SMC pair's lock. False (nothing read) for a length that
  // is not whole dwords.
  [[nodiscard]] bool read_rom(ByteView out);

  // The lock that guards the ROM pair (GFX6: the MM_INDEX lock; GFX7: the SMC pair's), held for its lifetime, for a caller that drives the
  // ROM and SMC registers through the BAR itself (the AtomBios unit's ROM-port and disabled-ROM reads, AtomBios.md 7.1.2 / 7.1.3, which take
  // no lock of their own). While it is held the caller must not use read_rom(), the SMC accessors or (GFX6) a register beyond the window.
  class RomLock {
   public:
    explicit RomLock(AmdSiRegisterAccess& access);
    ~RomLock();
    RomLock(const RomLock&) = delete;
    RomLock& operator=(const RomLock&) = delete;
    driver::IRegisterSpace& bar() { return access_.bar_; }

   private:
    AmdSiRegisterAccess& access_;
  };

  // 6.6: polls `offset` until (value & mask) == wanted: at once, then once per microsecond, kRegisterTimeoutPolls times. `last` gets the last value.
  [[nodiscard]] bool wait(uint32_t offset, uint32_t mask, uint32_t wanted, uint32_t* last = nullptr);
  [[nodiscard]] bool wait_smc(uint32_t address, uint32_t mask, uint32_t wanted, uint32_t* last = nullptr);

  uint32_t grbm_gfx_index_offset() const { return generation_ == Generation::Gfx6 ? kGrbmGfxIndexGfx6 : kGrbmGfxIndexGfx7; }

  // 6.3: GRBM_GFX_INDEX selection of one shader engine and array (kAll for a broadcast dimension). Restores 0xE0000000 when it ends.
  static constexpr uint32_t kAll = 0xFFFFFFFFu;
  class GrbmSelection {
   public:
    GrbmSelection(AmdSiRegisterAccess& access, uint32_t se, uint32_t sh);
    ~GrbmSelection();
    // Selects another SE / SH while the lock is held.
    void select(uint32_t se, uint32_t sh);
    GrbmSelection(const GrbmSelection&) = delete;
    GrbmSelection& operator=(const GrbmSelection&) = delete;

   private:
    AmdSiRegisterAccess& access_;
  };
  // The GRBM_GFX_INDEX value for (se, sh): SH_INDEX 15:8, SE_INDEX 23:16, SH_BROADCAST 29, INSTANCE_BROADCAST 30, SE_BROADCAST 31.
  static uint32_t grbm_index_value(uint32_t se, uint32_t sh);

  // 5.2 / 6.3 (GFX7): SRBM_GFX_CNTL selection of (me, pipe, queue, vmid), restored to 0 when it ends. Inert on GFX6 (no such register).
  class SrbmSelection {
   public:
    SrbmSelection(AmdSiRegisterAccess& access, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    ~SrbmSelection();
    SrbmSelection(const SrbmSelection&) = delete;
    SrbmSelection& operator=(const SrbmSelection&) = delete;

   private:
    AmdSiRegisterAccess& access_;
  };
  // PIPEID 1:0, MEID 3:2, VMID 7:4, QUEUEID 10:8.
  static uint32_t srbm_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);

 private:
  struct Pair {
    uint32_t index, data;
    uint32_t index_mask;
    bool readback;   // read the index back after writing it, and the data after writing it
  };
  [[nodiscard]] bool pair(IndirectSpace space, Pair* out) const;
  uint32_t read_locked(uint32_t offset);
  void write_locked(uint32_t offset, uint32_t value);
  uint32_t pair_read_locked(const Pair& pair, uint32_t index);
  void pair_write_locked(const Pair& pair, uint32_t index, uint32_t value);
  uint32_t smc_access_cntl() const { return generation_ == Generation::Gfx6 ? 0x228 : 0x240; }

  driver::IRegisterSpace& bar_;
  Generation generation_;
  driver::ITimeSource& time_;
  kernel::Mutex mm_index_mutex_;
  kernel::Mutex pair_mutex_[kIndirectSpaceCount];
  kernel::Mutex grbm_mutex_;
  kernel::Mutex srbm_mutex_;
};

}  // namespace hardware::amd_si
