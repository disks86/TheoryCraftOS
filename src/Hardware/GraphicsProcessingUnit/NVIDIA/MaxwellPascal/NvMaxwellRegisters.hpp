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

// BAR0 registers of Maxwell and Pascal that this unit programs itself (docs/Hardware/Nvidia/MaxwellPascal.md section 5 and the sequences
// of sections 7, 9, 11, 14, 15). The section's tables are prose tables in the main document, not companion tables, so the constants are
// written here, each with the section it comes from. Registers that a wave 1 unit programs (falcons, PFIFO, the MMU, the display) are
// taken from that unit's headers instead.
#pragma once
#include <stdint.h>

namespace hardware::nv_maxwell::reg {

// ---- 5.1 PMC ----
inline constexpr uint32_t kPmcBoot0 = 0x000000;
inline constexpr uint32_t kPmcIntr = 0x000100;        // + 4 * leaf
inline constexpr uint32_t kPmcIntrMode = 0x000120;    // Pascal, + 4 * leaf
inline constexpr uint32_t kPmcIntrEn = 0x000140;      // GK20A-style arm (bit 0); Pascal: read-only view
inline constexpr uint32_t kPmcIntrEnSet = 0x000160;   // Pascal, + 4 * leaf
inline constexpr uint32_t kPmcIntrEnClear = 0x000180; // Pascal, + 4 * leaf
inline constexpr uint32_t kPmcIntrSw = 0x0001a0;      // Pascal, + 4 * leaf
inline constexpr uint32_t kPmcEnable = 0x000200;
inline constexpr uint32_t kPmcPbdmaEnable = 0x000204;
inline constexpr uint32_t kPmcElpgEnable = 0x00020c;  // GP10B
inline constexpr uint32_t kPmcIntrMask = 0x000640;    // GK20A-style per-bit allow mask, + 4 * leaf
inline constexpr uint32_t kPmcIntrLtcMaxwell = 0x00017c, kPmcIntrLtcPascal = 0x0001c0;
inline constexpr uint32_t kPmcIntrFbpaMaxwell = 0x000180, kPmcIntrFbpaPascal = 0x0001d0;

// PMC_INTR bits (5.1).
inline constexpr uint32_t kIntrPfifo = 0x00000100, kIntrReplayableFault = 0x00000200, kIntrGr = 0x00001000, kIntrSec2Pascal = 0x00008000;
inline constexpr uint32_t kIntrTherm = 0x00040000, kIntrPtimer = 0x00100000, kIntrGpioI2c = 0x00200000, kIntrPmu = 0x01000000;
inline constexpr uint32_t kIntrLtc = 0x02000000, kIntrDisp = 0x04000000, kIntrPfb = 0x08002000, kIntrPbus = 0x10000000;
inline constexpr uint32_t kIntrPrivring = 0x40000000, kIntrSoftware = 0x80000000;
// Bits with dedicated handlers and the "every other PTOP-listed engine" masks of nouveau (5.1), per scheme.
inline constexpr uint32_t kIntrDedicatedMaxwell = 0x00001000, kIntrEnginesMaxwell = 0xffffefff;
inline constexpr uint32_t kIntrDedicatedPascal = 0x00009000, kIntrEnginesPascal = 0xffff6fff;

// PMC_ENABLE bits of fixed units (5.1, 7.3).
inline constexpr uint32_t kEnablePrivring = 0x00000020, kEnablePfifo = 0x00000100, kEnableGr = 0x00001000, kEnablePmu = 0x00002000;

// ---- 4 PCI configuration mirror ----
inline constexpr uint32_t kPciMirror = 0x088000;
inline constexpr uint32_t kMsiRearmByte = 0x088068;    // GM107..GM206: write 0xff
inline constexpr uint32_t kMsiRearmDword = 0x088704;   // GP100..GP108: write 0
inline constexpr uint32_t kPcieLinkSpeed = 0x08c1c0;   // bits 17:16 current speed (GM107..GM206)

// ---- 5.2 PBUS and host flushes ----
inline constexpr uint32_t kBar1Block = 0x001704, kBarBindStatus = 0x001710, kBar2Block = 0x001714, kBarFaultFlush = 0x001718;
inline constexpr uint32_t kFlush = 0x070000, kL2Invalidate = 0x070004, kL2FlushDirty = 0x070010;

// ---- 5.4 Privring ----
inline constexpr uint32_t kRingCommandData = 0x120048, kRingCommand = 0x12004c, kRingStartResults = 0x120050;
inline constexpr uint32_t kRingIntrStatus0 = 0x120058, kRingIntrStatus1 = 0x12005c, kRingGlobalControl = 0x120060;
inline constexpr uint32_t kRingEnumLtc = 0x12006c, kRingEnumHub = 0x120070, kRingEnumFbp = 0x120074, kRingEnumGpc = 0x120078;
inline constexpr uint32_t kRingMasterCg1 = 0x1200a8;
inline constexpr uint32_t kRingHubStationError = 0x122120, kRingFbpStationError = 0x124120, kRingGpcStationError = 0x128120;
inline constexpr uint32_t kRingStationStride = 0x800;
inline constexpr uint32_t kRingSysDecodeConfig = 0x122204;
inline constexpr uint32_t kRingSysMasterConfig = 0x122300, kRingFbpMasterConfig = 0x124300, kRingGpcMasterConfig = 0x128300;
inline constexpr uint32_t kTrimSysGpc2clkOut = 0x137250;
inline constexpr uint32_t kPtimerPriTimeout = 0x009080, kPtimerPriTimeoutSave0 = 0x009084, kPtimerPriTimeoutSave1 = 0x009088;
inline constexpr uint32_t kPtimerPriTimeoutFecsErrcode = 0x00908c;
// Ring commands (5.4).
inline constexpr uint32_t kRingCmdAckInterrupt = 2, kRingCmdEnumerateAndStart = 4;

// ---- 5.5 PFB, MMU control ----
inline constexpr uint32_t kFbActiveLtcs = 0x100800, kFbLtcConfig = 0x100804;
inline constexpr uint32_t kFbMmuCtrl = 0x100c80;
inline constexpr uint32_t kFbMixedMemDensity = 0x00000010;   // bit 4 of 0x100800 (gp100-fbpa.txt)

// ---- 5.5 VRAM partitions (also used for the GM107 LTC count) ----
inline constexpr uint32_t kTopFbpCount = 0x022438, kTopFbpaCount = 0x02243c, kTopLtcsPerFbp = 0x022450, kTopFbpasPerFbp = 0x022458;
inline constexpr uint32_t kFuseFbpaDisable = 0x021c14, kFuseFbpDisable = 0x021d38, kFuseLtcDisable = 0x021d70;

// ---- 5.6 LTC ----
inline constexpr uint32_t kLtcBase = 0x140000, kLtcStride = 0x2000, kLtcSliceStride = 0x200;
inline constexpr uint32_t kLtcSliceIntr = 0x14040c;     // + LTC/slice offset
inline constexpr uint32_t kLtcSliceCbcStatus = 0x14046c;  // + LTC/slice offset; bit 2 busy (per-slice copy of CTRL1)
inline constexpr uint32_t kLtcTstgInfo1 = 0x14058c;
inline constexpr uint32_t kLtcCount10b = 0x17e000;        // GP10B
inline constexpr uint32_t kLtcZbcStencil = 0x17e204;      // GP102+
inline constexpr uint32_t kLtcBigPage = 0x17e264;         // bit 1: 128 KiB big pages (GM107)
inline constexpr uint32_t kLtcCbcCtrl1 = 0x17e26c, kLtcCbcCtrl2 = 0x17e270, kLtcCbcCtrl3 = 0x17e274;
inline constexpr uint32_t kLtcCbcBase = 0x17e278, kLtcCount = 0x17e27c, kLtcCbcParam = 0x17e280, kLtcCbcParam2 = 0x17e3f4;
inline constexpr uint32_t kLtcZbcIndex = 0x17e338, kLtcZbcColor = 0x17e33c, kLtcZbcDepth = 0x17e34c;
inline constexpr uint32_t kLtcSmmuStreamId = 0x160000;    // GP10B
inline constexpr uint32_t kCbcClean = 0x1, kCbcInvalidate = 0x2, kCbcClear = 0x4;

// ---- 15 Thermal, fan (PTHERM at 0x020000, the fan tachometer and the GM107 PWM) ----
inline constexpr uint32_t kThermIntrEnable = 0x020000, kThermSensorCtrl0 = 0x020008, kThermSensorCtrl1 = 0x02000c;
inline constexpr uint32_t kThermIntrStatus = 0x020100, kThermConfig2 = 0x020130, kThermClkSlowdown = 0x020160;   // + 4 * clock
inline constexpr uint32_t kThermGateCtrl = 0x020200;                                  // + 4 * PFIFO engine ID
inline constexpr uint32_t kThermFecsIdleFilter = 0x020288, kThermHubmmuIdleFilter = 0x02028c;
inline constexpr uint32_t kThermGradStepping0 = 0x0202c0, kThermGradStepping1 = 0x0202c4, kThermGradSteppingTable = 0x0202c8;  // + 4*i
inline constexpr uint32_t kThermClkTiming0 = 0x0203c0;
inline constexpr uint32_t kThermTempMaxwell = 0x020400, kThermTsensePascal = 0x020460;
inline constexpr uint32_t kThermEvtExtTherm = 0x020700;                               // + 4 * event, events 0..2
inline constexpr uint32_t kThermUseA = 0x020798;
inline constexpr uint32_t kFuseSensorCalibrated = 0x0212a8;                           // fuse word 0x1a8 (0x021100 + 0x1a8)
inline constexpr uint32_t kPbusIntr = 0x001100, kPbusIntrTherm = 0x00010000;
inline constexpr uint32_t kFanTachCtrl = 0x00e720, kFanTachPeriod = 0x00e724, kFanTachCount = 0x00e728, kFanTachGpio = 0x00d79c;
inline constexpr uint32_t kFanPwmDividerSet = 0x10eb10, kFanPwmDutySet = 0x10eb14;   // GM107
inline constexpr uint32_t kFanPwmDivider = 0x10eb20, kFanPwmDuty = 0x10eb24;         // GM107, read

// ---- 13.1 Copy engine interrupts ----
inline constexpr uint32_t kCeMaxwellMask = 0x104904, kCeMaxwellStatus = 0x104908, kCeMaxwellLaunchError = 0x104f14, kCeMaxwellStride = 0x1000;
inline constexpr uint32_t kCePascalMask = 0x10440c, kCePascalStatus = 0x104410, kCePascalLaunchError = 0x104418, kCePascalStride = 0x80;

// ---- 5.9 PGRAPH topology ----
inline constexpr uint32_t kGrFecsGpcCount = 0x409604;     // bits 4:0 GPCs, bits 20:16 ROPs (GM107)
inline constexpr uint32_t kGrGpcTpcCount = 0x502608;      // + 0x8000 * gpc
inline constexpr uint32_t kGrGpcPpcTpcMask = 0x500c30;    // + 0x8000 * gpc + 4 * ppc
inline constexpr uint32_t kGrGpcPesMask = 0x500c50;       // + 0x8000 * gpc, GP102+
inline constexpr uint32_t kGrGpcStride = 0x8000;

// ---- 5.9 PGRAPH ports and status (11.1, 11.4, 11.5) ----
inline constexpr uint32_t kGrBundleAddress = 0x400200, kGrBundleData = 0x400204, kGrBundleMode = 0x400208, kGrBundleDataHigh = 0x40020c;
inline constexpr uint32_t kGrBundleModeEnter = 0x80000000;
inline constexpr uint32_t kGrStatus = 0x400700, kGrStatusBundleBusy = 1u << 2;
inline constexpr uint32_t kGrBusy = 0x40060c;
inline constexpr uint32_t kGrMethodDefaultAddress = 0x404488, kGrMethodDefaultData = 0x40448c;
inline constexpr uint32_t kGrGoIdleBundle = 0xe100;
inline constexpr uint32_t kFifoEngineStatus = 0x002640, kFifoEngineStatusStride = 8, kFifoEngineStatusCtxswInProgress = 1u << 15;
// Maxwell ZBC write port (GM107..GM206, GM20B).
inline constexpr uint32_t kGrZbcColorDs = 0x405804, kGrZbcColorFormat = 0x405814, kGrZbcDepthDs = 0x405818, kGrZbcDepthFormat = 0x40581c;
inline constexpr uint32_t kGrZbcIndex = 0x405820, kGrZbcTrigger = 0x405824, kGrZbcTriggerColor = 4, kGrZbcTriggerDepth = 5;
// Pascal ZBC tables in GPC broadcast space (z = index - 1).
inline constexpr uint32_t kGrZbcColorWord[4] = {0x418010, 0x41804c, 0x418088, 0x4180c4};
inline constexpr uint32_t kGrZbcColorFormatPascal = 0x418100, kGrZbcDepthPascal = 0x418110, kGrZbcDepthFormatPascal = 0x41814c;
inline constexpr uint32_t kGrZbcStencilPascal = 0x41815c, kGrZbcStencilFormatPascal = 0x418198;

// ---- 5.8 PFIFO: channels, runlists, preemption, interrupts (10, 14.3, 14.4) ----
inline constexpr uint32_t kFifoIntr = 0x002100, kFifoIntrEnable = 0x002140;
inline constexpr uint32_t kFifoRunlistBase = 0x002270, kFifoRunlistSubmit = 0x002274, kFifoRunlistStatus = 0x002284;   // status + 8 * runlist
inline constexpr uint32_t kFifoRunlistPending = 1u << 20;
inline constexpr uint32_t kFifoBindError = 0x00252c, kFifoSchedError = 0x00254c, kFifoChswError = 0x00256c;
inline constexpr uint32_t kFifoFaultPending = 0x00259c, kFifoPbdmaPending = 0x0025a0;
inline constexpr uint32_t kFifoRunlistFaultClear = 0x00262c, kFifoRunlistBlock = 0x002630, kFifoPreempt = 0x002634;
inline constexpr uint32_t kFifoPreemptTsg = 0x01000000, kFifoPreemptPending = 1u << 20;
inline constexpr uint32_t kFifoFaultUnit = 0x002800, kFifoFaultUnitStride = 0x10;   // + 0 instance >> 12, + 4/8 VA, + 0xc info
inline constexpr uint32_t kFifoRunlistIntr = 0x002a00, kFifoEngineFault = 0x002a30;  // fault/kill trigger + 4 * engine
inline constexpr uint32_t kFifoPbdmaStatus = 0x003080, kFifoPbdmaStatusBusy = 0x0000e000;   // + 4 * pbdma
inline constexpr uint32_t kFifoChannelInstance = 0x800000, kFifoChannelControl = 0x800004, kFifoChannelStride = 8;
inline constexpr uint32_t kFifoChannelBound = 0x80000000u, kFifoChannelEnableSet = 1u << 10, kFifoChannelEnableClear = 1u << 11;
inline constexpr uint32_t kFifoChannelRunlistMask = 0x000f0000u;
inline constexpr uint32_t kPbdmaBase = 0x040000, kPbdmaStride = 0x2000;
inline constexpr uint32_t kPbdmaPbHeader = 0x084, kPbdmaMethod0 = 0x0c0, kPbdmaData0 = 0x0c4, kPbdmaMethodSlotStride = 8;
inline constexpr uint32_t kPbdmaIntr0 = 0x108, kPbdmaIntr0Enable = 0x10c, kPbdmaChannel = 0x120;
inline constexpr uint32_t kPbdmaIntr1 = 0x148, kPbdmaIntr1Enable = 0x14c, kPbdmaHceInfo0 = 0x150, kPbdmaHceInfo1 = 0x154;
inline constexpr uint32_t kBarFaultTouch = 0x001718;

constexpr uint32_t gpc_bcast(uint32_t r) { return 0x418000 + r; }
constexpr uint32_t gpc_unit(uint32_t g, uint32_t r) { return 0x500000 + 0x8000 * g + r; }
constexpr uint32_t ppc_unit(uint32_t g, uint32_t p, uint32_t r) { return 0x503000 + 0x8000 * g + 0x200 * p + r; }
constexpr uint32_t tpc_unit(uint32_t g, uint32_t t, uint32_t r) { return 0x504000 + 0x8000 * g + 0x800 * t + r; }
constexpr uint32_t rop_unit(uint32_t u, uint32_t r) { return 0x410000 + 0x400 * u + r; }
constexpr uint32_t ltc_slice(uint32_t base, uint32_t ltc, uint32_t slice) { return base + kLtcStride * ltc + kLtcSliceStride * slice; }

}  // namespace hardware::nv_maxwell::reg
