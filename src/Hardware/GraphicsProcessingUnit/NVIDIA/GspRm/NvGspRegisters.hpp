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

// The BAR0 registers the GSP-RM boot and run time touch (docs/Hardware/Nvidia/GspRm.md sections 1.2, 4.3 and 5). All offsets are BAR0 byte
// offsets. Falcon registers are given relative to a falcon's base (kFalcon*), so the same constant serves GSP, SEC2 and FSP; the "falcon2"
// (RISC-V and BROM) registers are relative to the falcon base plus kFalcon2.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::nv_gsp::reg {

using Field = driver::RegisterField;

// --- 1.2 identification
inline constexpr uint32_t kBoot0 = 0x000000;
inline constexpr uint32_t kBoot42 = 0x000a00;
inline constexpr Field kBoot42Architecture{24, 6};    // 29:24
inline constexpr Field kBoot42Implementation{20, 4};  // 23:20
inline constexpr Field kBoot42MajorRevision{16, 4};   // 19:16
inline constexpr Field kBoot42MinorRevision{12, 4};   // 15:12
inline constexpr Field kBoot42ChipId{20, 10};         // 29:20, the chip ID of the table in 1.1

// --- falcon bases (3, 4.1)
inline constexpr uint32_t kGspFalcon = 0x110000;
inline constexpr uint32_t kSec2Falcon = 0x840000;
inline constexpr uint32_t kFspFalcon = 0x8f2000;
inline constexpr uint32_t kFalcon2 = 0x1000;   // the RISC-V / falcon2 block follows the falcon block

// --- 5.1 falcon registers (relative to a falcon base)
inline constexpr uint32_t kFalconIrqsclr = 0x004;
inline constexpr uint32_t kFalconIrqstat = 0x008;
inline constexpr uint32_t kFalconIrqmclr = 0x014;
inline constexpr uint32_t kFalconMailbox0 = 0x040;
inline constexpr uint32_t kFalconMailbox1 = 0x044;
inline constexpr uint32_t kFalconOs = 0x080;
inline constexpr uint32_t kFalconRm = 0x084;
inline constexpr uint32_t kFalconHwcfg2 = 0x0f4;
inline constexpr uint32_t kFalconCpuctl = 0x100;
inline constexpr uint32_t kFalconDmactl = 0x10c;
inline constexpr uint32_t kFalconCpuctlAlias = 0x130;
inline constexpr uint32_t kFalconEngine = 0x3c0;
inline constexpr uint32_t kFalconIntrRetrigger0 = 0x3e8;
inline constexpr uint32_t kFalconFbifTranscfg0 = 0x600;   // + 4 x DMA index
inline constexpr uint32_t kFalconFbifCtl = 0x624;
inline constexpr uint32_t kFalconItfen = 0x048;          // Falcon.md 5: 1:0 context / method interface
inline constexpr uint32_t kFalconBootvec = 0x104;        // Falcon.md 5
inline constexpr uint32_t kFalconDmatrfbase = 0x110;     // Falcon.md 6, DMA transfers
inline constexpr uint32_t kFalconDmatrfmoffs = 0x114;
inline constexpr uint32_t kFalconDmatrfcmd = 0x118;
inline constexpr uint32_t kFalconDmatrffboffs = 0x11c;
inline constexpr uint32_t kFalconDmatrfbase1 = 0x128;
inline constexpr uint32_t kFalconImemc = 0x180;          // port 0
inline constexpr uint32_t kFalconImemd = 0x184;
inline constexpr uint32_t kFalconImemt = 0x188;
inline constexpr uint32_t kFalconDmemc = 0x1c0;          // port 0
inline constexpr uint32_t kFalconDmemd = 0x1c4;
inline constexpr uint32_t kFalconEmemc = 0xac0;
inline constexpr uint32_t kFalconEmemd = 0xac4;

inline constexpr uint32_t kIrqSwgen0 = 1u << 6;   // message queue has data
inline constexpr uint32_t kIrqHalt = 1u << 4;

inline constexpr uint32_t kHwcfg2ResetReady = 1u << 31;           // GA102+
inline constexpr uint32_t kHwcfg2RiscvBrLockdown = 1u << 13;      // RISC-V branch-privilege lockdown
inline constexpr uint32_t kHwcfg2MemScrubbing = 1u << 12;
inline constexpr uint32_t kHwcfg2RiscvPresent = 1u << 10;
inline constexpr uint32_t kHwcfg2LockedMask = 0xffffff00u;          // 0xbadf41xx: PRIV target mask still held by FSP (6)
inline constexpr uint32_t kHwcfg2LockedValue = 0xbadf4100u;

