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

// The register part of the A8xx hardware init (docs/Hardware/Qualcomm/AdrenoA8xx.md section 7, "hw_init", steps 2 to 21), and the CP protection
// table (section 7, "CP protection"). Step 1 (the GMU OOB "GPU set" vote that keeps GX on) is the caller's and must be held; steps 22 to 31 (the CP
// itself) follow in the device's init.
//
// Every write is a host write with the aperture cleared unless a pipe is named; GMU registers (steps 9, 16, 17) go through the GMU register map.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a8xx {

// Section 7 probe step 5 and section 9: the UCHE trap base and the GMEM base of the GPU address space.
inline constexpr uint64_t kUcheTrapBaseAddress = 0x0001fffffffff000ull;
inline constexpr uint64_t kGmemBaseAddress = 0x4000000;   // 64 MiB

// The values hw_init writes (section 7), named for the tests and the dumps.
inline constexpr uint32_t kPerfctrGpuBusyMasked = 0xffffffffu;
inline constexpr uint32_t kIfpcCountable = 4, kBusyCountable = 0x20;
inline constexpr uint32_t kUcheClientPfValue = 0x81;
inline constexpr uint32_t kInterfaceHangIntCntl = 0x40cfffff, kSliceInterfaceHangIntCntl = 0x40000000;
inline constexpr uint32_t kCxBusyMask = 0xff000000u;
inline constexpr uint32_t kAprivBr = 0x6f, kAprivOther = 0x0f;
inline constexpr uint32_t kHwFaultPipeMask = 0x0000077f;
inline constexpr uint32_t kCpInterruptGlobalMask = 0x007f007f;
inline constexpr uint32_t kRbbmInterruptMask = 0x33d283c2;
// CP_PROTECT_CNTL_PIPE: ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE | HALT_SQE_RANGE = 0xffff.
inline constexpr uint32_t kProtectCntlPipe = 0xffff000b;
inline constexpr uint32_t kProtectGlobalSlots = 64, kProtectPipeLastSlot = 15;
// Step 12.
inline constexpr uint32_t kBicubicWeights[20] = {0x00000000, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0, 0x00000000, 0x3fd093e8,
                                                 0x3f4133dc, 0x3ea1dfdb, 0x3e0283e0, 0x0000ac2b, 0x0000f01d, 0x00114412, 0x0021980a,
                                                 0x0051ec05, 0x0000380e, 0x3ff09001, 0x3fc10bfa, 0x3f9193f7, 0x3f7227f7};

// The pipes of step 14 (non-context registers; LPAC skipped) and of step 20 (APRIV and fault masks; LPAC skipped).
inline constexpr Pipe kNonContextPipes[] = {Pipe::None, Pipe::Br, Pipe::Bv, Pipe::Aqe0, Pipe::Aqe1, Pipe::DdeBr, Pipe::DdeBv};
inline constexpr Pipe kCpPipes[] = {Pipe::Br, Pipe::Bv, Pipe::Aqe0, Pipe::Aqe1, Pipe::DdeBr, Pipe::DdeBv};

enum class HwInitError : uint8_t {
  None,
  ProtectTooLarge,   // the chip's table has more entries than CP_PROTECT_GLOBAL has slots
  ProtectEmpty,      // the chip's table has no non-zero entry (nothing for CP_PROTECT_PIPE[15])
};
const char* hw_init_error_name(HwInitError error);

struct HwInitRegisters {
  uint64_t uche_trap_base = kUcheTrapBaseAddress;
  uint64_t gmem_base = kGmemBaseAddress;
  UbwcRegisters ubwc;
};

struct HwInitReport {
  // RB_GC_GMEM_PROTECT from the non-context list, kept for step 28 (after leaving secure mode).
  bool has_gmem_protect = false;
  uint32_t gmem_protect = 0;
  uint32_t non_context_writes = 0;
  uint32_t protect_entries = 0;
};

// Section 7 "CP protection" through an open scope: CP_PROTECT_CNTL_PIPE through BR and BV, every non-zero entry in CP_PROTECT_GLOBAL[i], then the
// last non-zero entry in CP_PROTECT_PIPE[15] through BR and BV. The scope is left on the global view. Nothing is written on an error.
[[nodiscard]] HwInitError program_protect(AdrenoA8xxAperture::Scope& scope, const tables::ProtectTable& table, uint32_t* entries_written = nullptr);

// Steps 2 to 21. `gmu` reaches the GMU registers of steps 9, 16 and 17. Nothing is written when the protect table is refused (it is checked first).
[[nodiscard]] HwInitError program_hw_registers(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, const ChipInfo& chip,
                                               const HwInitRegisters& values, HwInitReport* report);

}  // namespace hardware::adreno_a8xx
