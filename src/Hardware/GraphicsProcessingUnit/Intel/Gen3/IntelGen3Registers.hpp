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

// The MMIO and configuration-space registers of Gen2 and Gen3 (docs/Hardware/Intel/Gen3.md sections 4 and 5). Section 5 gives these as
// prose tables in the main document (only the ring registers have a companion table, generated into IntelGen3Commands.hpp `ring`); the
// offsets here are typed from those tables and checked against the generated ring offsets by static_asserts at the end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3::reg {

// --- 4.2 host bridge 0:0.0 configuration space
inline constexpr uint32_t kBridgeMchbar = 0x44;        // 32 bits; bit 0 enable (not on 915G/GM)
inline constexpr uint32_t kBridgeGmchControl = 0x52;   // 16 bits
inline constexpr uint32_t kBridgeDeven = 0x54;         // 32 bits, 915G/GM: bit 28 enables MCHBAR
inline constexpr uint32_t kBridgeIfpAddr915 = 0x60;    // 32 bits, 915/945 flush page; bit 0 enabled
inline constexpr uint32_t kBridgeIfpAddrG33 = 0x70;    // 64 bits (0x70 low, 0x74 high), G33/Pineview
inline constexpr uint32_t kBridgeDrb3 = 0x63;          // 8 bits, i830/845G: top of RAM in 32 MiB units
inline constexpr uint32_t kBridgeEsmramcI830 = 0x91;   // 8 bits
inline constexpr uint32_t kBridgeEsmramc845 = 0x9e;    // 8 bits, 845G/865G
inline constexpr uint32_t kBridgeToud = 0xc4;          // 16 bits, 865G: 64 KiB units
inline constexpr uint32_t kBridgeHpllcc = 0xc0;        // 16 bits, 85x
inline constexpr uint32_t kBridgeClockGate = 0xc8;     // 16 bits, i830: bit 2 L2 clock gate disable
inline constexpr uint32_t kBridgeGcfgc = 0xf0;         // 16 bits, 915 and later
// 85x: function 1 of the bridge (0:0.1)
inline constexpr uint32_t kBridgeF1Drb3 = 0x43;        // 8 bits, 32 MiB units
inline constexpr uint32_t kBridgeF1Esmramc = 0x61;     // 8 bits, bit 0 = 1 MiB TSEG

inline constexpr uint32_t kMchbarEnable = 1u << 0;
inline constexpr uint32_t kDevenMchbar = 1u << 28;
inline constexpr uint64_t kMchbarBytes = 16 * 1024;
inline constexpr uint16_t kGmchEnable = 0x4;           // Gen2 GMCH enabled
inline constexpr uint16_t kGmchVgaDisable = 1u << 1;
inline constexpr uint16_t kGmchGen2Aperture64 = 1u << 0;   // Gen2: set = 64 MiB aperture, clear = 128 MiB

// --- 4.3 graphics device 0:2.0 configuration space
inline constexpr uint32_t kDeviceBsm = 0x5c;           // 32 bits, Gen3: bits 31:20 base of stolen memory
inline constexpr uint32_t kDeviceGdrst = 0xc0;         // 8 bits, Gen3 reset control
inline constexpr uint32_t kDeviceGcdgmbus = 0xcc;
inline constexpr uint32_t kDeviceGcfgc2 = 0xda;
inline constexpr uint32_t kDeviceAsle = 0xe4;
inline constexpr uint32_t kDeviceSwsci = 0xe8;
inline constexpr uint32_t kDeviceLbpc = 0xf4;
inline constexpr uint32_t kDeviceAsls = 0xfc;

// --- 4.4 MCHBAR registers through the mirror at MMIO 0x10000 + offset
inline constexpr uint32_t kMchbarMirror = 0x10000;
inline constexpr uint32_t kDcc = 0x10200;              // 915, 945, Pineview
inline constexpr uint32_t kC0Drb3 = 0x10206;           // 16 bits, G33
inline constexpr uint32_t kC1Drb3 = 0x10606;           // 16 bits, G33
inline constexpr uint32_t kCshrddr3ctl = 0x101a8;      // Pineview, bit 2 DDR3
inline constexpr uint32_t kDccAddressingMask = 0x3, kDccSingle = 0, kDccDualAsymmetric = 1, kDccDualInterleaved = 2;
inline constexpr uint32_t kDccXorBit17 = 1u << 9, kDccChannelXorDisable = 1u << 10;