inline constexpr uint32_t kCpuctlAliasEnable = 1u << 6;
inline constexpr uint32_t kCpuctlHalted = 1u << 4;
inline constexpr uint32_t kCpuctlStartCpu = 1u << 1;

inline constexpr uint32_t kDmactlSecureStatus = 1u << 7;
inline constexpr Field kDmactlQueueCount{3, 4};
inline constexpr uint32_t kDmactlImemScrubbing = 1u << 2;
inline constexpr uint32_t kDmactlDmemScrubbing = 1u << 1;
inline constexpr uint32_t kDmactlRequireContext = 1u << 0;

inline constexpr uint32_t kEngineReset = 1u << 0;

inline constexpr uint32_t kMemcAutoIncrementWrite = 1u << 24;   // IMEMC/DMEMC
inline constexpr uint32_t kMemcAutoIncrementRead = 1u << 25;
inline constexpr uint32_t kImemcSecure = 1u << 28;
inline constexpr uint32_t kDmatrfcmdQueueFull = 1u << 0;
inline constexpr uint32_t kDmatrfcmdIdle = 1u << 1;
inline constexpr uint32_t kDmatrfcmdSecure = 1u << 2;
inline constexpr uint32_t kDmatrfcmdImem = 1u << 4;
inline constexpr uint32_t kDmatrfcmdSize256 = 6u << 8;          // log2(256) - 2
inline constexpr uint32_t kTranscfgDmaMask = 0x10007;           // Falcon.md 6: bits 2:0 and bit 16
inline constexpr uint32_t kCpuctlStart = 2;

inline constexpr Field kTranscfgTarget{0, 2};      // 0 local FB, 1 coherent sysmem, 2 noncoherent sysmem
inline constexpr Field kTranscfgMemType{2, 1};     // 1 physical
inline constexpr uint32_t kTranscfgCoherentPhysical = 5;   // 8.2.4: target coherent sysmem, memory type physical
inline constexpr uint32_t kFbifCtlAllowPhysNoCtx = 1u << 7;

inline constexpr Field kEmemcOffset{2, 6};
inline constexpr Field kEmemcBlock{8, 8};
inline constexpr uint32_t kEmemcAutoIncrementWrite = 1u << 24;
inline constexpr uint32_t kEmemcAutoIncrementRead = 1u << 25;

// GSP only
inline constexpr uint32_t kGspQueueHead = 0x110c00;   // doorbell: write 0 after placing a command

// --- 5.1 RISC-V and falcon2 registers (relative to the falcon base plus kFalcon2)
inline constexpr uint32_t kRiscvCoreSwitchStatus = 0x240;   // Turing, GA100: bit 0 RISC-V active
inline constexpr uint32_t kRiscvIrqmaskTu102 = 0x2b4;       // Turing, GA100
inline constexpr uint32_t kRiscvIrqdestTu102 = 0x2b8;
inline constexpr uint32_t kRiscvCpuctl = 0x388;             // GA102+: bit 7 active, bit 4 halted
inline constexpr uint32_t kRiscvIrqmaskGa102 = 0x528;       // GA102+
inline constexpr uint32_t kRiscvIrqdestGa102 = 0x52c;
inline constexpr uint32_t kRiscvBcrCtrl = 0x668;            // GA102+
inline constexpr uint32_t kBromParaaddr0 = 0x210;
inline constexpr uint32_t kBromEngidmask = 0x19c;
inline constexpr uint32_t kBromCurrUcodeId = 0x198;
inline constexpr uint32_t kModSel = 0x180;

inline constexpr uint32_t kRiscvCoreSwitchActive = 1u << 0;
inline constexpr uint32_t kRiscvCpuctlActive = 1u << 7;
inline constexpr uint32_t kRiscvCpuctlHalted = 1u << 4;
inline constexpr uint32_t kBcrCtrlValid = 1u << 0;
inline constexpr uint32_t kBcrCtrlCoreSelectRiscv = 1u << 4;
inline constexpr uint32_t kBcrCtrlBranchFetch = 1u << 8;
inline constexpr uint32_t kBcrCtrlRiscvBoot = 0x111;        // RISC-V, fetch, valid (16)
inline constexpr uint32_t kModSelRsa3k = 1;

// --- 4.3 display fuse
inline constexpr uint32_t kFuseStatusOptDisplayTu102 = 0x021c04;
inline constexpr uint32_t kFuseStatusOptDisplayGa100 = 0x820c04;
inline constexpr uint32_t kFuseDisplayDisabled = 1u << 0;

