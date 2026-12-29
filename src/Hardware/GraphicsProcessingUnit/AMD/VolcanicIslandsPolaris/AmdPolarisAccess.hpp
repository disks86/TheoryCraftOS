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
// Register access of a GFX8 chip (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 6): the register BAR by dword index, the indirect
// spaces of 6.1 (each pair under its own lock), the ROM read through the SMC, the GRBM_GFX_INDEX and SRBM_GFX_CNTL selections of 6.2,
// RLC safe mode (6.3), the RLC SERDES commands (6.4), the SMC mailbox (6.5, through the FirmwarePspSmu unit) and the golden-register
// sequences of 6.7 with the per-chip table lists of 7.1, 7.2, 7.4.1, 7.8 and 13.2.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// 6: usec_timeout is 100 000 polls of 1 microsecond.
inline constexpr uint64_t kUsecTimeout = 100000;
inline constexpr uint32_t kGrbmBroadcast = 0xE0000000;   // SE, instance and SH broadcast (6.2)

enum class IndirectSpace : uint8_t {
  Smc,          // discrete SMC_IND_INDEX_11 / _DATA_11; APU MP0PUB_IND_INDEX / _DATA (mm 0x180 / 0x181)
  Pcie,         // PCIE_INDEX / PCIE_DATA, index and data read back after a write
  UvdContext,   // UVD_CTX_INDEX / _DATA, 9-bit index
  Didt,         // DIDT_IND_INDEX / _DATA
  GcCac,        // GC_CAC_IND_INDEX / _DATA
  McIoDebug,    // MC_SEQ_IO_DEBUG_INDEX / _DATA
  Count,
};
inline constexpr uint32_t kIndirectSpaceCount = static_cast<uint32_t>(IndirectSpace::Count);
const char* indirect_space_name(IndirectSpace space);

enum class SafeModeResult : uint8_t {
  NotNeeded,    // the RLC is not running, or no CG/PG feature is enabled: nothing was written
  Entered,
  ClockOrPowerTimeout,   // step 2: RLC_GPM_STAT never showed GFX_CLOCK_STATUS and GFX_POWER_STATUS
  AckTimeout,   // step 3: RLC_SAFE_MODE.CMD never read 0
};

// The BPM registers of 6.4.
enum class BpmRegister : uint8_t { CglsEnable = 0, CglsOnOff = 1, CgcgOverride = 2, MgcgOverride = 3, FgcgOverride = 4 };

class AmdPolarisAccess {
 public:
  AmdPolarisAccess(driver::IRegisterSpace& bar, driver::ITimeSource& time, const ChipInfo& info);
  AmdPolarisAccess(const AmdPolarisAccess&) = delete;
  AmdPolarisAccess& operator=(const AmdPolarisAccess&) = delete;

  const ChipInfo& info() const { return info_; }
  driver::ITimeSource& time() { return time_; }
  driver::IRegisterSpace& bar() { return bar_; }

  // Direct registers by dword index (the `mm` numbers of the KernelRegisters companion).
  uint32_t read(uint32_t index) { return bar_.read32(reg::mm(index)); }
  void write(uint32_t index, uint32_t value) { bar_.write32(reg::mm(index), value); }
  // Bits of `mask` take those of `value`; returns the old value. Not atomic against other writers of the register.
  uint32_t update(uint32_t index, uint32_t mask, uint32_t value) { return bar_.update32(reg::mm(index), mask, value); }
  // Polls until (value & mask) == wanted, usec_timeout polls of 1 us.
  [[nodiscard]] bool wait(uint32_t index, uint32_t mask, uint32_t wanted, uint32_t* last = nullptr);