// --- 5.1 fence registers
constexpr uint32_t fence(uint32_t index) { return index < 8 ? 0x2000 + 4 * index : 0x3000 + 4 * (index - 8); }

// --- 5.2 GTT control and errors
inline constexpr uint32_t kPgtblCtl = 0x2020;
inline constexpr uint32_t kPgtblEr = 0x2024;
inline constexpr uint32_t kGfxFlushControl = 0x2170;   // Gen3: write 0 to flush the GTT write path
inline constexpr uint32_t kHic = 0x0070;               // Gen2: bit 31 starts a write flush, clears when done
inline constexpr uint32_t kHicFlush = 1u << 31;
inline constexpr uint32_t kPgtblEnable = 1u << 0;
inline constexpr uint32_t kGen2GttOffset = 0x10000;    // Gen2: the GTT entries in MMADR
inline constexpr uint32_t kGen2LocalMemoryChannel = 0x3010;   // byte, i830/845G RDRAM channel type

// --- 5.3 render ring (base 0x2000) and the engine registers
inline constexpr uint32_t kRenderRingBase = 0x2000;
inline constexpr uint32_t kRingTail = 0x2030;
inline constexpr uint32_t kRingHead = 0x2034;
inline constexpr uint32_t kRingStart = 0x2038;
inline constexpr uint32_t kRingCtl = 0x203c;
inline constexpr uint32_t kHwsPga = 0x2080;
inline constexpr uint32_t kIpeir = 0x2088;
inline constexpr uint32_t kIpehr = 0x208c;
inline constexpr uint32_t kInstdone = 0x2090;
inline constexpr uint32_t kNopid = 0x2094;
inline constexpr uint32_t kHwstam = 0x2098;
inline constexpr uint32_t kMiMode = 0x209c;            // Gen3, masked; also SCPD0 on Gen2
inline constexpr uint32_t kScpd0 = 0x209c;
inline constexpr uint32_t kInstpm = 0x20c0;
inline constexpr uint32_t kActhd = 0x20c8;
inline constexpr uint32_t kDmaFadd = 0x20d0;
inline constexpr uint32_t kBbaddr = 0x2140;
inline constexpr uint32_t kEcoskpd = 0x21d0;
inline constexpr uint32_t kMiModeStop = 1u << 8, kMiModeIdle = 1u << 9;
inline constexpr uint32_t kRingCtlValid = 1u << 0, kRingCtlWait = 1u << 11;
inline constexpr uint32_t kHeadAddr = 0x001ffffc, kTailAddr = 0x001ffff8;
inline constexpr uint32_t kHeadWaitI8xx = 1u << 0;
inline constexpr uint32_t kHwstamRender = 0xfffffffd;  // everything masked except the user interrupt (10.2 step 3)
inline constexpr uint32_t kInstpmSelfRefresh = 1u << 12, kInstpmAgpBusyInterrupt = 1u << 11, kInstpmTlbInvalidate = 1u << 9;
inline constexpr uint32_t kInstpmSyncFlush = 1u << 5;
inline constexpr uint32_t kEcoFlipDone = 1u << 0, kEcoGatingCxOnly = 1u << 3;
inline constexpr uint32_t kScpd0FbcIgnore3d = 1u << 6, kScpd0RenderClockGatingInC = 1u << 5;
// The unused rings of 5.3 (TAIL = base + 0x30 and so on).
inline constexpr uint32_t kRingPrb1 = 0x2010, kRingPrb2 = 0x2020, kRingSrb0 = 0x20d0, kRingSrb1 = 0x20e0, kRingSrb2 = 0x20f0, kRingSrb3 = 0x2100;

