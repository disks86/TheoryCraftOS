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

// PowerVR Volcanic cores (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md), the architecture after Rogue in Imagination's DDK: identification against the
// DDK core tables (section 1, PowerVrRogue.VolcanicCores.md), the firmware file names (section 8), the register copies the features select (sections 4
// and 5), the META slave port with those copies (section 6), RGXStart and RGXStop (section 7) with the ECC RAM initialisation, the kernel page
// catalogue and the MMU page-size ranges (section 9), and the interrupt and safety-event handling of section 14.
//
// Every 64-bit register is written with one 64-bit access and every write of the reset sequence is fenced by reading the same register back (section 6,
// "MMIO"). Polls run for 1 s (kPollTimeoutUs).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStartStop.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicCores.hpp"

namespace hardware::pvr_rogue {

enum class VolcanicError : uint8_t {
  None,
  NoCoreId,             // CORE_ID read 0 (section 1 step 4)
  UnknownCore,          // no configuration of the DDK tables has this B.N.C
  WindowTooSmall,       // the mapped register window does not reach the bank the core's features need (section 4)
  BadConfig,            // a missing or misaligned address in the start configuration
  SlavePortTimeout,     // META slave port never became ready
  SlaveRegisterTimeout, // META core-register write never reported DREADY
  RamInitTimeout,       // JONES_RAM_STATUS never showed the kicked RAMs initialised
  JonesBusy,            // stop steps 3, 7, 8
  SlcBusy,              // stop steps 4, 7
  SlcTrafficPending,    // stop step 6
};
const char* volcanic_error_name(VolcanicError error);

// The features, quirks and enhancements of one Volcanic core, from the DDK tables.
class PvrRogueVolcanicInfo {
 public:
  const Bvnc& bvnc() const { return bvnc_; }
  bool has(VFeature feature) const {
    const uint32_t index = static_cast<uint32_t>(feature);
    return (config_->features[index / 64] >> (index % 64)) & 1;
  }
  bool has(VValue value) const { return (config_->value_present >> static_cast<uint32_t>(value)) & 1; }
  uint32_t value(VValue value, uint32_t fallback = 0) const { return has(value) ? config_->values[static_cast<uint32_t>(value)] : fallback; }
  bool has(VQuirk quirk) const { return (quirks_ >> static_cast<uint32_t>(quirk)) & 1; }

  // Section 1, "Firmware processor per core": META (MTP219) or RISC-V; no Volcanic core has MIPS.
  FirmwareProcessor processor() const { return has(VFeature::RiscvFwProcessor) ? FirmwareProcessor::RiscV : FirmwareProcessor::Meta; }
  uint32_t host_security_version() const { return value(VValue::HostSecurityVersion); }
  uint32_t num_osids() const { return value(VValue::NumOsids, 8); }
  uint32_t pipelined_dm_version() const { return value(VValue::PipelinedDatamastersVersion); }
  bool mrua() const { return has(VFeature::MetaRegisterUnpackedAccesses); }
  uint32_t num_spu() const { return value(VValue::NumSpu); }

  // The DDK tables' row for this core (false when no configuration has its B.N.C). V is not part of the lookup (section 1 step 2); the quirks are those
  // of the core row with the full BVNC, or, for a revision the tables do not list, the union of the rows with the same B.N.C (none of the quirks that
  // differ between such rows has a host action, section 16).
  [[nodiscard]] static bool lookup(const Bvnc& bvnc, PvrRogueVolcanicInfo& out);

