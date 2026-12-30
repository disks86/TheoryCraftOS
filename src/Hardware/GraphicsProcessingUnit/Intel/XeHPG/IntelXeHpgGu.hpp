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

// The SoC ("GU") glue of the family (docs/Hardware/Intel/XeHPG.md 3.1, 7.1 steps 3 to 5, 15.4, 15.5, 16.1): the driver-initiated
// function-level reset, the wait for the discrete card's boot firmware through the pcode mailbox, the local-memory-ready bit, the tile
// count and the device-level clock-gating workaround of DG2.
//
// These registers lie outside the GT (0x101000 and up, 0x138000 and up): no forcewake, plain 32-bit accesses on BAR 0. Every wait goes
// through the ITimeSource the caller passes. None of these functions keeps state; the caller (the device bring-up) serializes them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"

namespace hardware::intel_xehpg {

// What a driver FLR did (15.4).
struct FlrResult {
  bool skipped = false;     // GU_CNTL_PROTECTED bit 31: FLR is disabled by firmware, nothing was written
  uint8_t failed_step = 0;  // the step of 15.4 whose wait ran out (2, 5 or 6); 0 when none did
};

// What the boot firmware said (7.1 step 4, 15.5).
struct BootFirmwareStatus {
  bool complete = false;            // DGFX_PCODE_STATUS data bit 0
  bool link_downgraded = false;     // data bit 31: the PCIe link trained below its capability
  bool local_memory_ready = false;  // GU_CNTL bit 7
  uint32_t attempts = 0;            // mailbox commands sent
  uint64_t waited_us = 0;
};

class IntelXeHpgGu {
 public:
  static constexpr uint64_t kFlrPhaseTimeoutUs = 3'000'000;      // 6.4: 3 s for each of three phases
  static constexpr uint64_t kFlrPollUs = 1'000;
  static constexpr uint64_t kBootFirmwareTimeoutUs = 180'000'000;   // 6.4: pcode init complete, 3 minutes
  static constexpr uint64_t kBootFirmwarePollUs = 10'000;           // between two status commands
  static constexpr uint8_t kPcodeDgfxStatus = 0x7e;                 // 15.5
  static constexpr uint8_t kPcodeDgfxInitStatus = 0;                // its parameter: get init status
  static constexpr uint32_t kDgfxInitComplete = 1u << 0, kDgfxLinkDowngraded = 1u << 31;
  static constexpr uint8_t kPcodePowerSetup = 0x7c;                 // 15.5: subcommands 4 (read) / 5 (write) the I1 current limit
  static constexpr uint8_t kPowerSetupReadI1 = 4, kPowerSetupWriteI1 = 5;

  // 15.4, driver-initiated FLR (resets everything, display and local memory included; "at driver load before touching anything and at
  // unload"). Steps: 1 skip if GU_CNTL_PROTECTED bit 31; 2 wait up to 3 s for GU_CNTL bit 31 to be 0; 3 clear GU_DEBUG bit 31 (write 1);
  // 4 set GU_CNTL bit 31; 5 wait up to 3 s for it to clear; 6 wait up to 3 s for GU_DEBUG bit 31; 7 clear it. Dead if GU_CNTL_PROTECTED
  // reads all-ones; Busy when step 2 runs out (a previous FLR never finished: nothing was written); Timeout when step 5 or 6 runs out.
  [[nodiscard]] static XeHpgStatus driver_flr(driver::IRegisterSpace& bar0, driver::ITimeSource& time, FlrResult* out = nullptr);

  // 7.1 step 4 (discrete parts): sends DGFX_PCODE_STATUS (0x7e, parameter 0) until data bit 0 is set, every 10 ms for up to 3 minutes (a
  // busy mailbox or a command that times out is tried again), then checks GU_CNTL bit 7. Unsupported on the integrated parts; Dead if the
  // mailbox reads all-ones; PcodeError if the firmware rejects the command; Timeout after 3 minutes; LocalMemoryNotReady if the firmware
  // finished but local memory was not initialized (the device cannot be used).
  [[nodiscard]] static XeHpgStatus wait_for_boot_firmware(const XeHpgIdentity& identity, intel_mem::IntelMemPcode& pcode, driver::IRegisterSpace& bar0,
                                                          driver::ITimeSource& time, BootFirmwareStatus* out = nullptr);

  // 7.1 step 5: XEHP_MTCFG_ADDR bits 15:8 + 1. Dead on all-ones. This family has one tile: Unsupported for more (the count is still
  // returned).
  [[nodiscard]] static XeHpgStatus tile_count(driver::IRegisterSpace& bar0, uint32_t* tiles);

  // 16.1 Wa_22010954014 (DG2 and ATS-M, device level, at probe and on every resume): SGSI_SIDECLK_DIS in XEHP_CLOCK_GATE_DIS, set by a
  // read-modify-write and read back. Ok without a write on the integrated parts. Dead on all-ones; Invalid if the bit does not stick.
  [[nodiscard]] static XeHpgStatus apply_device_workarounds(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0);

  // 15.5 power setup: the I1 current limit (10.6 fixed point in bits 15:0; data bit 31 selects watts instead of amperes).
  [[nodiscard]] static XeHpgStatus read_i1_limit(intel_mem::IntelMemPcode& pcode, uint32_t* data);
  [[nodiscard]] static XeHpgStatus write_i1_limit(intel_mem::IntelMemPcode& pcode, uint32_t data);

  // The pcode mailbox's status in this unit's terms.
  [[nodiscard]] static XeHpgStatus from_pcode(intel_mem::PcodeStatus status);
};

}  // namespace hardware::intel_xehpg
