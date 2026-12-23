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

// BAR0 offsets of docs/Hardware/Nvidia/NV30NV40.md section 5 that the unit's own code uses (the PFIFO, RAMHT, DMA-object, display and
// VBIOS registers are the wave 1 units' and stay in their headers). Names follow the document's tables. All registers are 32 bits wide
// unless the comment says otherwise.
#pragma once
#include <stdint.h>

namespace hardware::nv_nv30::reg {

// ---- PMC (section 5) ----
inline constexpr uint32_t kBoot0 = 0x000000;            // [28:20] chipset, [7:0] revision
inline constexpr uint32_t kBoot1 = 0x000004;            // MMIO endian switch: 0 little-endian, 0x01000001 swap
inline constexpr uint32_t kBoot1Swap = 0x01000001;
inline constexpr uint32_t kPmcIntr = 0x000100;
inline constexpr uint32_t kPmcIntrEn = 0x000140;
inline constexpr uint32_t kPmcIntrLine = 0x000160;
inline constexpr uint32_t kPmcEnable = 0x000200;
inline constexpr uint32_t kPmcVramHideLow = 0x000300;
inline constexpr uint32_t kPmcVramHideHigh = 0x000304;

// PMC INTR bits.
inline constexpr uint32_t kIntrPvpe = 0x00000001;      // PMPEG
inline constexpr uint32_t kIntrPmedia = 0x00000010;
inline constexpr uint32_t kIntrPfifo = 0x00000100;
inline constexpr uint32_t kIntrPgraph = 0x00001000;
inline constexpr uint32_t kIntrPvideo = 0x00010000;
inline constexpr uint32_t kIntrPtimer = 0x00100000;
inline constexpr uint32_t kIntrPcrtc0 = 0x01000000;
inline constexpr uint32_t kIntrPcrtc1 = 0x02000000;
inline constexpr uint32_t kIntrPbus = 0x10000000;
inline constexpr uint32_t kIntrSoftware = 0x80000000;

// PMC ENABLE bits (writing 0 holds the unit in reset).
inline constexpr uint32_t kEnableI2c = 1u << 0;
inline constexpr uint32_t kEnablePmpeg = 1u << 1;
inline constexpr uint32_t kEnablePmedia = 1u << 4;
inline constexpr uint32_t kEnablePfifo = 1u << 8;
inline constexpr uint32_t kEnablePgraph = 1u << 12;
inline constexpr uint32_t kEnablePtimer = 1u << 16;
inline constexpr uint32_t kEnablePfb = 1u << 20;
inline constexpr uint32_t kEnableAgpReset = 0x00011100;   // section 4: PFIFO, PGRAPH, PTIMER

// ---- PBUS (section 5) ----
inline constexpr uint32_t kPbusDebug1 = 0x001084;
inline constexpr uint32_t kPbusPwm0 = 0x0010f0;
inline constexpr uint32_t kPbusDebug6 = 0x001098;
inline constexpr uint32_t kPbusIntr = 0x001100;
inline constexpr uint32_t kPbusGpioIntr = 0x001104;
inline constexpr uint32_t kPbusIntrEn = 0x001140;
inline constexpr uint32_t kPbusGpioIntrEn = 0x001144;
inline constexpr uint32_t kPbusPeepholeWCtrl = 0x00155c;
inline constexpr uint32_t kPbusPeepholeWAddr = 0x001560;
inline constexpr uint32_t kPbusPeepholeWData = 0x001564;
inline constexpr uint32_t kPbusPeepholeRwAddr = 0x001570;
inline constexpr uint32_t kPbusPeepholeRwData = 0x001574;
inline constexpr uint32_t kPbusHwUnits = 0x001540;      // [7:0] pixel units, [15:8] vertex units (Curie)
inline constexpr uint32_t kPbusHwsqEvents = 0x001578;
inline constexpr uint32_t kPbusPowerCtrl1 = 0x001584;
inline constexpr uint32_t kPbusPowerCtrl2 = 0x001588;
inline constexpr uint32_t kPbusPowerCtrl4 = 0x001590;
inline constexpr uint32_t kPbusThermCfg0 = 0x0015b0;
inline constexpr uint32_t kPbusThermStatus = 0x0015b4;
inline constexpr uint32_t kPbusThermCfg1 = 0x0015b8;
inline constexpr uint32_t kPbusThermRange = 0x0015bc;
inline constexpr uint32_t kPbusPwm1Duty = 0x0015f4;
inline constexpr uint32_t kPbusPwm1Period = 0x0015f8;
inline constexpr uint32_t kHostMemWindow = 0x001700;    // 0x001700-0x00170c, TurboCache host-memory window (NV44 class)
inline constexpr uint32_t kRomShadowEnable = 0x001850;  // PCI configuration word 0x50 through the NV3x mirror (section 7 step 4)
inline constexpr uint32_t kVgaEnable = 0x001854;
inline constexpr uint32_t kMmioFaultAddr = 0x009084;    // NV41+: bit 1 write, bits 23:2 address
inline constexpr uint32_t kMmioFaultData = 0x009088;

// PBUS INTR bits.
inline constexpr uint32_t kPbusBusError = 1u << 0;
inline constexpr uint32_t kPbusOriginalGpioRise = 1u << 4;
inline constexpr uint32_t kPbusOriginalGpioFall = 1u << 8;
inline constexpr uint32_t kPbusMmioFault = 1u << 3;
inline constexpr uint32_t kPbusPeepholeMismatch = 1u << 12;
inline constexpr uint32_t kPbusThermAlarm = 1u << 16;
inline constexpr uint32_t kPbusThermLow = 1u << 17;
inline constexpr uint32_t kPbusThermHigh = 1u << 18;
inline constexpr uint32_t kPbusThermBits = 0x00070000;
inline constexpr uint32_t kPbusIntrEnOriginal = 0x00000111;   // section 5, INTR_EN at init
inline constexpr uint32_t kPbusIntrEnNewer = 0x00070008;

// ---- PTIMER (section 5) ----
inline constexpr uint32_t kTimerIntr = 0x009100;
inline constexpr uint32_t kTimerIntrEn = 0x009140;
inline constexpr uint32_t kTimerNumerator = 0x009200;
inline constexpr uint32_t kTimerDenominator = 0x009210;
inline constexpr uint32_t kTimerClockSource = 0x009220;
inline constexpr uint32_t kTimerTime0 = 0x009400;
inline constexpr uint32_t kTimerTime1 = 0x009410;
inline constexpr uint32_t kTimerAlarm0 = 0x009420;

// ---- PFB (section 5) ----
inline constexpr uint32_t kPfbCfg0 = 0x100200;
inline constexpr uint32_t kPfbCfg1 = 0x100204;
inline constexpr uint32_t kPfbVramSize = 0x10020c;      // & 0xff000000 = bytes
inline constexpr uint32_t kPfbRefCtrl = 0x100210;
inline constexpr uint32_t kPfbTimingSetA = 0x10037c;    // NV30/31/35 timing words: + 0xc*s + 4*j (j < 3)
inline constexpr uint32_t kPfbTimingSetB = 0x1003ac;    // + 8*s + 4*j (j < 2)
inline constexpr uint32_t kPfbTimingInput = 0x1003d0;
inline constexpr uint32_t kPfbTimingBias = 0x00122c;    // + 0x10*k + 4*j (NV31, NV35)
inline constexpr uint32_t kPfbNv40Unknown33c = 0x10033c;
inline constexpr uint32_t kPfbGartControl = 0x100800;
inline constexpr uint32_t kPfbNv44GartControl850 = 0x100850;
inline constexpr uint32_t kPfbPrecharge = 0x1002d4;
inline constexpr uint32_t kPfbRefresh = 0x1002d0;
inline constexpr uint32_t kPfbSelfRefresh = 0x1002dc;

// ---- PEXTDEV (section 1) ----
inline constexpr uint32_t kPextdevBoot0 = 0x101000;
inline constexpr uint32_t kCrystalMask = 0x00400040;

}  // namespace hardware::nv_nv30::reg