  // 6.1: one access of an indirect space, under the space's lock.
  uint32_t indirect_read(IndirectSpace space, uint32_t address);
  void indirect_write(IndirectSpace space, uint32_t address, uint32_t value);
  uint32_t indirect_update(IndirectSpace space, uint32_t address, uint32_t mask, uint32_t value);
  uint32_t smc_read(uint32_t address) { return indirect_read(IndirectSpace::Smc, address); }
  void smc_write(uint32_t address, uint32_t value) { indirect_write(IndirectSpace::Smc, address, value); }
  uint32_t smc_update(uint32_t address, uint32_t mask, uint32_t value) { return indirect_update(IndirectSpace::Smc, address, mask, value); }
  [[nodiscard]] bool wait_smc(uint32_t address, uint32_t mask, uint32_t wanted, uint32_t* last = nullptr);
  // Discrete parts: index = `address`, SMC_IND_ACCESS_CNTL.AUTO_INCREMENT_IND_11 set, every word to SMC_IND_DATA_11, auto-increment
  // cleared, all under the SMC lock. False on an APU (the document gives no auto-increment for MP0PUB): nothing is written.
  [[nodiscard]] bool smc_write_auto_increment(uint32_t address, ArrayView<const uint32_t> words);

  // 6.1 video BIOS ROM (discrete parts): SMC ROM_INDEX = 0, then one SMC ROM_DATA read per dword, little-endian into `out`.
  // False on an APU or when `out` is not a whole number of dwords: nothing is read.
  [[nodiscard]] bool read_rom(ByteView out);

  // 6.1 RLC scratch and SRM ARAM (auto-incrementing): the address register, then every word to the data register.
  void rlc_scratch_write(uint32_t address, ArrayView<const uint32_t> words);
  void rlc_srm_aram_write(uint32_t address, ArrayView<const uint32_t> words);

  // 6.1 SQ: the SQ_IND_INDEX word, and register reads of one wave with SE / SH / CU selected (Debug companion section 1).
  static uint32_t sq_index(uint32_t index, uint32_t simd, uint32_t wave, uint32_t thread, bool auto_increment, bool force_read);
  uint32_t sq_read(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, uint32_t index);
  // Consecutive registers from `index` (SGPRs: 0x200 + first) with AUTO_INCR: out.size() reads of SQ_IND_DATA.
  void sq_read_block(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, uint32_t index, ArrayView<uint32_t> out);
  // Several single reads (FORCE_READ, no auto-increment) of one wave under one GRBM selection: out[i] = register indices[i]. Reads
  // min(indices, out) values.
  void sq_read_many(uint32_t se, uint32_t sh, uint32_t cu, uint32_t simd, uint32_t wave, ArrayView<const uint32_t> indices,
                    ArrayView<uint32_t> out);

  // 6.2: GRBM_GFX_INDEX selection; kAll selects the broadcast of that dimension. The selection holds the GRBM mutex and writes
  // 0xE0000000 back when it ends.
  static constexpr uint32_t kAll = 0xFFFFFFFFu;
  static uint32_t grbm_index_value(uint32_t se, uint32_t sh, uint32_t instance);
  class GrbmSelection {
   public:
    GrbmSelection(AmdPolarisAccess& access, uint32_t se, uint32_t sh, uint32_t instance = kAll);
    ~GrbmSelection();
    void select(uint32_t se, uint32_t sh, uint32_t instance = kAll);
    GrbmSelection(const GrbmSelection&) = delete;
    GrbmSelection& operator=(const GrbmSelection&) = delete;

   private:
    AmdPolarisAccess& access_;
  };
  // 6.2: SRBM_GFX_CNTL = pipe | me << 2 | vmid << 4 | queue << 8, under the SRBM mutex, 0 written back at the end. ME 0 graphics,
  // 1 MEC1, 2 MEC2.
  static uint32_t srbm_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
  class SrbmSelection {
   public:
    SrbmSelection(AmdPolarisAccess& access, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    ~SrbmSelection();
    void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    SrbmSelection(const SrbmSelection&) = delete;
    SrbmSelection& operator=(const SrbmSelection&) = delete;

   private:
    AmdPolarisAccess& access_;
  };

  // 6.3. `features_enabled`: the chip has any CG or PG feature turned on. Safe mode is only entered when, besides, the RLC runs
  // (RLC_CNTL.RLC_ENABLE_F32). Whether it was entered is remembered for exit_safe_mode().
  [[nodiscard]] SafeModeResult enter_safe_mode(bool features_enabled);
  // Leaves safe mode if enter_safe_mode() entered it. False when RLC_SAFE_MODE.CMD never read 0.
  [[nodiscard]] bool exit_safe_mode();
  bool in_safe_mode() const { return safe_mode_; }