 private:
  Bvnc bvnc_;
  const VolcanicConfig* config_ = &kVolcanicConfigs[0];
  uint16_t quirks_ = 0;
};

// Section 1: the 64-bit CORE_ID (branch 63:48, version 47:32, N 31:16, C 15:0). There is no older form on Volcanic.
Bvnc read_volcanic_bvnc(driver::IRegisterSpace& registers);
// Reads the BVNC and looks the core up; also checks that the register window covers the banks the core needs (section 4, checklist item 2).
[[nodiscard]] VolcanicError identify_volcanic(driver::IRegisterSpace& registers, PvrRogueVolcanicInfo& out);
// Section 4: 64 KiB for HSV 1, 1 MiB when HSV > 1 (the host-secure bank at 0xF0000), 2 MiB with 16 OS IDs (0x1F0000).
uint64_t volcanic_register_window_bytes(const PvrRogueVolcanicInfo& info);

// Section 8, "File name": the names in the order the DDK requests them: rgx.fw.B.V.N.C, rgx.fw.B.Vp.N.C, rgx.fw. `signed_firmware` puts ".signed" after
// "rgx.fw", `virtualised` appends ".vz".
struct VolcanicFirmwareNames {
  FirmwareName names[3];
  uint8_t count = 0;
};
[[nodiscard]] bool volcanic_firmware_names(const Bvnc& bvnc, bool virtualised, bool signed_firmware, VolcanicFirmwareNames& out);

// Sections 5 and 7: the offsets of the registers that exist in more than one copy, as the core's features select them.
struct VolcanicRegisterCopies {
  uint32_t mmu_cbase_mapping_context;
  uint32_t mmu_cbase_mapping;
  uint32_t fwcore_addr_remap_config0;   // region r at + 8 * r
  uint32_t fwcore_dmi_dmcontrol;
  uint32_t mmu_page_size_range_one;     // ONE..FOUR at + 8 * n
  uint32_t meta_mslvdatax, meta_mslvdatat, meta_mslvctrl0, meta_mslvctrl1;
};
VolcanicRegisterCopies volcanic_register_copies(const PvrRogueVolcanicInfo& info);

// META addresses of the Volcanic start sequence (PowerVrRogue.VolcanicFirmwareInterface.md, rgx_meta.h constants).
inline constexpr uint32_t kMetaTxClkCtrl = 0x048000B0u, kMetaTxClkCtrlAllOn = 0x55111111u, kMetaTxClkCtrlAllAuto = 0xAA222222u;

// The META slave port with the register copies of the core (section 6): the address goes to MSLVCTRL0 with AUTOINCR clear (RD set for a read), the data to
// MSLVDATAT, a read result comes from MSLVDATAX, the status is polled in MSLVCTRL1. On HSV 1 MRUA cores this is the assignment of the DDK's run-time path
// (rgxfwutils.c), which section 6 says to follow.
class PvrRogueVolcanicSlavePort {
 public:
  PvrRogueVolcanicSlavePort(driver::IRegisterSpace& registers, driver::ITimeSource& time, const VolcanicRegisterCopies& copies)
      : registers_(registers), time_(time), copies_(copies) {}
  [[nodiscard]] VolcanicError read(uint32_t meta_address, uint32_t* value);
  [[nodiscard]] VolcanicError write(uint32_t meta_address, uint32_t value);
  // TXUXXRXDT = value, TXUXXRXRQ = (thread << 12) | (reg << 4) | unit with RDnWR clear, then TXUXXRXRQ read until DREADY (at most 1000 reads).
  [[nodiscard]] VolcanicError write_core_register(uint32_t thread, uint32_t unit, uint32_t reg, uint32_t value);