// --- 5.4 interrupt and error registers
inline constexpr uint32_t kIer = 0x20a0;
inline constexpr uint32_t kIir = 0x20a4;
inline constexpr uint32_t kImr = 0x20a8;
inline constexpr uint32_t kIsr = 0x20ac;
inline constexpr uint32_t kEir = 0x20b0;
inline constexpr uint32_t kEmr = 0x20b4;
inline constexpr uint32_t kEsr = 0x20b8;
// IIR/IMR/IER/ISR bits
inline constexpr uint32_t kIrqMasterError = 1u << 15;
inline constexpr uint32_t kIrqPipeBHblank = 1u << 14;
inline constexpr uint32_t kIrqPipeAHblank = 1u << 13;
inline constexpr uint32_t kIrqSyncStatus = 1u << 12;
inline constexpr uint32_t kIrqPlaneAFlipPending = 1u << 11;
inline constexpr uint32_t kIrqPlaneBFlipPending = 1u << 10;
inline constexpr uint32_t kIrqOverlayFlipPending = 1u << 9;
inline constexpr uint32_t kIrqPipeAVblank = 1u << 7;
inline constexpr uint32_t kIrqPipeAEvent = 1u << 6;
inline constexpr uint32_t kIrqPipeBVblank = 1u << 5;
inline constexpr uint32_t kIrqPipeBEvent = 1u << 4;
inline constexpr uint32_t kIrqDebug = 1u << 2;
inline constexpr uint32_t kIrqUser = 1u << 1;
inline constexpr uint32_t kIrqAsle = 1u << 0;
// EIR/EMR/ESR bits
inline constexpr uint32_t kErrVertexCount = 1u << 5;
inline constexpr uint32_t kErrPageTable = 1u << 4;
inline constexpr uint32_t kErrOverlayUnderrun = 1u << 3;
inline constexpr uint32_t kErrRefreshTimer = 1u << 1;
inline constexpr uint32_t kErrInstruction = 1u << 0;

// --- 5.5 arbiter, power and clock gating
inline constexpr uint32_t kMemMode = 0x20cc;           // Gen2, masked
inline constexpr uint32_t kMiState = 0x20e4;           // Gen2, masked
inline constexpr uint32_t kMiArbState = 0x20e4;        // Gen3, masked
inline constexpr uint32_t kCacheMode0 = 0x2120;        // Gen3, masked (not written)
inline constexpr uint32_t kDebugReset = 0x6070;        // i830 (not used)
inline constexpr uint32_t kDState = 0x6104;            // Gen3
inline constexpr uint32_t kRenclkGateD1 = 0x6204;
inline constexpr uint32_t kDspclkGateD = 0x6200;       // section 16, i830 overlay
inline constexpr uint32_t kDStatePllD3Off = 1u << 3, kDStateGfxClockGating = 1u << 1, kDStateDotClockGating = 1u << 0;
inline constexpr uint32_t kArbRenderInLowPower = 1u << 11;   // MI_ARB_STATE bit 11
inline constexpr uint32_t kArbDisplayTrickleFeedDisable = 1u << 2;
inline constexpr uint32_t kMemModeTrickleFeedA = 1u << 2, kMemModeTrickleFeedB = 1u << 3;
inline constexpr uint32_t kMiStateAgpBusyInterrupt = 1u << 1, kMiStateAgpBusyI830 = 1u << 0;

// A masked register write (5): set `bits` (15:0) / clear them.
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }

// The ring offsets agree with the companion table (relative to the ring base).
static_assert(kRingTail == kRenderRingBase + 0x30 && kRingHead == kRenderRingBase + 0x34 && kRingStart == kRenderRingBase + 0x38 &&
              kRingCtl == kRenderRingBase + 0x3c, "5.3 ring registers");
static_assert(kHeadAddr == ring::kHeadAddr && kTailAddr == ring::kTailAddr && kRingCtlWait == ring::kRingWait, "5.3 fields");
static_assert(kMiModeIdle == ring::kModeIdle && kMiModeStop == ring::kStopRing, "MI_MODE fields");
static_assert(kEcoFlipDone == ring::kEcoFlipDone && kEcoGatingCxOnly == ring::kEcoGatingCxOnly, "ECOSKPD fields");

}  // namespace hardware::intel_gen3::reg