// --- 5.2 other registers
inline constexpr uint32_t kSwScratch0e = 0x001438;   // 31:16 FWSEC-FRTS error
inline constexpr uint32_t kSwScratch15 = 0x001454;   // 15:0 FWSEC-SB error
inline constexpr Field kFrtsError{16, 16};
inline constexpr Field kSbError{0, 16};
inline constexpr uint32_t kThermI2csScratchGh100 = 0x0200bc;   // GH100, GB10x
inline constexpr uint32_t kThermI2csScratchGb202 = 0xad00bc;   // GB20x
inline constexpr uint32_t kFspSecureBootComplete = 0xff;
inline constexpr uint32_t kNisoFlushSysmemAddr = 0x100c10;      // bits 39:8 (Turing to Ada)
inline constexpr uint32_t kNisoFlushSysmemAddrHi = 0x100c40;    // 23:0 bits 63:40 (GA100 to Ada)
inline constexpr uint32_t kFbhubPcieFlushSysmemLoGh100 = 0x100a34;
inline constexpr uint32_t kFbhubPcieFlushSysmemHiGh100 = 0x100a38;
inline constexpr uint32_t kHshubPcieFlushSysmemLoGb100 = 0x870e50;
inline constexpr uint32_t kHshubPcieFlushSysmemHiGb100 = 0x870e54;
inline constexpr uint32_t kHshubEgPcieFlushSysmemLoGb100 = 0x8706c0;
inline constexpr uint32_t kHshubEgPcieFlushSysmemHiGb100 = 0x8706c4;
inline constexpr uint32_t kFbhub0PcieFlushSysmemLoGb202 = 0x8a1d58;
inline constexpr uint32_t kFbhub0PcieFlushSysmemHiGb202 = 0x8a1d5c;
inline constexpr uint32_t kLocalMemoryRange = 0x100ce0;   // Turing, GA100
inline constexpr uint32_t kLocalMemoryRangeEcc = 1u << 30;
inline constexpr Field kLocalMemoryRangeMagnitude{4, 6};
inline constexpr Field kLocalMemoryRangeScale{0, 4};
inline constexpr uint32_t kUsableFbSizeInMb = 0x1183a4;   // GA102 and later
inline constexpr uint32_t kBsiSecureScratch14 = 0x1180f8;
inline constexpr uint32_t kBsiScratch14Stage3Handoff = 1u << 26;
inline constexpr uint32_t kBsiSecureScratch15 = 0x1180fc;   // 8.5.4
inline constexpr Field kScrubberHandoff{29, 3};
inline constexpr uint32_t kAonSecureScratchGroup05PrivLevelMask = 0x118128;
inline constexpr uint32_t kAonSecureScratchGroup05_0 = 0x118234;
inline constexpr Field kGfwBootProgress{0, 8};
inline constexpr uint32_t kGfwBootCompleted = 0xff;
inline constexpr uint32_t kWpr2AddrLo = 0x1fa824;
inline constexpr uint32_t kWpr2AddrHi = 0x1fa828;
inline constexpr Field kWpr2Address{4, 28};   // address >> 12
inline constexpr uint32_t kMmuLockGa100 = 0x1fa7c8;
inline constexpr uint32_t kMmuLockAddrLoGa100 = 0x1fa82c;
inline constexpr uint32_t kMmuLockAddrHiGa100 = 0x1fa830;
inline constexpr uint32_t kVgaWorkspaceBase = 0x625f04;
inline constexpr uint32_t kVgaWorkspaceValid = 1u << 3;
inline constexpr uint32_t kFuseSec2Ucode1Version = 0x824140;    // + 4 x (ucode ID - 1)
inline constexpr uint32_t kFuseNvdecUcode1Version = 0x824100;
inline constexpr uint32_t kFuseGspUcode1Version = 0x8241c0;
inline constexpr uint32_t kFspQueueHead0 = 0x8f2c00;   // + 8i
inline constexpr uint32_t kFspQueueTail0 = 0x8f2c04;
inline constexpr uint32_t kFspMsgqHead0 = 0x8f2c80;
inline constexpr uint32_t kFspMsgqTail0 = 0x8f2c84;
inline constexpr uint32_t kCeGrceMaskGb202 = 0x1040d8;   // 9:0

// --- 12.3 display channel user areas
inline constexpr uint32_t kDisplayUserCore = 0x680000;
inline constexpr uint32_t kDisplayUserWindow = 0x690000;           // + 0x1000 x window
inline constexpr uint32_t kDisplayUserWindowImmediate = 0x6b0000;  // + 0x1000 x window
inline constexpr uint32_t kDisplayUserCursor = 0x6d8000;           // + 0x1000 x head

// --- 4.1 PCI configuration mirror passed to GSP-RM
inline constexpr uint32_t kPciConfigMirrorBase = 0x088000;
inline constexpr uint32_t kPciConfigMirrorSize = 0x1000;

}  // namespace hardware::nv_gsp::reg