 private:
  [[nodiscard]] bool wait_ready();
  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  VolcanicRegisterCopies copies_;
};

// Section 9, "Page sizes by range": the four MMU_PAGE_SIZE_RANGE values. Page-size codes: 0 4 KiB, 1 16 KiB, 2 64 KiB, 3 256 KiB, 4 1 MiB, 5 2 MiB.
inline constexpr uint64_t kVolcanicNon4kHeapBase = 0xB8'0000'0000ull, kVolcanicNon4kHeapSize = 32ull << 30;
struct VolcanicPageSizeRanges {
  uint64_t values[4];
};
// Empty when a code is above 5.
[[nodiscard]] Optional<VolcanicPageSizeRanges> volcanic_page_size_ranges(uint32_t default_page_code, uint32_t non4k_page_code);
// One range register value: inclusive [base, end] (2 MiB granular), page-size code.
uint64_t volcanic_page_size_range(uint64_t base, uint64_t end_inclusive, uint32_t page_code);

struct VolcanicStartConfig {
  const PvrRogueVolcanicInfo* info = nullptr;
  uint64_t catalogue_physical = 0;   // the firmware memory context's page catalogue: 4 KiB aligned, below 1 TiB
  uint64_t code_gpu_address = 0;     // RISC-V: GPU virtual address of the code object (the firmware heap base, 0xE1C0000000, 4 KiB aligned)
  uint32_t default_page_code = 0;    // MMU_VERSION 4: the CPU page size (section 9)
  uint32_t non4k_page_code = 1;      //                the GENERAL_NON4K heap's page size (16 KiB by default)
  bool meta_slave_boot = false;      // META: start thread 0 through the slave port instead of META_BOOT (section 8 of the main document)
  bool trusted_device = false;       // step 20 (HSV 1 only): SYS_BUS_SECURE = ENABLE at the end
  bool separate_interface_context = false;   // catalogue step 4: also map MMU context 7 (builds whose firmware reaches its interface through it)
};

// Section 7, "Starting the firmware" steps 1 to 20. The configuration is checked before any register is written. When a step fails after that (the ECC
// RAM initialisation or the META slave port), SOFT_RESET is written with every unit in reset again.
[[nodiscard]] VolcanicError start_volcanic(driver::IRegisterSpace& registers, driver::ITimeSource& time, const VolcanicStartConfig& config);

// Section 7, "Stopping the firmware" steps 1 to 8 (step 1's acknowledgement of OS 0's pending interrupt included; marking the GPU unpowered is the
// caller's). A poll that times out returns at once.
[[nodiscard]] VolcanicError stop_volcanic(driver::IRegisterSpace& registers, driver::ITimeSource& time, const PvrRogueVolcanicInfo& info);

// The idle masks of RGXStop (steps 2 and 3).
uint32_t volcanic_jones_idle_mask(const PvrRogueVolcanicInfo& info);

// Section 14: the EVENT_STATUS bits the host handles itself (the watchdog at bit 19 or 18 by PIPEDM, FAULT_FW for ECC RAM or lockstep cores).
uint32_t volcanic_safety_event_mask(const PvrRogueVolcanicInfo& info);
// Whether the deferred safety handler runs for this core (ECC_RAMS, WATCHDOG_TIMER, RISCV_DUAL_LOCKSTEP or FAULT_DECODE_VERSION >= 2).
bool volcanic_handles_safety_events(const PvrRogueVolcanicInfo& info);

struct VolcanicInterrupt {
  bool ours = false;            // the firmware raised it, or a host safety event is pending
  bool firmware = false;        // IRQ_OSn_EVENT_STATUS.SOURCE was non-zero (acknowledged)
  uint32_t safety_events = 0;   // EVENT_STATUS & the safety mask
};
// Section 14 steps 1 and 2 for OS `os` (its bank at + 0x10000 * os): acknowledges the firmware's interrupt and samples the safety events.
VolcanicInterrupt volcanic_interrupt(driver::IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, uint32_t os = 0);

// The "last device error" of RGXSafetyEventHandler.
enum class VolcanicResetReason : uint8_t { None, FwEccOk, FwEccErr, FwWatchdog, FwPteParityErr, FwParityErr, DclsErr };
const char* volcanic_reset_reason_name(VolcanicResetReason reason);
// Section 14, "Handling": clears `pending` (the safety bits volcanic_interrupt found), decodes FAULT_FW_STATUS (and MMU_PT_PARITY_STATUS) and the watchdog.
// `firmware_powered` is the firmware's power state not being OFF.
VolcanicResetReason volcanic_handle_safety_events(driver::IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, uint32_t pending, bool firmware_powered);

}  // namespace hardware::pvr_rogue
