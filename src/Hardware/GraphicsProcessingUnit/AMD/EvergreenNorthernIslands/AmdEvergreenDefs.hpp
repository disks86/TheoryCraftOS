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

// The few register offsets and bits that docs/Hardware/AMD/EvergreenNorthernIslands.md gives in its prose but that no companion row
// carries (they come from rv770d.h and r600d.h, which the Registers companion does not cover). Everything else is generated
// (AmdEvergreenRegisters.hpp). Each constant names the section it comes from.
#pragma once
#include <stdint.h>

namespace hardware::amd_evergreen::defs {

// 8.5: the SMC SRAM window and the SMC control registers of the discrete chips.
inline constexpr uint32_t kSmcSramAddr = 0x200;          // byte address bits 15:0
inline constexpr uint32_t kSmcSramAutoIncDis = 1u << 16;
inline constexpr uint32_t kSmcSramData = 0x204;
inline constexpr uint32_t kSmcIo = 0x208;
inline constexpr uint32_t kSmcIoRstN = 1u << 0;
inline constexpr uint32_t kSmcIoStopMode = 1u << 2;
inline constexpr uint32_t kSmcIoClkEn = 1u << 11;
inline constexpr uint32_t kSmcMsg = 0x20C;               // HOST_SMC_MSG 7:0, HOST_SMC_RESP 15:8
inline constexpr uint32_t kSmcIsrFfd8Ffdb = 0x218;       // first interrupt-vector register (SMC address 0xffd8)
inline constexpr uint32_t kSmcVectorsAddress = 0xFFC0;   // the 0x40-byte vector image
inline constexpr uint32_t kSmcFirstVectorRegisterAddress = 0xFFD8;
inline constexpr uint32_t kSmcFirmwareAddress = 0x0100;  // 8.1: every chip loads its image here
inline constexpr uint32_t kSmcResultOk = 0x01, kSmcResultFailed = 0xFF;

// 12.4: VGA control.
inline constexpr uint32_t kVgaRenderControl = 0x0300;
inline constexpr uint32_t kVgaHdpControl = 0x0328;
inline constexpr uint32_t kVgaMemoryDisable = 1u << 4;
// 9.2 step 8, "disable the VGA renderer": clear VGA_VSTATUS_CNTL, bits 17:16 of VGA_RENDER_CONTROL (AtomBios.md, the AVIVO rule).
inline constexpr uint32_t kVgaVstatusCntlMask = 0x00030000;

// 14 (the IH set-up of R600R700.md 14.1 and R600R700.Registers.md): the IH bus-behaviour registers.
inline constexpr uint32_t kInterruptCntl = 0x5468;
inline constexpr uint32_t kInterruptCntlIhDummyRdOverride = 1u << 0;
inline constexpr uint32_t kInterruptCntlIhReqNonsnoopEn = 1u << 3;
inline constexpr uint32_t kInterruptCntl2 = 0x546C;      // dummy page address >> 8

// 15.3: BIOS scratch register 3 (BIOS_SCRATCH_0 at 0x1724 + 3 dwords, RadeonKmsCore.md 5.1) and its "GUI engine hung" flag
// (AtomBios.md 2, ATOM_S3_ASIC_GUI_ENGINE_HUNG).
inline constexpr uint32_t kBiosScratch3 = 0x1730;
inline constexpr uint32_t kBiosS3AsicGuiEngineHung = 0x20000000;

// 15.2 step 1: the Cayman fault registers logged before a soft reset (context 0/1 protection fault address and status).
inline constexpr uint32_t kVmContext0ProtectionFaultAddr = 0x14F8, kVmContext0ProtectionFaultStatus = 0x14D8;
inline constexpr uint32_t kVmContext1ProtectionFaultAddr = 0x14FC, kVmContext1ProtectionFaultStatus = 0x14DC;

// 17 (TIMESTAMP): the RLC's 64-bit GPU clock counter, as on R600/R700 (R600R700.md 8.3 and its Registers companion): write 1 to the
// capture register, then read the low and high halves.
inline constexpr uint32_t kRlcGpuClockCountLsb = 0x3F38, kRlcGpuClockCountMsb = 0x3F3C, kRlcCaptureGpuClockCount = 0x3F40;

// 15.8 step 5: the wait after the IH is stopped, before the display sources are acknowledged.
inline constexpr uint64_t kIhStopWaitUs = 1000;

// 12.5 (Aruba, DCE6 display): the watermark pair at the CRTC's register offset, which the Evergreen companion does not list (si.c's
// registers). LATENCY_WATERMARK_MASK and the low/high fields are those of the PIPEn pair.
inline constexpr uint32_t kDpgPipeArbitrationControl3 = 0x6CC8, kDpgPipeLatencyControl = 0x6CCC;

// 6.3: the default `usec_timeout` of every bounded wait.
inline constexpr uint64_t kUsecTimeout = 100'000;

}  // namespace hardware::amd_evergreen::defs
