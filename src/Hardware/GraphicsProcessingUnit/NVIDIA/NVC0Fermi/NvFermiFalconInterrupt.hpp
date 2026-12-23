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

// The Falcon interrupts of the Fermi copy engines and PMU (docs/Hardware/Nvidia/NVC0Fermi.md section 14.2, the copy-engine error of
// 8.5): the generic pending computation, the copy-engine error decode with its faulting channel, and the PMU access fault, message and
// debug-output bits with the enables written at start and shutdown. (The FECS part of 14.2 is in NvFermiGrInterrupt.)
//
// Each handler reads, decodes and acknowledges into a fixed-size report and never waits; message processing (the PMU queues, 15.5)
// and channel recovery (10.11) are the owner's, asked for through the report.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

namespace reg {
inline constexpr uint32_t kCe0Base = 0x104000;
inline constexpr uint32_t kCeStride = 0x1000;
inline constexpr uint32_t kPmuBase = 0x10a000;
inline constexpr uint32_t kFalconIntrAck = 0x004;     // offsets in a Falcon
inline constexpr uint32_t kFalconIntrStatus = 0x008;
inline constexpr uint32_t kFalconIntrEnableSet = 0x010;
inline constexpr uint32_t kFalconIntrEnableClear = 0x014;
inline constexpr uint32_t kFalconIntrRouting = 0x01c;  // bits 15:0 enabled, bits 31:16 routed elsewhere
inline constexpr uint32_t kFalconChannel = 0x050;      // bits 29:0 = channel instance >> 12
inline constexpr uint32_t kCeError = 0x040;
inline constexpr uint32_t kCeErrorData = 0x044;
inline constexpr uint32_t kPmuFaultData = 0x10a168;
inline constexpr uint32_t kPmuFault = 0x10a16c;        // bit 31 fault, bits 23:0 address
inline constexpr uint32_t kPmuDebugAddress = 0x10a7a0;
inline constexpr uint32_t kPmuDebugValue = 0x10a7a4;
}  // namespace reg

inline constexpr uint32_t kNvfFalconHalt = 1u << 4;
inline constexpr uint32_t kNvfFalconEngine = 1u << 6;  // copy engines: an error; PMU: a message
inline constexpr uint32_t kNvfPmuAccessFault = 1u << 5;
inline constexpr uint32_t kNvfPmuDebug = 1u << 7;
inline constexpr uint32_t kNvfPmuIntrStart = 0xe0;     // written to 0x10a010 at start
inline constexpr uint32_t kNvfPmuIntrStop = 0x60;      // written to 0x10a014 at shutdown

// The generic pending set of 14.2: status & enabled & ~routed-away.
uint32_t nvf_falcon_pending(driver::IRegisterSpace& bar0, uint32_t base);

struct NvFermiCeReport {
  uint32_t pending = 0;          // acknowledged in base + 0x004
  bool halt = false;             // the firmware stopped
  bool error = false;            // bit 6
  uint16_t error_code = 0;       // 0x104040 + n*0x1000 bits 15:0 (nvf_ce_error_name)
  uint32_t method = 0;           // bits 26:16 << 2
  uint8_t subchannel = 0;        // bits 29:27
  uint32_t data = 0;             // 0x104044 + n*0x1000
  uint64_t channel_instance = 0; // (base + 0x050 & 0x3fffffff) << 12
  uint32_t other = 0;            // firmware-defined bits
  bool channel_error = false;    // the channel must be recovered (10.11)
};
// Handles the interrupt of copy engine `n` (0 or 1). BadArgument for n above 1; Ok with report->pending = 0 when nothing was pending.
[[nodiscard]] NvFermiStatus nvf_ce_interrupt(driver::IRegisterSpace& bar0, uint32_t n, NvFermiCeReport* report);
// 1 ILLEGAL_MTHD, 2 INVALID_ENUM, 3 INVALID_BITFIELD; "" otherwise.
const char* nvf_ce_error_name(uint32_t code);

struct NvFermiPmuReport {
  uint32_t pending = 0;
  bool halt = false;
  bool access_fault = false;     // bit 5 with 0x10a16c bit 31
  uint32_t fault_address = 0;    // 0x10a16c bits 23:0
  uint32_t fault_data = 0;       // 0x10a168
  bool message = false;          // bit 6: the PMU-to-host queue holds a message (process it, 15.5)
  bool debug = false;            // bit 7
  uint32_t debug_address = 0;    // 0x10a7a0
  uint32_t debug_value = 0;      // 0x10a7a4
  uint32_t other = 0;
};
// Handles the PMU interrupt. Unsupported on a chip without a PMU (GF117); Ok with pending = 0 when nothing was pending.
[[nodiscard]] NvFermiStatus nvf_pmu_interrupt(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiPmuReport* report);
// The interrupt enables of 14.2: 0x10a010 = 0xe0 at start, 0x10a014 = 0x60 at shutdown. Unsupported without a PMU.
[[nodiscard]] NvFermiStatus nvf_pmu_interrupts_start(const NvFermiChip& chip, driver::IRegisterSpace& bar0);
[[nodiscard]] NvFermiStatus nvf_pmu_interrupts_stop(const NvFermiChip& chip, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_fermi
