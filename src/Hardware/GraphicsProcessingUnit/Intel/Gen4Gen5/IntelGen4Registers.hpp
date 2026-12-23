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

// The registers of docs/Hardware/Intel/Gen4Gen5.md sections 4 and 5 (offsets from BAR 0 unless a configuration space is named) and the
// fields this unit programs. The document has no register companion table: these come from the prose tables of sections 4, 5 and 15,
// one constant per row, in the document's order.
#pragma once
#include <stdint.h>

namespace hardware::intel_gen4::reg {

// --- Host bridge (00:00.0) configuration space (4)
inline constexpr uint32_t kBridgeMchbar = 0x48;      // 64 bits: MCHBAR (bit 0 enable); not needed with the 0x10000 mirror
inline constexpr uint32_t kBridgeGmchCtrl = 0x52;    // 16 bits: bits 7:4 stolen size, bits 11:8 GTT size (G4X, ILK)
inline constexpr uint32_t kBridgeDeven = 0x54;
inline constexpr uint32_t kBridgeIfpAddr = 0x70;     // 64 bits: chipset flush page, bit 0 enable, bits 35:12 address

// --- Graphics device (00:02.0) configuration space (4)
inline constexpr uint32_t kConfigBar0 = 0x10;        // GTTMMADR (64-bit)
inline constexpr uint32_t kConfigBar2 = 0x18;        // GMADR (64-bit)
inline constexpr uint32_t kConfigBar4 = 0x20;        // IOBAR
inline constexpr uint32_t kConfigMsac = 0x62;        // 8 bits: bits 2:1 aperture size (G45 PRM 7.2.29)
inline constexpr uint32_t kConfigBsm = 0x5C;         // bits 31:20 stolen memory base
inline constexpr uint32_t kConfigGdrst = 0xC0;       // 8 bits: graphics reset (965, G4X)

// --- Ring registers: base + offset (5.1). Render 0x2000, video 0x4000 (G4X, ILK).
inline constexpr uint32_t kRenderRingBase = 0x2000;
inline constexpr uint32_t kVideoRingBase = 0x4000;
inline constexpr uint32_t kRingTail = 0x30;
inline constexpr uint32_t kRingHead = 0x34;
inline constexpr uint32_t kRingStart = 0x38;
inline constexpr uint32_t kRingCtl = 0x3C;
inline constexpr uint32_t kRingIpeir = 0x64;
inline constexpr uint32_t kRingIpehr = 0x68;
inline constexpr uint32_t kRingInstdone = 0x6C;
inline constexpr uint32_t kRingInstps = 0x70;
inline constexpr uint32_t kRingActhd = 0x74;
inline constexpr uint32_t kRingDmaFadd = 0x78;
inline constexpr uint32_t kRingHwsPga = 0x80;
inline constexpr uint32_t kRingNopid = 0x94;
inline constexpr uint32_t kRingHwstam = 0x98;
inline constexpr uint32_t kRingMiMode = 0x9C;
inline constexpr uint32_t kRingImr = 0xA8;
inline constexpr uint32_t kRingInstpm = 0xC0;
inline constexpr uint32_t kRingBbState = 0x110;
inline constexpr uint32_t kRingBbAddr = 0x140;
inline constexpr uint32_t kRingCcid = 0x180;
inline constexpr uint32_t kRingEcoskpd = 0x1D0;

// RING_TAIL / RING_HEAD / RING_CTL fields (5.1)
inline constexpr uint32_t kTailMask = 0x001FFFF8;        // bits 20:3
inline constexpr uint32_t kHeadMask = 0x001FFFFC;        // bits 20:2
inline constexpr uint32_t kHeadWrapMask = 0xFFE00000;    // bits 31:21
inline constexpr uint32_t kCtlLengthMask = 0x001FF000;   // bits 20:12: pages - 1
inline constexpr uint32_t kCtlRingWait = 1u << 11;
inline constexpr uint32_t kCtlRegisterAccessDisable = 1u << 8;
inline constexpr uint32_t kCtlHeadReportMask = 0x6;      // bits 2:1
inline constexpr uint32_t kCtlValid = 1u << 0;

// MI_MODE (masked, 5.1.1)
inline constexpr uint32_t kMiModeSuspendFlush = 1u << 15;
inline constexpr uint32_t kMiModeAsyncFlipPerf = 1u << 14;
inline constexpr uint32_t kMiModeFlushPerf = 1u << 13;
inline constexpr uint32_t kMiModeInvalidateUhptr = 1u << 11;
inline constexpr uint32_t kMiModePowerOfTwoFences = 1u << 10;
inline constexpr uint32_t kMiModeIdle = 1u << 9;              // read only
inline constexpr uint32_t kMiModeStopRing = 1u << 8;
inline constexpr uint32_t kMiModeVsCacheLra = 1u << 7;
inline constexpr uint32_t kMiModeVsTimerDispatch = 1u << 6;
inline constexpr uint32_t kMiModeFbc2Modify = 1u << 5;
inline constexpr uint32_t kMiModeLargePhysicalBatch = 1u << 3;
inline constexpr uint32_t kMiModePipeControlQueue4 = 1u << 2;
inline constexpr uint32_t kMiModeDummyReadDisable = 1u << 1;
inline constexpr uint32_t kMiModeMaskIirDisable = 1u << 0;

// INSTPM (masked, 5.1.1)
inline constexpr uint32_t kInstpmForwardProgressDisable = 1u << 10;
inline constexpr uint32_t kInstpmConstantBufferSurfaceOffset = 1u << 7;
inline constexpr uint32_t kInstpmConstantBufferAddressOffsetDisable = 1u << 6;
inline constexpr uint32_t kInstpmSyncFlush = 1u << 5;
inline constexpr uint32_t kInstpmGlobalDebug = 1u << 4;
inline constexpr uint32_t kInstpmBltDisable = 1u << 3;
inline constexpr uint32_t kInstpm3dRenderDisable = 1u << 2;
inline constexpr uint32_t kInstpm3dStateDisable = 1u << 1;
inline constexpr uint32_t kInstpmTexturePaletteDisable = 1u << 0;

// --- Render-ring registers at fixed addresses (5.1)
inline constexpr uint32_t kPgtblCtl = 0x2020;
inline constexpr uint32_t kPgtblEr = 0x2024;
inline constexpr uint32_t kIpeirI965 = 0x2064;
inline constexpr uint32_t kIpehrI965 = 0x2068;
inline constexpr uint32_t kInstdoneI965 = 0x206C;
inline constexpr uint32_t kInstdone1 = 0x207C;
inline constexpr uint32_t kRenderHwsPga = 0x2080;
inline constexpr uint32_t kRenderHwstam = 0x2098;
inline constexpr uint32_t kRenderMiMode = 0x209C;
inline constexpr uint32_t kPwrctxa = 0x2088;
inline constexpr uint32_t k3dChicken2 = 0x208C;
inline constexpr uint32_t k3dChicken3 = 0x2090;
inline constexpr uint32_t kPgtblCtl2 = 0x20C4;
inline constexpr uint32_t kRenderInstpm = 0x20C0;
inline constexpr uint32_t kMiArbState = 0x20E4;
inline constexpr uint32_t kCacheMode0 = 0x2120;
inline constexpr uint32_t kCacheMode1 = 0x2124;
inline constexpr uint32_t kGfxFlshCntl = 0x2170;
inline constexpr uint32_t kCxtSize = 0x21A0;
inline constexpr uint32_t kCxtSizeNoExt = 0x21A4;
inline constexpr uint32_t kRenderEcoskpd = 0x21D0;
inline constexpr uint32_t kTimestamp = 0x2358;            // 64 bits, low dword here, high at +4

// IPEIR_I965 fields (5.1.1)
inline constexpr uint32_t kIpeirBatch = 1u << 3;
inline constexpr uint32_t kIpeirRingIdMask = 0x7;

// PGTBL_CTL fields (5.1)
inline constexpr uint32_t kPgtblEnable = 1u << 0;          // 965G/965GM only
inline constexpr uint32_t kPgtblSizeShift = 1;
inline constexpr uint32_t kPgtblSizeMask = 0x7u << 1;      // bits 3:1

// _3D_CHICKEN2 (masked)
inline constexpr uint32_t k3dChicken2WmReadPipelined = 1u << 14;
// MI_ARB_STATE (masked)
inline constexpr uint32_t kMiArbDisplayTrickleFeedDisable = 1u << 2;
// CACHE_MODE_0 (masked; mainline names, 5.1 and 5.1.1)
inline constexpr uint32_t kCacheMode0PipelinedRenderFlushDisable = 1u << 8;
inline constexpr uint32_t kCacheMode0RenderCacheOperationalFlush = 1u << 0;
// CACHE_MODE_1 (masked): the vertex-cache toggle of the 965 media-switch erratum (Media companion 2.2)
inline constexpr uint32_t kCacheMode1VertexCache = 1u << 12;
// ECOSKPD (masked)
inline constexpr uint32_t kEcoskpdConstantBufferSaveRestoreDisable = 1u << 4;

// Pipeline statistics counters (64-bit, 5.1)
inline constexpr uint32_t kIaVertices = 0x2310, kIaPrimitives = 0x2318, kVsInvocations = 0x2320, kGsInvocations = 0x2328,
                          kGsPrimitives = 0x2330, kClipperInvocations = 0x2338, kClipperPrimitives = 0x2340, kPsInvocations = 0x2348,
                          kPsDepthCount = 0x2350;
inline constexpr uint32_t kSoPrimStorageNeeded = 0x2280, kSoNumPrimsWritten = 0x2288;   // GM45

// --- Fence registers (5.2)
inline constexpr uint32_t kFenceBase = 0x3000;
inline constexpr uint32_t kFenceCount = 16;

// --- Interrupts, 965 and G4X (5.3); EIR/EMR/ESR also on Ironlake
inline constexpr uint32_t kIer = 0x20A0;
inline constexpr uint32_t kIir = 0x20A4;
inline constexpr uint32_t kImr = 0x20A8;
inline constexpr uint32_t kIsr = 0x20AC;
inline constexpr uint32_t kEir = 0x20B0;
inline constexpr uint32_t kEmr = 0x20B4;
inline constexpr uint32_t kEsr = 0x20B8;

inline constexpr uint32_t kIrqVideoUser = 1u << 25;        // G4X
inline constexpr uint32_t kIrqPipeControlNotify = 1u << 18;
inline constexpr uint32_t kIrqMasterError = 1u << 15;
inline constexpr uint32_t kIrqSyncStatus = 1u << 12;
inline constexpr uint32_t kIrqDebug = 1u << 2;
inline constexpr uint32_t kIrqRenderUser = 1u << 1;

// EIR/EMR/ESR bits; the meaning of bits 4 and 5 differs between 965 and G4X (5.3)
inline constexpr uint32_t kErrG4xPageTable = 1u << 5;
inline constexpr uint32_t kErrG4xMemoryPrivilege = 1u << 4;
inline constexpr uint32_t kErr965PageTable = 1u << 4;
inline constexpr uint32_t kErrG4xCommandPrivilege = 1u << 3;
inline constexpr uint32_t kErrRefreshTimer = 1u << 1;
inline constexpr uint32_t kErrInstruction = 1u << 0;

// --- Interrupts, Ironlake (5.4)
inline constexpr uint32_t kDeIsr = 0x44000, kDeImr = 0x44004, kDeIir = 0x44008, kDeIer = 0x4400C;
inline constexpr uint32_t kGtIsr = 0x44010, kGtImr = 0x44014, kGtIir = 0x44018, kGtIer = 0x4401C;
inline constexpr uint32_t kDeMasterEnable = 1u << 31;
inline constexpr uint32_t kDePcuEvent = 1u << 25;
inline constexpr uint32_t kDeGseEvent = 1u << 18;
inline constexpr uint32_t kGtVideoUser = 1u << 5;
inline constexpr uint32_t kGtPipeControlNotify = 1u << 4;
inline constexpr uint32_t kGtMasterError = 1u << 3;
inline constexpr uint32_t kGtSyncStatus = 1u << 2;
inline constexpr uint32_t kGtDebug = 1u << 1;
inline constexpr uint32_t kGtRenderUser = 1u << 0;

// --- Clock gating (5.5)
inline constexpr uint32_t kDState = 0x6104;
inline constexpr uint32_t kDspclkGateD = 0x6200;
inline constexpr uint32_t kRenclkGateD1 = 0x6204;
inline constexpr uint32_t kRenclkGateD2 = 0x6208;
inline constexpr uint32_t kVdecclkGateD = 0x620C;
inline constexpr uint32_t kRamclkGateD = 0x6210;
inline constexpr uint32_t kDeuc = 0x6214;                   // 16 bits
inline constexpr uint32_t kPch3dCgDis0 = 0x46020;           // Ironlake
inline constexpr uint32_t kPch3dCgDis1 = 0x46024;           // Ironlake

// RENCLK_GATE_D1: a set bit keeps that unit's clock running (gating disabled), 965 names
inline constexpr uint32_t kRcz = 1u << 30, kRcc = 1u << 29, kRcpb = 1u << 28, kDap = 1u << 27, kRoc = 1u << 26, kGw = 1u << 25,
                          kTd = 1u << 24, kIsc = 1u << 23, kIc = 1u << 22, kEu = 1u << 21, kIf = 1u << 20, kTc = 1u << 19,
                          kSo = 1u << 17, kFbc = 1u << 16, kMari = 1u << 15, kMasf = 1u << 14, kMawb = 1u << 13, kEm = 1u << 12,
                          kUc = 1u << 11, kSi = 1u << 6, kMt = 1u << 5, kPl = 1u << 4, kDg = 1u << 3, kQc = 1u << 2, kFt = 1u << 1,
                          kDm = 1u << 0;
// RENCLK_GATE_D2
inline constexpr uint32_t kVfUnitClockGateDisable = 1u << 9, kGsUnitClockGateDisable = 1u << 7, kClUnitClockGateDisable = 1u << 6;
// VDECCLK_GATE_D (G4X)
inline constexpr uint32_t kVcpUnitClockGateDisable = 1u << 4;
// PCH_3DCGDIS0 / PCH_3DCGDIS1 (Ironlake)
inline constexpr uint32_t kMariUnitClockGateDisable = 1u << 18, kSvsmUnitClockGateDisable = 1u << 1;
inline constexpr uint32_t kVfmUnitClockGateDisable = 1u << 11;

// --- Memory-controller mirror (5.6)
inline constexpr uint32_t kCtgStolenReserved = 0x10034;
inline constexpr uint32_t kElkStolenReserved = 0x10048;
inline constexpr uint32_t kDcc = 0x10200;
inline constexpr uint32_t kDcc2 = 0x10204;
inline constexpr uint32_t kC0Drb3 = 0x10206;                // 16 bits
inline constexpr uint32_t kC1Drb3 = 0x10606;                // 16 bits
inline constexpr uint32_t kIlkGdsr = 0x12CA4;

// --- Ironlake render standby (15.2)
inline constexpr uint32_t kRstdbyctl = 0x111B8;
inline constexpr uint32_t kCrstandvid = 0x11100;            // 16 bits
inline constexpr uint32_t kRstdbyctlStateShift = 20;
inline constexpr uint32_t kRstdbyctlStateMask = 0x7u << 20;
inline constexpr uint32_t kRstdbyctlSoftwareExit = 1u << 23;

// --- Ironlake DRPS (15.3); widths as the document gives them
inline constexpr uint32_t kTsc1 = 0x11001;                  // 8 bits (the enable sequence accesses it with 16 bits, 15.3 step 2)
inline constexpr uint32_t kTr1 = 0x11006;                   // 16 bits
inline constexpr uint32_t kTsfs = 0x11020;
inline constexpr uint32_t kPxvfreqBase = 0x11110;           // + 4 * i, i = 0..15
inline constexpr uint32_t kMemswctl = 0x11170;              // 16 bits
inline constexpr uint32_t kMemihyst = 0x1117C;
inline constexpr uint32_t kMemintren = 0x11180;             // 16 bits
inline constexpr uint32_t kMemintrsts = 0x11184;            // 16 bits
inline constexpr uint32_t kMemmodectl = 0x11190;
inline constexpr uint32_t kRcbmaxavg = 0x1119C;
inline constexpr uint32_t kRcbminavg = 0x111A0;
inline constexpr uint32_t kRcupei = 0x111B0;
inline constexpr uint32_t kRcdnei = 0x111B4;
inline constexpr uint32_t kVidstart = 0x111CC;              // 8 bits
inline constexpr uint32_t kMemstat = 0x111F8;               // 16 bits
inline constexpr uint32_t kPmmisc = 0x11214;                // 16 bits
inline constexpr uint32_t kRcprevbsytupavg = 0x113B8;
inline constexpr uint32_t kRcprevbsytdnavg = 0x113BC;

// --- Ironlake energy monitor (15.4)
inline constexpr uint32_t kCsiec = 0x112E0, kDmiec = 0x112E4, kDdrec = 0x112E8, kGfxec = 0x112F4;
inline constexpr uint32_t kSdew = 0x1124C;
inline constexpr uint32_t kCsiew0 = 0x11250, kCsiew1 = 0x11254, kCsiew2 = 0x11258;
inline constexpr uint32_t kPewBase = 0x1125C;               // + 4 * i, i = 0..4
inline constexpr uint32_t kDewBase = 0x11270;               // + 4 * i, i = 0..2
inline constexpr uint32_t kEcr = 0x11600;
inline constexpr uint32_t kOgw0 = 0x11608, kOgw1 = 0x1160C;
inline constexpr uint32_t kEgBase = 0x11610;                // + 4 * i, i = 0..7
inline constexpr uint32_t kPxwBase = 0x11664;               // + 4 * i, i = 0..3
inline constexpr uint32_t kPxwlBase = 0x11680;              // + 8 * i, i = 0..7
inline constexpr uint32_t kLcfuse02 = 0x116C0;
inline constexpr uint32_t kCsipll0 = 0x12C10;               // read with 16 bits
inline constexpr uint32_t kDdrmpll1 = 0x12C20;              // read with 16 bits

}  // namespace hardware::intel_gen4::reg