  // 6.4 step 1: CU masters of every SE / SH, then the non-CU masters with broadcast. False on a timeout (broadcast restored).
  [[nodiscard]] bool serdes_wait_idle(uint32_t shader_engines, uint32_t sh_per_se);
  // 6.4 steps 2 and 3 (call after serdes_wait_idle). `command` 1 sets, 0 clears.
  void serdes_command(BpmRegister bpm, uint32_t command);

  // 6.7: one table under the GRBM mutex.
  void apply_golden(ArrayView<const tables::GoldenEntry> table);

  // 6.5: an SMC message. Discrete parts: SMC_MESSAGE_0 / SMC_RESP_0 / SMC_MSG_ARG_0; APUs: the SMU 8 mailbox of FirmwarePspSmu.
  [[nodiscard]] amd_fw::SmuStatus smc_message(uint16_t message, uint32_t argument, bool has_argument, uint32_t* result = nullptr);
  // The mailbox itself and the lock of the SMC index/data pair, for the FirmwarePspSmu classes that drive the same registers (the SMU 8
  // firmware load): hold the lock around them so that no access of this class interleaves with theirs.
  amd_fw::LegacyMailbox& mailbox() { return mailbox_; }
  kernel::Mutex& smc_pair_mutex() { return pair_mutex(IndirectSpace::Smc); }

 private:
  struct Pair {
    uint32_t index, data;
    uint32_t index_mask;
    bool readback;
  };
  Pair pair(IndirectSpace space) const;
  uint32_t pair_read_locked(const Pair& pair, uint32_t address);
  void pair_write_locked(const Pair& pair, uint32_t address, uint32_t value);
  kernel::Mutex& pair_mutex(IndirectSpace space);
  void write_grbm_locked(uint32_t value) { write(reg::kGrbmGfxIndex, value); }

  driver::IRegisterSpace& bar_;
  driver::ITimeSource& time_;
  const ChipInfo& info_;
  kernel::Mutex pair_mutex_[kIndirectSpaceCount];
  kernel::Mutex grbm_mutex_;
  kernel::Mutex srbm_mutex_;
  kernel::Mutex safe_mode_mutex_;
  bool safe_mode_ = false;
  amd_fw::LegacyMailbox mailbox_;
};

// ------------------------------------------------------------------------------------------------- golden lists (7.1, 7.2, 7.4.1, 7.8, 13.2)

// The tables of one step, in the order they are applied; at most four.
struct GoldenList {
  ArrayView<const tables::GoldenEntry> tables[4];
  uint32_t count = 0;
};
// 7.1 step 1: the system clock-gating table of vi.c (Polaris and VegaM: none).
GoldenList common_golden(Chip chip);
// 7.2 step 1, and 7.8 step 1 on Topaz (GMC 7.4).
GoldenList gmc_golden(Chip chip);
// 7.4.1 (`sriov`: 13.5, the guest tables of Fiji and Tonga instead).
GoldenList gfx_golden(Chip chip, bool sriov);
// 13.2 step 1, and the SDMA 2.4 tables on Topaz.
GoldenList sdma_golden(Chip chip);
void apply_golden(AmdPolarisAccess& access, const GoldenList& list);

// 7.4.1 Polaris 10 extra: SMC CG_ACLK_CNTL bits 6:0 (the ACLK divider) = 0x18.
inline constexpr uint32_t kPolaris10AclkDivider = 0x18;
void apply_gfx_golden(AmdPolarisAccess& access, bool sriov);

// 7.8 step 1: the complete GMC 7.4 tables of Topaz (not in the GoldenRegisters companion).
inline constexpr tables::GoldenEntry kTopazGmcMgcgCgcgInit[] = {{0x82A, 0xFFFFFFFF, 0x00000104}};   // MC_MEM_POWER_LS
inline constexpr tables::GoldenEntry kTopazGmcGoldenSettingsA11[] = {
    {reg::kVmPrtAperture0LowAddr, 0x0FFFFFFF, 0x0FFFFFFF},
    {reg::kVmPrtAperture1LowAddr, 0x0FFFFFFF, 0x0FFFFFFF},
    {reg::kVmPrtAperture2LowAddr, 0x0FFFFFFF, 0x0FFFFFFF},
    {reg::kVmPrtAperture3LowAddr, 0x0FFFFFFF, 0x0FFFFFFF},
};

}  // namespace hardware::amd_polaris
