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

// The SMU 8 of Carrizo and Stoney (docs/Hardware/AMD/FirmwarePspSmu.md sections 5.4, 7.5 and 8.6.2): the BIOS started it; the driver reads
// its version from MP1 SRAM and has it load the graphics firmware from a job list.
//   - smu8_build_toc(): the 4 KiB TOC buffer (job list and tasks) in the order of 8.6.2, with the Stoney remapping;
//   - AmdFwSmu8: the version read, the load sequence (UcodeLoadStatus, the TOC address, InitJobs, the three ExecuteJob messages, the poll of
//     the load mask), pointing the MEC at its image, and the clock-table exchange.
// MP1 SRAM is reached through the MP0PUB_IND_INDEX / _DATA pair; the instance's mutex serializes it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

// Firmware IDs: the task argument of a load and the bit in the load mask (8.6.2).
enum class Smu8FwId : uint8_t {
  Sdma0, Sdma1, CpCe, CpPfp, CpMe, CpMecJt1, CpMecJt2, GmconReng, RlcG, RlcScratch, RlcSrmAram, RlcSrmDram, DmcuEram, DmcuIram, Count,
};
inline constexpr uint32_t kSmu8FwIdCount = static_cast<uint32_t>(Smu8FwId::Count);

enum class Smu8TaskType : uint8_t { None = 0, UcodeLoad = 1, UcodeSave = 2, RegisterLoad = 3, RegisterSave = 4, Initialize = 5 };

inline constexpr uint32_t kSmu8TocBytes = 4096;
inline constexpr uint32_t kSmu8JobListBytes = 32;
inline constexpr uint32_t kSmu8TaskBytes = 16;
inline constexpr uint16_t kSmu8TaskEnd = 0xFFFF;
inline constexpr uint8_t kSmu8NoJob = 0xFF;
inline constexpr uint32_t kSmu8JobGfxSave = 0, kSmu8JobGfxRestore = 1;

// The scratch areas, each 32-byte aligned in one buffer (8.6.2; sizes of the power log and the clock table from the TablesSmu7 companion:
// SMU8_MultimediaPowerLogData 48 bytes, SMU8_Fusion_ClkTable 744 bytes).
enum class Smu8Scratch : uint8_t { RlcScratch, RlcSrmAram, RlcSrmDram, MmPowerLog, ClockTable, Count };
inline constexpr uint32_t kSmu8ScratchCount = static_cast<uint32_t>(Smu8Scratch::Count);
struct Smu8ScratchArea {
  uint32_t offset, bytes;
};
// The offset and size of each area, and the buffer size.
Smu8ScratchArea smu8_scratch_area(Smu8Scratch which);
uint32_t smu8_scratch_bytes();

struct Smu8Image {
  uint64_t address = 0;   // GPU address in the firmware buffer (8.6.1)
  uint32_t bytes = 0;
};

struct Smu8TocInput {
  bool stoney = false;
  // The images loaded: SDMA0, SDMA1 (not Stoney), CE, PFP, ME, MEC_JT1, MEC_JT2 (not Stoney), RLC_G. The jump tables are the MEC jump tables
  // placed after the MEC image (8.6.1).
  Smu8Image images[kSmu8FwIdCount];
  uint64_t scratch_address = 0;   // a buffer of smu8_scratch_bytes() bytes
};

// The task indices the load sequence and the clock-table exchange execute.
struct Smu8Toc {
  uint8_t aram_save = 0, power_profiling = 0, boot_up = 0, clock_table = 0;
  uint32_t task_count = 0;
};

enum class Smu8Error : uint8_t { None, BufferTooSmall, MissingImage };
// Builds the TOC into `toc` (at least kSmu8TocBytes): job list 0xFF but jobs 0 and 1, then the tasks of 8.6.2 in order.
[[nodiscard]] Smu8Error smu8_build_toc(ByteView toc, const Smu8TocInput& input, Smu8Toc* out);
// The load mask that must be complete: SDMA0, SDMA1, CE, ME, PFP, MEC_JT1, MEC_JT2, RLC_G (0x17F); Stoney without SDMA1 and MEC_JT2.
uint32_t smu8_load_mask(bool stoney);

// SMU 8 SRAM (5.4, 8.6.2).
inline constexpr uint32_t kSmu8SramBase = 0x10000000;
inline constexpr uint32_t kSmu8HeaderOffset = 0x1FF80;
inline constexpr uint32_t kSmu8UcodeLoadStatus = kSmu8SramBase + kSmu8HeaderOffset + 0x18;   // 0x1001FF98

// The GC 8 registers the MEC step writes (VolcanicIslandsPolaris.KernelRegisters.md, MMIO dwords).
inline constexpr uint32_t kGc8CpMecCntl = 0x208D, kGc8CpCpcIcBaseLo = 0x30B9, kGc8CpCpcIcBaseHi = 0x30BA, kGc8CpCpcIcBaseCntl = 0x30BB;

class AmdFwSmu8 {
 public:
  // `mailbox` is the SMU 8 mailbox (LegacyKind::Smu8) on the same register space.
  AmdFwSmu8(driver::IRegisterSpace& registers, driver::ITimeSource& time, LegacyMailbox& mailbox)
      : registers_(registers), time_(time), mailbox_(mailbox) {}
  AmdFwSmu8(const AmdFwSmu8&) = delete;
  AmdFwSmu8& operator=(const AmdFwSmu8&) = delete;

  // 7.5 step 1: the firmware version (bits 23:16 major, 15:8 minor, 7:0 patch).
  uint32_t firmware_version();
  uint32_t sram_read(uint32_t smn_address);
  void sram_write(uint32_t smn_address, uint32_t value);

  // 8.6.2 load sequence: UcodeLoadStatus = 0, DriverDramAddrHi/Lo = the TOC, InitJobs, ExecuteJob for the ARAM save, the power profiling and
  // the boot-up tasks, then the poll until every bit of smu8_load_mask() is set (kPowerplayPolls of 1 us).
  [[nodiscard]] SmuStatus load_firmware(const Smu8Toc& toc, uint64_t toc_address, bool stoney);
  // The MEC's instruction cache at its image: halt ME1/ME2, IC_BASE_CNTL VMID 0 / ATC 0 / CACHE_POLICY 0 / MTYPE 1, IC_BASE_LO/HI.
  void point_mec(uint64_t mec_address);
  // The clock table (scratch area ClockTable): SetClkTableAddrHi/Lo, ExecuteJob with the clock-table task, then the transfer message.
  [[nodiscard]] SmuStatus clock_table_to_dram(const Smu8Toc& toc, uint64_t clock_table_address);
  [[nodiscard]] SmuStatus clock_table_to_smu(const Smu8Toc& toc, uint64_t clock_table_address);

 private:
  [[nodiscard]] SmuStatus clock_table(const Smu8Toc& toc, uint64_t address, uint16_t transfer);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  LegacyMailbox& mailbox_;
  kernel::Mutex mutex_;   // the MP0PUB index/data pair
};

}  // namespace hardware::amd_fw
