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

// BAR0 registers of section 5 of docs/Hardware/Nvidia/NVE0Kepler.md that this unit programs itself. The blocks that wave 1 units own
// (PFIFO and the MMU: NvMemFifo; the falcons: NvFalcon; the display: NvEvo; the VBIOS: NvVbios) keep their constants there. Section 5
// is prose tables with per-unit formulas rather than a companion register table, so these are written out here, each with the section
// that defines it.
#pragma once
#include <stdint.h>

namespace hardware::nv_kepler::reg {

// ---- 5.1 PMC
inline constexpr uint32_t kBoot0 = 0x000000;
inline constexpr uint32_t kBoot1 = 0x000004;
inline constexpr uint32_t kBoot1BigEndian = 0x01000001;      // read when big-endian; written to swap (1.2)
inline constexpr uint32_t kPmcIntr0 = 0x000100;              // + leaf * 4
inline constexpr uint32_t kPmcIntrEn0 = 0x000140;            // + leaf * 4
inline constexpr uint32_t kPmcIntrMask0 = 0x000640;          // + leaf * 4
inline constexpr uint32_t kPmcEnable = 0x000200;
inline constexpr uint32_t kPmcPbdmaEnable = 0x000204;
inline constexpr uint32_t kPmcUnk260 = 0x000260;
inline constexpr uint32_t kPmcLtcIntr = 0x00017c;            // bit per LTC (5.7)

// Table 5.1a.
inline constexpr uint32_t kIntrPfifo = 0x00000100;
inline constexpr uint32_t kIntrPgraph = 0x00001000;
inline constexpr uint32_t kIntrPfbLow = 0x00002000;
inline constexpr uint32_t kIntrPtherm = 0x00040000;
inline constexpr uint32_t kIntrPtimer = 0x00100000;
inline constexpr uint32_t kIntrGpio = 0x00200000;
inline constexpr uint32_t kIntrPmu = 0x01000000;
inline constexpr uint32_t kIntrLtc = 0x02000000;
inline constexpr uint32_t kIntrPdisp = 0x04000000;
inline constexpr uint32_t kIntrPfbHigh = 0x08000000;
inline constexpr uint32_t kIntrPbus = 0x10000000;
inline constexpr uint32_t kIntrPrivRing = 0x40000000;

// 15.6: the fixed PMC_ENABLE bits (other engines take theirs from PTOP).
inline constexpr uint32_t kEnablePfifo = 0x00000100;
inline constexpr uint32_t kEnablePgraph = 0x00001000;
inline constexpr uint32_t kEnablePmu = 0x00002000;

// ---- 5.2 PBUS, PTIMER
inline constexpr uint32_t kPbusIntr = 0x001100;              // 15.2: PTHERM shutdown writes 0x00010000 here
inline constexpr uint32_t kPtimerIntr0 = 0x009100;
inline constexpr uint32_t kPtimerIntrEn0 = 0x009140;
inline constexpr uint32_t kPtimerNumerator = 0x009200;
inline constexpr uint32_t kPtimerDenominator = 0x009210;
inline constexpr uint32_t kPtimerClockSource = 0x009220;
inline constexpr uint32_t kPtimerTime0 = 0x009400;
inline constexpr uint32_t kPtimerTime1 = 0x009410;
inline constexpr uint32_t kPtimerAlarm0 = 0x009420;

// ---- 5.4 PFIFO (only what PGRAPH idle needs; the rest is NvMemFifo's)
inline constexpr uint32_t kFifoEngineStatus = 0x002640;      // + engine * 8, table 5.4a
inline constexpr uint32_t kEngineStatusCtxswInProgress = 1u << 15;

// ---- 5.5 PGRAPH
inline constexpr uint32_t kGrIntr = 0x400100;
inline constexpr uint32_t kGrTrap = 0x400108;
inline constexpr uint32_t kGrDataError = 0x400110;
inline constexpr uint32_t kGrTrapGpc = 0x400118;
inline constexpr uint32_t kGrIntrEn = 0x40013c;
inline constexpr uint32_t kGrIcmdAddress = 0x400200;
inline constexpr uint32_t kGrIcmdData = 0x400204;
inline constexpr uint32_t kGrIcmdControl = 0x400208;
inline constexpr uint32_t kGrFifoAccess = 0x400500;
inline constexpr uint32_t kGrFifoAccessOn = 0x00010001;
inline constexpr uint32_t kGrBusy = 0x40060c;                // bit 0: hub front end busy
inline constexpr uint32_t kGrStatus = 0x400700;              // bit 0 busy, bit 2 ICMD busy
inline constexpr uint32_t kGrStatusIcmdBusy = 1u << 2;
inline constexpr uint32_t kGrTrappedAddress = 0x400704;
inline constexpr uint32_t kGrTrappedData = 0x400708;
inline constexpr uint32_t kGrSubchannelClass = 0x404200;     // + subchannel * 4
inline constexpr uint32_t kGrCtxswIdleTimeout = 0x404154;
inline constexpr uint32_t kGrCtxswControl = 0x404170;
inline constexpr uint32_t kGrMthdAddress = 0x404488;
inline constexpr uint32_t kGrMthdData = 0x40448c;
inline constexpr uint32_t kGrSccRamInit = 0x40802c;
inline constexpr uint32_t kGrUnitCounts = 0x409604;          // bits 4:0 GPCs, bits 20:16 ROPs
inline constexpr uint32_t kGrFecsReset = 0x409614;
inline constexpr uint32_t kGrFecsMailboxStatus = 0x409814;
inline constexpr uint32_t kGrFecsMethodClass = 0x409808;
inline constexpr uint32_t kGrFecsMethodAddress = 0x40980c;
inline constexpr uint32_t kGrFecsMethodData = 0x409810;
inline constexpr uint32_t kGrCurrentChannel = 0x409b00;      // bits 27:0 instance >> 12
inline constexpr uint32_t kGrFecsExceptionEnable = 0x409c14;
inline constexpr uint32_t kGrFecsExceptionStatus = 0x409c18;
inline constexpr uint32_t kGrFecsExceptionAck = 0x409c20;
inline constexpr uint32_t kGrFecsExceptionConfig = 0x409c24;
inline constexpr uint32_t kGrZbcColorDs = 0x405804;          // 4 words
inline constexpr uint32_t kGrZbcColorFormat = 0x405814;
inline constexpr uint32_t kGrZbcDepth = 0x405818;
inline constexpr uint32_t kGrZbcDepthFormat = 0x40581c;
inline constexpr uint32_t kGrZbcIndex = 0x405820;
inline constexpr uint32_t kGrZbcTrigger = 0x405824;          // 4 colour, 5 depth
inline constexpr uint32_t kFbMmuActiveLtcs = 0x100800;       // copied into 0x4188ac (7.5 step 8)

// ---- 15.5 clock gating
inline constexpr uint32_t kThermEngineGating = 0x020200;     // + engine offset
inline constexpr uint32_t kThermFecsIdleFilter = 0x020288;
inline constexpr uint32_t kThermHubmmuIdleFilter = 0x02028c;

// ---- 14.2 PBUS (the layout of NVC0Fermi.md 14.9)
inline constexpr uint32_t kPbusIntrEn = 0x001140;
inline constexpr uint32_t kPbusFaultAddress = 0x009084;
inline constexpr uint32_t kPbusFaultData = 0x009088;

// ---- 1.2 strap, 5.8 posting
inline constexpr uint32_t kStrap = 0x101000;

// ---- 5.7 FB and LTC
inline constexpr uint32_t kFbpCount = 0x022438;
inline constexpr uint32_t kFbpaCount = 0x02243c;
inline constexpr uint32_t kFbpDisable = 0x022554;
inline constexpr uint32_t kMmuControl = 0x100c80;
inline constexpr uint32_t kMmuControl64kBigPages = 1u << 0;
inline constexpr uint32_t kMmuControl16TagBits = 1u << 12;
inline constexpr uint32_t kLtcCount = 0x17e000;
inline constexpr uint32_t kLtcBigPage = 0x17e8c0;            // bit 1: 128 KiB big pages
inline constexpr uint32_t kLtcCbcCtrl = 0x17e8c8;            // 0x4 clears the tag range
inline constexpr uint32_t kLtcCbcClearFirst = 0x17e8cc;
inline constexpr uint32_t kLtcCbcClearLast = 0x17e8d0;
inline constexpr uint32_t kLtcTagBase = 0x17e8d4;
inline constexpr uint32_t kLtcCount2 = 0x17e8d8;
inline constexpr uint32_t kLtcSlices = 0x17e8dc;             // bits 31:28
inline constexpr uint32_t kLtcZbcIndex = 0x17ea44;
inline constexpr uint32_t kLtcZbcColor = 0x17ea48;           // 4 words
inline constexpr uint32_t kLtcZbcDepth = 0x17ea58;
inline constexpr uint32_t kLtcCbcBusy = 0x1410c8;            // + c * 0x2000 + s * 0x400
inline constexpr uint32_t kLtsIntr = 0x141020;               // + c * 0x2000 + s * 0x400
inline constexpr uint32_t kLtcStride = 0x2000;
inline constexpr uint32_t kLtsStride = 0x400;
inline constexpr uint32_t kL2Invalidate = 0x070004;
inline constexpr uint32_t kL2Flush = 0x070010;

// ---- 5.8 PRIV ring, PCIe, GPIO, I2C/AUX
inline constexpr uint32_t kPrivRingIntr0 = 0x120058;
inline constexpr uint32_t kPrivRingIntr1 = 0x12005c;
inline constexpr uint32_t kPrivRingCommand = 0x12004c;
inline constexpr uint32_t kPrivRingHubStations = 0x120070;
inline constexpr uint32_t kPrivRingRopStations = 0x120074;
inline constexpr uint32_t kPrivRingGpcStations = 0x120078;
inline constexpr uint32_t kPrivHubError = 0x122120;          // + i * 0x800: +0 address, +4 data, +8 status
inline constexpr uint32_t kPrivRopError = 0x124120;
inline constexpr uint32_t kPrivGpcError = 0x128120;
inline constexpr uint32_t kPrivStationStride = 0x800;
inline constexpr uint32_t kFuseSpeedoControl = 0x122634;
inline constexpr uint32_t kPciMirror = 0x088000;             // + PCI configuration offset
inline constexpr uint32_t kPcieLinkControl = 0x08c040;
inline constexpr uint32_t kPcieSpeedCapability = 0x08c1c0;
inline constexpr uint32_t kPostState = 0x02240c;             // bit 1: set by the VBIOS init scripts
inline constexpr uint32_t kPcieVersion = 0x02241c;           // bit 0 version 2+, bit 7 full speed advertised

// ---- 15.2 fuses and thermal
inline constexpr uint32_t kFuseWindow = 0x021100;            // + fuse offset
inline constexpr uint32_t kFuseEnableA = 0x022400;           // bit 11
inline constexpr uint32_t kFuseEnableB = 0x021000;           // bit 0
inline constexpr uint32_t kFuseTemperatureValid = 0x1a8;
inline constexpr uint32_t kFuseSpeedo = 0x3a8;
inline constexpr uint32_t kFusePgob = 0x31c;
inline constexpr uint32_t kThermSensorA = 0x020008;
inline constexpr uint32_t kThermSensorB = 0x02000c;
inline constexpr uint32_t kThermTemperature = 0x020400;
inline constexpr uint32_t kThermCtrl0 = 0x020000;
inline constexpr uint32_t kThermIntr = 0x020100;

}  // namespace hardware::nv_kepler::reg
