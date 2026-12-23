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

// BAR0 registers of the Fermi master-control units, from the summary maps of docs/Hardware/Nvidia/NVC0Fermi.md section 5 and the unit
// sections that give their fields (4.2, 7.2-7.4, 9.7, 14.6-14.10, 15.1). The maps in the document are short prose tables, not a
// companion file, so they are written here by hand with the section next to each group.
#pragma once
#include <stdint.h>

namespace hardware::nv_fermi::reg {

// ---- PMC (5.1, 14.1, 15.1) ----
inline constexpr uint32_t kBoot0 = 0x000000;
inline constexpr uint32_t kBoot1 = 0x000004;
inline constexpr uint32_t kPmcIntr0 = 0x000100;          // stall status
inline constexpr uint32_t kPmcIntr1 = 0x000104;          // non-stall status
inline constexpr uint32_t kPmcIntrEn0 = 0x000140;        // 1 arms the stall tree to the host
inline constexpr uint32_t kPmcIntrEn1 = 0x000144;
inline constexpr uint32_t kPmcIntrPmfb = 0x00017c;       // one bit per LTC (memory partition) with an interrupt pending
inline constexpr uint32_t kPmcIntrPbfb = 0x000180;
inline constexpr uint32_t kPmcEnable = 0x000200;
inline constexpr uint32_t kPmcPbdmaEnable = 0x000204;
inline constexpr uint32_t kPmcFirmwareGate = 0x000260;   // 0 before, 1 after firmware loads and golden-context generation (function unknown)
inline constexpr uint32_t kPmcIntrMask0 = 0x000640;      // per-unit stall enables
inline constexpr uint32_t kPmcIntrMask1 = 0x000644;      // per-unit non-stall enables

// PMC_BOOT_0 fields (1.2).
inline constexpr uint32_t kBoot0ChipsetMask = 0x1ff00000;
inline constexpr uint32_t kBoot0ChipsetShift = 20;
inline constexpr uint32_t kBoot0ValidMask = 0x1f000000;
inline constexpr uint32_t kBoot0RevisionMask = 0x000000ff;
inline constexpr uint32_t kBoot1BigEndian = 0x01000001;

// ---- PBUS, PTIMER, FUSE, PRIVRING (5.2, 7.3, 7.4, 14.8-14.10) ----
inline constexpr uint32_t kPbusIntr = 0x001100;
inline constexpr uint32_t kPbusIntrEn = 0x001140;
inline constexpr uint32_t kPbusIntrMmioFaults = 0x0000000e;   // bits 1-3: no response, PRIVRING error, timeout
inline constexpr uint32_t kMmioFaultAddress = 0x009084;       // bits 23:2 address, bit 1 write
inline constexpr uint32_t kMmioFaultData = 0x009088;

inline constexpr uint32_t kPtimerIntr = 0x009100;
inline constexpr uint32_t kPtimerIntrEn = 0x009140;
inline constexpr uint32_t kPtimerNumerator = 0x009200;
inline constexpr uint32_t kPtimerDenominator = 0x009210;
inline constexpr uint32_t kPtimerInputMultiplier = 0x009220;  // multiplier minus one
inline constexpr uint32_t kPtimerTime0 = 0x009400;
inline constexpr uint32_t kPtimerTime1 = 0x009410;
inline constexpr uint32_t kPtimerAlarm = 0x009420;

inline constexpr uint32_t kFuseControl = 0x021000;
inline constexpr uint32_t kFuseWords = 0x021100;
inline constexpr uint32_t kFuseGate = 0x022400;
inline constexpr uint32_t kDevinitDone = 0x02240c;            // bit 1: DEVINIT (POST) has run
inline constexpr uint32_t kPcieControl = 0x02241c;            // bit 0 version, bit 7 full speed advertised
inline constexpr uint32_t kMaxGpcCount = 0x022430;
inline constexpr uint32_t kMaxTpcPerGpc = 0x022434;
inline constexpr uint32_t kFbpCount = 0x022438;
inline constexpr uint32_t kFbpaCount = 0x02243c;
inline constexpr uint32_t kEngineFuses = 0x022500;
inline constexpr uint32_t kFbpDisable = 0x022554;

inline constexpr uint32_t kPrivringCommand = 0x121c4c;
inline constexpr uint32_t kPrivringIntr0 = 0x121c58;
inline constexpr uint32_t kPrivringIntr1 = 0x121c5c;
inline constexpr uint32_t kPrivringHubCount = 0x121c70;
inline constexpr uint32_t kPrivringRopCount = 0x121c74;
inline constexpr uint32_t kPrivringGpcCount = 0x121c78;
inline constexpr uint32_t kPrivringHubRecord = 0x122120;      // + i * 0x400: address, +4 data, +8 status
inline constexpr uint32_t kPrivringRopRecord = 0x124120;
inline constexpr uint32_t kPrivringGpcRecord = 0x128120;
inline constexpr uint32_t kPrivringRecordStride = 0x400;

// ---- Straps (1.3, 9.6) ----
inline constexpr uint32_t kStraps = 0x101000;

// ---- PCI configuration mirror (4.2) ----
inline constexpr uint32_t kPciMirror = 0x088000;
inline constexpr uint32_t kPciMirrorBytes = 0x1000;

// ---- GPIO and AUX interrupts (14.7) ----
inline constexpr uint32_t kGpioIntrEnLow = 0x00e050;
inline constexpr uint32_t kGpioIntrLow = 0x00e054;
inline constexpr uint32_t kAuxIntrEn = 0x00e068;
inline constexpr uint32_t kAuxIntr = 0x00e06c;
inline constexpr uint32_t kGpioIntrEnHigh = 0x00e070;
inline constexpr uint32_t kGpioIntrHigh = 0x00e074;

// ---- LTC (9.7, 14.6) ----
inline constexpr uint32_t kLtcSlicesPerLtc = 0x17e8dc;        // bits 31:28
inline constexpr uint32_t kLtcSliceBase = 0x141000;           // + ltc * 0x2000 + slice * 0x400
inline constexpr uint32_t kLtcStride = 0x2000;
inline constexpr uint32_t kLtcSliceStride = 0x400;
inline constexpr uint32_t kLtcSliceIntr = 0x020;              // offset in a slice

// ---- PMC unit bits (14.1 interrupts, 15.1 enables) ----
inline constexpr uint32_t kIntrMsppp = 1u << 0;
inline constexpr uint32_t kIntrCe0 = 1u << 5;
inline constexpr uint32_t kIntrCe1 = 1u << 6;
inline constexpr uint32_t kIntrPfifo = 1u << 8;
inline constexpr uint32_t kIntrPgraph = 1u << 12;
inline constexpr uint32_t kIntrPbfb = 1u << 13;
inline constexpr uint32_t kIntrMsvld = 1u << 15;
inline constexpr uint32_t kIntrMspdec = 1u << 17;
inline constexpr uint32_t kIntrPtherm = 1u << 18;
inline constexpr uint32_t kIntrPtimer = 1u << 20;
inline constexpr uint32_t kIntrGpioI2c = 1u << 21;
inline constexpr uint32_t kIntrPmu = 1u << 24;
inline constexpr uint32_t kIntrLtc = 1u << 25;
inline constexpr uint32_t kIntrPdisp = 1u << 26;
inline constexpr uint32_t kIntrPffb = 1u << 27;
inline constexpr uint32_t kIntrPbus = 1u << 28;
inline constexpr uint32_t kIntrPrivring = 1u << 30;

inline constexpr uint32_t kEnableMsppp = 1u << 1;
inline constexpr uint32_t kEnableCe0 = 1u << 6;
inline constexpr uint32_t kEnableCe1 = 1u << 7;
inline constexpr uint32_t kEnablePfifo = 1u << 8;
inline constexpr uint32_t kEnablePgraph = 1u << 12;
inline constexpr uint32_t kEnablePmu = 1u << 13;
inline constexpr uint32_t kEnableMsvld = 1u << 15;
inline constexpr uint32_t kEnableMspdec = 1u << 17;

}  // namespace hardware::nv_fermi::reg
