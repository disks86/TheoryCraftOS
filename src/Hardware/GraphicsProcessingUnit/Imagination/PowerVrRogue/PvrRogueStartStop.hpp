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

// Starting and stopping the firmware processor of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md sections 6 and 7), and the META
// slave port through which the host reaches the META core's own registers.
//
// 64-bit registers are written with one 64-bit access (what Linux does on a 64-bit host; every kernel image of this OS is 64-bit). Every reset step is
// followed by a read of the same register ("fence read"), as section 7 requires. Every wait goes through the ITimeSource; polls run for 1 s.
//
// The sequences follow mainline Linux. Of the vendor DDK's additions (section 7, "Where Imagination's DDK differs") those that the device information
// can select are applied when StartConfig::vendor_additions is set: SAFETY_EVENT_ENABLE = 0xFF on ECC_RAMS cores, the SLC_CTRL_BYPASS IPF bits on cores
// with an 8 KiB SLC, and at stop the SLC_STATUS2 poll on cores with four SLC banks. The META slave boot is available through StartConfig::meta_slave_boot.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint64_t kPollTimeoutUs = 1'000'000;   // section 6: polls use 1 s
inline constexpr uint64_t kPollIntervalUs = 10;

enum class StartStopError : uint8_t {
  None,
  BadConfig,             // a missing or misaligned address, MIPS on a bus of 32 bits or less, no firmware processor
  SlavePortTimeout,      // META slave port never became ready
  SlaveRegisterTimeout,  // META core-register write never reported DREADY
  SidekickBusy,          // stop step 1 / 4
  SlcBusy,               // stop step 1 / 4 (SLC_IDLE), step 3 (SLC_STATUS1, SLC_STATUS2)
  MmuBusy,               // stop step 3 (BIF_STATUS_MMU, BIFPM_STATUS_MMU)
  ReadsPending,          // stop step 3 (BIF_READS_EXT_STATUS, BIFPM_READS_EXT_STATUS)
  ProcessorBusy,         // stop step 6 (GARTEN idle, or MARS_IDLE)
};
const char* start_stop_error_name(StartStopError error);

// The META slave port (section 6).
class PvrRogueMetaSlavePort {
 public:
  PvrRogueMetaSlavePort(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  [[nodiscard]] StartStopError read(uint32_t meta_address, uint32_t* value);
  [[nodiscard]] StartStopError write(uint32_t meta_address, uint32_t value);
  // Writes core-register `reg` of `unit` for `thread` (TXUXXRXDT, then TXUXXRXRQ with RDnWR clear) and reads TXUXXRXRQ until DREADY, at most 1000 reads.
  [[nodiscard]] StartStopError write_core_register(uint32_t thread, uint32_t unit, uint32_t reg, uint32_t value);

 private:
  [[nodiscard]] bool wait_ready();
  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
};

// META addresses the host itself reaches through the slave port.
inline constexpr uint32_t kMetaTxVecIntBhalt = 0x04820500u;
inline constexpr uint32_t kMetaSyscJtagThreadAddress = 0x04830030u, kMetaJtagPrivEn = 0x4;
inline constexpr uint32_t kMetaTxuxxrxdt = 0x0480FFF0u, kMetaTxuxxrxrq = 0x0480FFF8u, kMetaRxrqRdnWr = 1u << 16, kMetaRxrqDready = 1u << 31;
inline constexpr uint32_t kMetaTxPrivExt = 0x048000E8u, kMetaMinimEnable = 1u << 7;
inline constexpr uint32_t kMetaT0Enable = 0x04800000u;
inline constexpr uint32_t kMetaBootLoaderAddress = 0x40000000u;

struct StartConfig {
  const PvrRogueDeviceInfo* info = nullptr;
  FirmwareProcessor processor = FirmwareProcessor::None;
  uint64_t catalogue_physical = 0;        // META, RISC-V: the kernel VM context's page catalogue (BIF_CAT_BASE0, FWCORE_MEM_CAT_BASE0)
  uint64_t code_gpu_address = 0;          // RISC-V: GPU virtual address of the code object (remap region 12)
  uint64_t data_gpu_address = 0;          // RISC-V: of the data object (remap region 5)
  uint64_t boot_code_physical = 0;        // MIPS: physical addresses the boot remap windows point at
  uint64_t boot_data_physical = 0;
  uint64_t exception_code_physical = 0;
  bool vendor_additions = true;
  bool meta_slave_boot = false;           // META only: start the boot loader through the slave port instead of META_BOOT
};

// Section 7, "Starting the firmware" steps 1 to 11. The configuration is checked before any register is written; when a step after that fails (only the
// META slave boot can) SOFT_RESET is written with the full mask again.
[[nodiscard]] StartStopError start_firmware(driver::IRegisterSpace& registers, driver::ITimeSource& time, const StartConfig& config);

// Section 7, "Stopping the firmware" steps 1 to 7. A poll that times out returns its error at once and leaves the core as it was (the caller resets).
[[nodiscard]] StartStopError stop_firmware(driver::IRegisterSpace& registers, driver::ITimeSource& time, const PvrRogueDeviceInfo& info,
                                           FirmwareProcessor processor, bool vendor_additions = true);

// The SOFT_RESET value that holds every unit in reset (the PBE2_XE layout's mask on PBE2_IN_XE cores), and the RASCAL + dust bits step 4 releases.
uint64_t soft_reset_full_mask(const PvrRogueDeviceInfo& info);
uint64_t soft_reset_rascal_dusts();

}  // namespace hardware::pvr_rogue
