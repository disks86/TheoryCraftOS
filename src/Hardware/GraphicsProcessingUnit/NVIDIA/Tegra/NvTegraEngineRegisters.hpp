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

// The registers of the Falcon and RISC-V engines on host1x (VIC, NVDEC, NVJPG, NVENC, OFA): docs/Hardware/Nvidia/Tegra.md 5.8, byte offsets in the
// engine's aperture. The table is short and lives in the main document (not in a companion table), so it is written out here.
#pragma once
#include <stdint.h>

namespace hardware::nv_tegra::engine_reg {

// THI and the class interface.
inline constexpr uint32_t kThiStreamId0 = 0x0030;        // the Falcon's own accesses
inline constexpr uint32_t kThiStreamId1 = 0x0034;        // the engine's data accesses (and the firmware load)
inline constexpr uint32_t kUclassMethodOffset = 0x0040;  // method offset >> 2
inline constexpr uint32_t kUclassMethodData = 0x0044;    // writing executes the method

// Falcon.
inline constexpr uint32_t kFalconIrqmset = 0x1010;
inline constexpr uint32_t kFalconIrqdest = 0x101c;
inline constexpr uint32_t kFalconItfen = 0x1048;
inline constexpr uint32_t kFalconIdlestate = 0x104c;
inline constexpr uint32_t kFalconDebuginfo = 0x1094;
inline constexpr uint32_t kFalconCpuctl = 0x1100;
inline constexpr uint32_t kFalconBootvec = 0x1104;
inline constexpr uint32_t kFalconDmactl = 0x110c;
inline constexpr uint32_t kFalconDmatrfbase = 0x1110;
inline constexpr uint32_t kFalconDmatrfmoffs = 0x1114;
inline constexpr uint32_t kFalconDmatrfcmd = 0x1118;
inline constexpr uint32_t kFalconDmatrffboffs = 0x111c;

inline constexpr uint32_t kIrqWdtmr = 1u << 1, kIrqHalt = 1u << 4, kIrqExterr = 1u << 5, kIrqSwgen0 = 1u << 6, kIrqSwgen1 = 1u << 7;
constexpr uint32_t irq_ext(uint32_t bits) { return (bits & 0xFF) << 8; }
inline constexpr uint32_t kItfenCtxen = 1u << 0, kItfenMthden = 1u << 1;
inline constexpr uint32_t kCpuctlStartcpu = 1u << 1;
inline constexpr uint32_t kDmactlDmemScrubbing = 1u << 1, kDmactlImemScrubbing = 1u << 2;
inline constexpr uint32_t kDmatrfcmdFull = 1u << 0, kDmatrfcmdIdle = 1u << 1, kDmatrfcmdImem = 1u << 4;
inline constexpr uint32_t kDmatrfcmdSize256 = 6u << 8;
constexpr uint32_t dmatrfcmd_ctx(uint32_t ctx) { return (ctx & 7) << 12; }

// The FALCON_IRQMSET / IRQDEST values of 8.3 step 6.
inline constexpr uint32_t kBootIrqmset = irq_ext(0xff) | kIrqSwgen1 | kIrqSwgen0 | kIrqExterr | kIrqHalt | kIrqWdtmr;
inline constexpr uint32_t kBootIrqdest = irq_ext(0xff) | kIrqSwgen1 | kIrqSwgen0 | kIrqExterr | kIrqHalt;

// VIC.
inline constexpr uint32_t kVicCg = 0x16d0;               // NV_PVIC_MISC_PRI_VIC_CG
constexpr uint32_t vic_cg_idle_delay(uint32_t count) { return count & 0x3F; }
inline constexpr uint32_t kVicCgIdleEnable = 1u << 6;
constexpr uint32_t vic_cg_wakeup_delay(uint32_t count) { return (count & 0xF) << 16; }
inline constexpr uint32_t kVicCgValue = vic_cg_idle_delay(4) | kVicCgIdleEnable | vic_cg_wakeup_delay(4);   // 7.5 step 3
inline constexpr uint32_t kVicSetFceUcodeSize = 0x071c;    // methods (byte offsets)
inline constexpr uint32_t kVicSetFceUcodeOffset = 0x072c;

// The RISC-V core next to the Falcon (Tegra264 VIC).
inline constexpr uint32_t kRiscvBootVectorLo = 0x1780;
inline constexpr uint32_t kRiscvBootVectorHi = 0x1784;
inline constexpr uint32_t kRiscvCpuctl = 0x1788;
inline constexpr uint32_t kRiscvBcrCtrl = 0x1a68;
inline constexpr uint32_t kRiscvCpuctlStartcpu = 1u << 0, kRiscvCpuctlActiveStat = 1u << 7;
inline constexpr uint32_t kRiscvBcrCoreSelectRiscv = 1u << 4;
inline constexpr uint32_t kRiscvBootVector = 0x100000;   // 8.4

// The RISC-V boot ROM block (Tegra234 NVDEC).
inline constexpr uint32_t kBrCpuctl = 0x4388;
inline constexpr uint32_t kBrRetcode = 0x465c;
inline constexpr uint32_t kBrBcrCtrl = 0x4668;
inline constexpr uint32_t kBrBcrDmacfg = 0x466c;
inline constexpr uint32_t kBrPkcparamLo = 0x4670, kBrPkcparamHi = 0x4674;
inline constexpr uint32_t kBrFmccodeLo = 0x4678, kBrFmccodeHi = 0x467c;
inline constexpr uint32_t kBrFmcdataLo = 0x4680, kBrFmcdataHi = 0x4684;
inline constexpr uint32_t kBrBcrDmacfgSec = 0x4694;
inline constexpr uint32_t kBrRetcodeResultMask = 0x3, kBrRetcodePass = 3;
inline constexpr uint32_t kBrDmacfgTargetLocalFb = 0, kBrDmacfgLock = 1u << 31;
constexpr uint32_t br_dmacfg_sec_gscid(uint32_t id) { return id << 16; }   // the field's width is not published (5.8): only 1 is ever written

inline constexpr uint32_t kDebuginfoDummy = 0xabcd1234;   // written before a RISC-V start; the firmware clears it when it is ready

// TFBIF_TRANSCFG: ATT(i, v) = v << 4i (5.8).
inline constexpr uint32_t kSidHw = 0, kSidPhy = 1, kSidFalcon = 2;
constexpr uint32_t transcfg_att(uint32_t i, uint32_t v) { return v << (4 * i); }
inline constexpr uint32_t kTranscfgValue = transcfg_att(1, kSidFalcon) | transcfg_att(0, kSidHw);   // 7.5 step 2

// The activity monitor block of each engine: TRANSCFG, then ACTMON_ACTIVE_MASK, _BORPS, _WEIGHT at +8, +0xc, +0x10 (5.8).
inline constexpr uint32_t kTranscfgVic = 0x2044, kTranscfgVicTegra264 = 0x2244, kTranscfgNvdec = 0x2c44, kTranscfgNvenc = 0x1844, kTranscfgNvjpg = 0x1444,
                          kTranscfgOfa = 0x1444;
inline constexpr uint32_t kActmonMaskFromTranscfg = 0x8, kActmonBorpsFromTranscfg = 0xc, kActmonWeightFromTranscfg = 0x10;
inline constexpr uint32_t kActmonMaskValue = (1u << 0) | (1u << 1) | (1u << 2);   // STARVED | STALLED | DELAYED
inline constexpr uint32_t kActmonBorpsActive = 1u << 7;
// On the RISC-V NVDEC (Tegra234) the firmware owns them: method words written to UCLASS_METHOD_OFFSET (5.8).
inline constexpr uint32_t kNvdecMethodActmonWeight = 0xC9, kNvdecMethodActmonMask = 0xCA, kNvdecMethodActmonBorps = 0xCB;

// NVDEC Tegra234 power and clock gating (5.8).
inline constexpr uint32_t kNvdecPg = 0x2314, kNvdecPg1 = 0x2318;
inline constexpr uint32_t kNvdecPg1Value = 0xff00a725;
inline constexpr uint32_t kNvdecPgDeepElpgEn = 1u << 18;
inline constexpr uint32_t kNvdecPgValue = kNvdecPgDeepElpgEn | 9u << 20 | 2u << 27;
struct RegisterValue {
  uint32_t offset, value;
};
inline constexpr RegisterValue kNvdecClockGating[] = {
    {0x2328, 0x00000000}, {0x232c, 0xfc800000}, {0x2950, 0xffffffc0}, {0x2954, 0x00000040}, {0x2958, 0x04004000}, {0x295c, 0xfc000000},
    {0x2960, 0x00000000}, {0x2964, 0x80000000}, {0x2968, 0xfffffb00}, {0x296c, 0xfff80000}, {0x2970, 0xffffff80},
};
inline constexpr uint32_t kNvdecCgSlcgCtrl = 0x297c, kNvdecSlcgIdleDisable = 1u << 9;
inline constexpr uint32_t kNvdecRiscvCg = 0x4398, kNvdecRiscvCgValue = (1u << 0) | (1u << 1);   // SLCG | CORE_SLCG

// OFA Tegra234 safety RAM (5.8).
inline constexpr uint32_t kOfaSafetyRamInitReq = 0x3320, kOfaSafetyRamInitDone = 0x3324;

// Timeouts and poll intervals of 8.3 and 8.4 (microseconds).
inline constexpr uint64_t kScrubTimeoutUs = 10'000, kDmaTimeoutUs = 100'000, kIdleTimeoutUs = 100'000, kPollUs = 10;
inline constexpr uint64_t kRiscvReadyTimeoutUs = 2'000'000, kRiscvReadyPollUs = 1'000;
inline constexpr uint64_t kBootRomTimeoutUs = 100'000;

}  // namespace hardware::nv_tegra::engine_reg
