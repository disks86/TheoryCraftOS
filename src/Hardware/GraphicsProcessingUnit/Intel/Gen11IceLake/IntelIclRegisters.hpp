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

// The GT, engine, interrupt, PCODE, MCHBAR and OA registers of Gen11 (Ice Lake, Elkhart Lake, Jasper Lake), generated from
// docs/Hardware/Intel/Gen11IceLake.Registers.md by generate_registers.py beside this file. Do not edit: change the document and
// generate again.
//
// reg::     registers at a fixed offset from BAR 0 (k<Name>), parameterised ones as functions (<name>(n)), and kRegisterTable with the
//           companion's MCR flag and forcewake domain of every fixed register;
// ring::    per-engine registers, offsets relative to the engine base (the RING_ prefix dropped);
// field::   the plain fields of the i915 headers (bit n, bits hi:lo as RegisterField; masks and values as constants);
// genxml::  the registers Mesa's genxml database describes field by field (k<Register>_<Field>).
// Fields given as formulas or as "value v in MASK" are left out; the unit spells those out where it uses them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_icl {

using RegisterField = driver::RegisterField;

// The forcewake column of the companion: the domain that must be awake to access a register on Gen11.
enum class FwDomain : uint8_t { kNone, kRender, kGt, kVd0, kVd2, kVe0, kEngine };

struct RegisterInfo {
  uint32_t offset;
  bool mcr;
  FwDomain domain;
  const char* name;
};

namespace reg {
// --- GT registers
inline constexpr uint32_t kRpmConfig0 = 0xD00;
inline constexpr uint32_t kRpmConfig1 = 0xD04;
inline constexpr uint32_t kRcpConfig = 0xD08;
inline constexpr uint32_t kRc6Location = 0xD40;
inline constexpr uint32_t kRc6CtxBase = 0xD48;
constexpr uint32_t forcewake_ack_media_vdbox_gen11(uint32_t n) { return 0xd50 + (n) * 4; }
constexpr uint32_t forcewake_ack_media_vebox_gen11(uint32_t n) { return 0xd70 + (n) * 4; }
inline constexpr uint32_t kForcewakeAckRenderGen9 = 0xD84;
inline constexpr uint32_t kGen8McrSelector = 0xFDC;
inline constexpr uint32_t k3dChicken3 = 0x2090;
inline constexpr uint32_t kWaitForRc6Exit = 0x20CC;
inline constexpr uint32_t kGen9CsfeChicken1Rcs = 0x20D4;
inline constexpr uint32_t kGen7FfSliceCsChicken1 = 0x20E0;
inline constexpr uint32_t kFfSliceCsChicken2 = 0x20E4;
inline constexpr uint32_t kGen9CsDebugMode1 = 0x20EC;
inline constexpr uint32_t kGen9CtxPreemptReg = 0x2248;
inline constexpr uint32_t kGpgpuThreadsDispatched = 0x2290;
inline constexpr uint32_t kGpgpuThreadsDispatchedUdw = 0x2294;
inline constexpr uint32_t kGen9RcsFeFsm2 = 0x22A4;
inline constexpr uint32_t kGen6RcsPwrFsm = 0x22AC;
inline constexpr uint32_t kHsInvocationCount = 0x2300;
inline constexpr uint32_t kHsInvocationCountUdw = 0x2304;
inline constexpr uint32_t kDsInvocationCount = 0x2308;
inline constexpr uint32_t kDsInvocationCountUdw = 0x230C;
inline constexpr uint32_t kIaVerticesCount = 0x2310;
inline constexpr uint32_t kIaVerticesCountUdw = 0x2314;
inline constexpr uint32_t kIaPrimitivesCount = 0x2318;
inline constexpr uint32_t kIaPrimitivesCountUdw = 0x231C;
inline constexpr uint32_t kVsInvocationCount = 0x2320;
inline constexpr uint32_t kVsInvocationCountUdw = 0x2324;
inline constexpr uint32_t kGsInvocationCount = 0x2328;
inline constexpr uint32_t kGsInvocationCountUdw = 0x232C;
inline constexpr uint32_t kGsPrimitivesCount = 0x2330;
inline constexpr uint32_t kGsPrimitivesCountUdw = 0x2334;
inline constexpr uint32_t kClInvocationCount = 0x2338;
inline constexpr uint32_t kClInvocationCountUdw = 0x233C;
inline constexpr uint32_t kClPrimitivesCount = 0x2340;
inline constexpr uint32_t kClPrimitivesCountUdw = 0x2344;
inline constexpr uint32_t kPsInvocationCount = 0x2348;
inline constexpr uint32_t kPsInvocationCountUdw = 0x234C;
inline constexpr uint32_t kPsDepthCount = 0x2350;
inline constexpr uint32_t kPsDepthCountUdw = 0x2354;
inline constexpr uint32_t kGen73dprimEndOffset = 0x2420;
inline constexpr uint32_t kGen73dprimStartVertex = 0x2430;
inline constexpr uint32_t kGen73dprimVertexCount = 0x2434;
inline constexpr uint32_t kGen73dprimInstanceCount = 0x2438;
inline constexpr uint32_t kGen73dprimStartInstance = 0x243C;
inline constexpr uint32_t kGen73dprimBaseVertex = 0x2440;
inline constexpr uint32_t kGen7GpgpuDispatchdimx = 0x2500;
inline constexpr uint32_t kGen7GpgpuDispatchdimy = 0x2504;
inline constexpr uint32_t kGen7GpgpuDispatchdimz = 0x2508;
inline constexpr uint32_t kGen8CsChicken1 = 0x2580;
inline constexpr uint32_t kGen8GamwEcoDevRwIa = 0x4080;
inline constexpr uint32_t kGen8RingFaultReg = 0x4094;
inline constexpr uint32_t kGen8PrivatePatLo = 0x40E0;
constexpr uint32_t gen10_pat_index(uint32_t index) { return 0x40e0 + (index) * 4; }
inline constexpr uint32_t kGen8PrivatePatHi = 0x40E4;
inline constexpr uint32_t kGen8Rtcr = 0x4260;
inline constexpr uint32_t kGen8M1tcr = 0x4264;
inline constexpr uint32_t kGen8M2tcr = 0x4268;
inline constexpr uint32_t kGen8Btcr = 0x426C;
inline constexpr uint32_t kGen8Vtcr = 0x4270;
inline constexpr uint32_t kGen9GamtEcoRegRwIa = 0x4AB0;
inline constexpr uint32_t kGamtChknBitReg = 0x4AB8;
inline constexpr uint32_t kGen8FaultTlbData0 = 0x4B10;
inline constexpr uint32_t kGen8FaultTlbData1 = 0x4B14;
inline constexpr uint32_t kGen11GacbPerfCtrl = 0x4B80;
inline constexpr uint32_t kGen8L3Lra1Gpgpu = 0x4DD4;
inline constexpr uint32_t kMmcdMiscCtrl = 0x4DDC;
constexpr uint32_t gen7_so_num_prims_written(uint32_t n) { return 0x5200 + (n) * 8; }
constexpr uint32_t gen7_so_num_prims_written_udw(uint32_t n) { return 0x5200 + (n) * 8 + 4; }
constexpr uint32_t gen7_so_prim_storage_needed(uint32_t n) { return 0x5240 + (n) * 8; }
constexpr uint32_t gen7_so_prim_storage_needed_udw(uint32_t n) { return 0x5240 + (n) * 8 + 4; }
inline constexpr uint32_t kGen8WmChicken2 = 0x5584;
inline constexpr uint32_t kGen9WmChicken3 = 0x5588;
inline constexpr uint32_t kCacheMode0Gen7 = 0x7000;
inline constexpr uint32_t kCacheMode1 = 0x7004;
inline constexpr uint32_t kGen7GtMode = 0x7008;
inline constexpr uint32_t kGen7CommonSliceChicken1 = 0x7010;
inline constexpr uint32_t kCommonSliceChicken2 = 0x7014;
inline constexpr uint32_t kHizChicken = 0x7018;
inline constexpr uint32_t kGen8L3cntlreg = 0x7034;
inline constexpr uint32_t kHdcChicken0 = 0x7300;
inline constexpr uint32_t kGen8HdcChicken1 = 0x7304;
inline constexpr uint32_t kGen11CommonSliceChicken3 = 0x7304;
inline constexpr uint32_t kGen9SliceCommonEcoChicken1 = 0x731C;
inline constexpr uint32_t kMsgIdleCs = 0x8000;
inline constexpr uint32_t kMsgIdleVcs0 = 0x8004;
inline constexpr uint32_t kMsgIdleVcs1 = 0x8008;
inline constexpr uint32_t kMsgIdleBcs = 0x800C;
inline constexpr uint32_t kMsgIdleVecs0 = 0x8010;
constexpr uint32_t gen10_slice_pgctl_ack(uint32_t slice) { return 0x804c + ((slice) / 3) * 0x34 + ((slice) % 3) * 0x4; }
constexpr uint32_t gen10_ss01_eu_pgctl_ack(uint32_t slice) { return 0x805c + ((slice) / 3) * 0x30 + ((slice) % 3) * 0x8; }
constexpr uint32_t gen10_ss23_eu_pgctl_ack(uint32_t slice) { return 0x8060 + ((slice) / 3) * 0x30 + ((slice) % 3) * 0x8; }
inline constexpr uint32_t kMsgIdleVcs2 = 0x80C0;
inline constexpr uint32_t kMsgIdleVcs3 = 0x80C4;
inline constexpr uint32_t kMsgIdleVcs4 = 0x80C8;
inline constexpr uint32_t kMsgIdleVcs5 = 0x80CC;
inline constexpr uint32_t kMsgIdleVcs6 = 0x80D0;
inline constexpr uint32_t kMsgIdleVcs7 = 0x80D4;
inline constexpr uint32_t kMsgIdleVecs1 = 0x80D8;
inline constexpr uint32_t kMsgIdleVecs2 = 0x80DC;
inline constexpr uint32_t kMsgIdleVecs3 = 0x80E0;
inline constexpr uint32_t kGen10MirrorFuse3 = 0x9118;
inline constexpr uint32_t kGen11EuDisable = 0x9134;
inline constexpr uint32_t kGen11GtSliceEnable = 0x9138;
inline constexpr uint32_t kGen11GtSubsliceDisable = 0x913C;
inline constexpr uint32_t kGen11GtVeboxVdboxDisable = 0x9140;
inline constexpr uint32_t kGen6Ucgctl1 = 0x9400;
inline constexpr uint32_t kGen6Ucgctl2 = 0x9404;
inline constexpr uint32_t kGen6Gdrst = 0x941C;
inline constexpr uint32_t kGen7Misccpctl = 0x9424;
inline constexpr uint32_t kGen8Ucgctl6 = 0x9430;
inline constexpr uint32_t kUnsliceUnitLevelClkgate = 0x9434;
inline constexpr uint32_t kGen11SliceUnitLevelClkgate = 0x94D4;
inline constexpr uint32_t kUnsliceUnitLevelClkgate2 = 0x94E4;
inline constexpr uint32_t kGen11SubsliceUnitLevelClkgate = 0x9524;
inline constexpr uint32_t kGen10DfrRatioEnAndChicken = 0x9550;
inline constexpr uint32_t kGen6Rpnswreq = 0xA008;
inline constexpr uint32_t kGen6RpDownTimeout = 0xA010;
inline constexpr uint32_t kGen6RpInterruptLimits = 0xA014;
inline constexpr uint32_t kGen6Rpstat1 = 0xA01C;
inline constexpr uint32_t kGen6RpControl = 0xA024;
inline constexpr uint32_t kGen6RpUpThreshold = 0xA02C;
inline constexpr uint32_t kGen6RpDownThreshold = 0xA030;
inline constexpr uint32_t kGen6RpCurUpEi = 0xA050;
inline constexpr uint32_t kGen6RpCurUp = 0xA054;
inline constexpr uint32_t kGen6RpPrevUp = 0xA058;
inline constexpr uint32_t kGen6RpCurDownEi = 0xA05C;
inline constexpr uint32_t kGen6RpCurDown = 0xA060;
inline constexpr uint32_t kGen6RpPrevDown = 0xA064;
inline constexpr uint32_t kGen6RpUpEi = 0xA068;
inline constexpr uint32_t kGen6RpDownEi = 0xA06C;
inline constexpr uint32_t kGen6RpIdleHystersis = 0xA070;
inline constexpr uint32_t kGen6RcControl = 0xA090;
inline constexpr uint32_t kGen6RcState = 0xA094;
inline constexpr uint32_t kGen6Rc6WakeRateLimit = 0xA09C;
inline constexpr uint32_t kGen10MediaWakeRateLimit = 0xA0A0;
inline constexpr uint32_t kGen6RcEvaluationInterval = 0xA0A8;
inline constexpr uint32_t kGen6RcIdleHystersis = 0xA0AC;
inline constexpr uint32_t kGen6RcSleep = 0xA0B0;
inline constexpr uint32_t kGen6Rcubmabdtmr = 0xA0B0;
inline constexpr uint32_t kGen6Rc6Threshold = 0xA0B8;
inline constexpr uint32_t kGen9MediaPgIdleHysteresis = 0xA0C4;
inline constexpr uint32_t kGen9RenderPgIdleHysteresis = 0xA0C8;
inline constexpr uint32_t kGen6Pmintrmsk = 0xA168;
inline constexpr uint32_t kGen8MiscCtrl0 = 0xA180;
inline constexpr uint32_t kEcobus = 0xA180;
inline constexpr uint32_t kForcewakeGtGen9 = 0xA188;
inline constexpr uint32_t kGen9PgEnable = 0xA210;
inline constexpr uint32_t kCtcMode = 0xA26C;
inline constexpr uint32_t kForcewakeRenderGen9 = 0xA278;
inline constexpr uint32_t kGen9PwrgtDomainStatus = 0xA2A0;
constexpr uint32_t forcewake_media_vdbox_gen11(uint32_t n) { return 0xa540 + (n) * 4; }
constexpr uint32_t forcewake_media_vebox_gen11(uint32_t n) { return 0xa560 + (n) * 4; }
inline constexpr uint32_t kGen7Sarchkmd = 0xB000;
inline constexpr uint32_t kGen8Garbcntl = 0xB004;
inline constexpr uint32_t kGen9ScratchLncf1 = 0xB008;
constexpr uint32_t gen9_lncfcmocs(uint32_t i) { return 0xb020 + (i) * 4; }
inline constexpr uint32_t kGen8L3sqcreg1 = 0xB100;
inline constexpr uint32_t kGen8L3sqcreg4 = 0xB118;
inline constexpr uint32_t kGen9Scratch1 = 0xB11C;
inline constexpr uint32_t kGen11Scratch2 = 0xB140;
inline constexpr uint32_t kGen11Glblinvl = 0xB404;
inline constexpr uint32_t kGen11LsnUnslcvc = 0xB43C;
inline constexpr uint32_t kGucpmtimestamp = 0xC3E8;
constexpr uint32_t gen9_gfx_mocs(uint32_t i) { return 0xc800 + (i) * 4; }
constexpr uint32_t gen9_mfx0_mocs(uint32_t i) { return 0xc900 + (i) * 4; }
constexpr uint32_t gen9_mfx1_mocs(uint32_t i) { return 0xca00 + (i) * 4; }
constexpr uint32_t gen9_vebox_mocs(uint32_t i) { return 0xcb00 + (i) * 4; }
constexpr uint32_t gen9_blt_mocs(uint32_t i) { return 0xcc00 + (i) * 4; }
inline constexpr uint32_t kGen8HalfSliceChicken1 = 0xE100;
inline constexpr uint32_t kGen8SamplerInstdone = 0xE160;
inline constexpr uint32_t kGen8RowInstdone = 0xE164;
inline constexpr uint32_t kHalfSliceChicken2 = 0xE180;
inline constexpr uint32_t kGen8HalfSliceChicken3 = 0xE184;
inline constexpr uint32_t kGen9HalfSliceChicken5 = 0xE188;
inline constexpr uint32_t kGen10SamplerMode = 0xE18C;
inline constexpr uint32_t kGen9HalfSliceChicken7 = 0xE194;
inline constexpr uint32_t kGen10CacheModeSs = 0xE420;
inline constexpr uint32_t kEuPerfCntl0 = 0xE458;
inline constexpr uint32_t kEuPerfCntl4 = 0xE45C;
inline constexpr uint32_t kGen9RowChicken4 = 0xE48C;
inline constexpr uint32_t kGen9RowChicken3 = 0xE49C;
inline constexpr uint32_t kGen8RowChicken = 0xE4F0;
inline constexpr uint32_t kGen8RowChicken2 = 0xE4F4;
inline constexpr uint32_t kEuPerfCntl1 = 0xE558;
inline constexpr uint32_t kEuPerfCntl5 = 0xE55C;
inline constexpr uint32_t kIclHdcMode = 0xE5F4;
inline constexpr uint32_t kEuPerfCntl2 = 0xE658;
inline constexpr uint32_t kEuPerfCntl6 = 0xE65C;
inline constexpr uint32_t kEuPerfCntl3 = 0xE758;
constexpr uint32_t gen11_mfx2_mocs(uint32_t i) { return 0x10000 + (i) * 4; }
inline constexpr uint32_t kBcsSwctrl = 0x22200;
inline constexpr uint32_t kGfxFlshCntlGen6 = 0x101008;
inline constexpr uint32_t kForcewakeAckGtGen9 = 0x130044;
inline constexpr uint32_t kGen6GtCoreStatus = 0x138060;
inline constexpr uint32_t kGen6GtGfxRc6Locked = 0x138104;
inline constexpr uint32_t kGen6GtGfxRc6 = 0x138108;
constexpr uint32_t gen11_gt_intr_dw(uint32_t x) { return 0x190018 + ((x) * 4); }
inline constexpr uint32_t kGen11RenderCopyIntrEnable = 0x190030;
inline constexpr uint32_t kGen11VcsVecsIntrEnable = 0x190034;
inline constexpr uint32_t kGen11GucSgIntrEnable = 0x190038;
inline constexpr uint32_t kGen11GpmWgboxperfIntrEnable = 0x19003C;
inline constexpr uint32_t kGen11CryptoRsvdIntrEnable = 0x190040;
inline constexpr uint32_t kGen11GunitCsmeIntrEnable = 0x190044;
constexpr uint32_t gen11_intr_identity_reg(uint32_t x) { return 0x190060 + ((x) * 4); }
constexpr uint32_t gen11_iir_reg_selector(uint32_t x) { return 0x190070 + ((x) * 4); }
inline constexpr uint32_t kGen11Rcs0RsvdIntrMask = 0x190090;
inline constexpr uint32_t kGen11BcsRsvdIntrMask = 0x1900A0;
inline constexpr uint32_t kGen11Vcs0Vcs1IntrMask = 0x1900A8;
inline constexpr uint32_t kGen11Vcs2Vcs3IntrMask = 0x1900AC;
inline constexpr uint32_t kGen11Vecs0Vecs1IntrMask = 0x1900D0;
inline constexpr uint32_t kGen11GucSgIntrMask = 0x1900E8;
inline constexpr uint32_t kGen11GpmWgboxperfIntrMask = 0x1900EC;
inline constexpr uint32_t kGen11CryptoRsvdIntrMask = 0x1900F0;
inline constexpr uint32_t kGen11GunitCsmeIntrMask = 0x1900F4;
// --- Core device registers
inline constexpr uint32_t kGen7FfThreadMode = 0x20A0;
inline constexpr uint32_t kHswGttCacheEn = 0x4024;
inline constexpr uint32_t kArbMode = 0x4030;
inline constexpr uint32_t kFpgaDbg = 0x42300;
inline constexpr uint32_t kGen9TimestampOverride = 0x44074;
inline constexpr uint32_t kGen8PcuIsr = 0x444E0;
inline constexpr uint32_t kGen8PcuImr = 0x444E4;
inline constexpr uint32_t kGen8PcuIir = 0x444E8;
inline constexpr uint32_t kGen8PcuIer = 0x444EC;
constexpr uint32_t fence_reg_gen6_lo(uint32_t i) { return 0x100000 + (i) * 8; }
constexpr uint32_t fence_reg_gen6_hi(uint32_t i) { return 0x100000 + (i) * 8 + 4; }
inline constexpr uint32_t kGen6Dsmbase = 0x1080C0;
inline constexpr uint32_t kGen6Gsmbase = 0x108100;
inline constexpr uint32_t kGen6StolenReserved = 0x1082C0;
inline constexpr uint32_t kGen6PcodeData0 = 0x138128;
inline constexpr uint32_t kGen6PcodeData1 = 0x13812C;
// --- Top-level interrupt registers
inline constexpr uint32_t kGen11GuMiscIsr = 0x444F0;
inline constexpr uint32_t kGen11GuMiscImr = 0x444F4;
inline constexpr uint32_t kGen11GuMiscIir = 0x444F8;
inline constexpr uint32_t kGen11GuMiscIer = 0x444FC;
inline constexpr uint32_t kGen11GfxMstrIrq = 0x190010;
// --- PCODE mailbox
inline constexpr uint32_t kGen6PcodeMailbox = 0x138124;
// --- MCHBAR mirror (offsets 0x140000 + MCHBAR offset)
inline constexpr uint32_t kGen6RpStateLimits = 0x145994;
inline constexpr uint32_t kGen6RpStateCap = 0x145998;
inline constexpr uint32_t kGen10FreqInfoRec = 0x145EF0;
// --- Observability (OA) registers
inline constexpr uint32_t kGen8Oactxcontrol = 0x2360;
inline constexpr uint32_t kGen8Oactxid = 0x2364;
inline constexpr uint32_t kGen8OabufferUdw = 0x23B4;
inline constexpr uint32_t kGen8Oacontrol = 0x2B00;
inline constexpr uint32_t kGen8OaDebug = 0x2B04;
inline constexpr uint32_t kGen8Oastatus = 0x2B08;
inline constexpr uint32_t kGen8Oaheadptr = 0x2B0C;
inline constexpr uint32_t kGen8Oatailptr = 0x2B10;
inline constexpr uint32_t kGen8Oabuffer = 0x2B14;
}  // namespace reg

namespace ring {
inline constexpr uint32_t kExcc = 0x28;
inline constexpr uint32_t kTail = 0x30;
inline constexpr uint32_t kHead = 0x34;
inline constexpr uint32_t kStart = 0x38;
inline constexpr uint32_t kCtl = 0x3C;
inline constexpr uint32_t kPsmiCtl = 0x50;
inline constexpr uint32_t kMaxIdle = 0x54;
inline constexpr uint32_t kActhdUdw = 0x5C;
inline constexpr uint32_t kDmaFaddUdw = 0x60;
inline constexpr uint32_t kIpeir = 0x64;
inline constexpr uint32_t kIpehr = 0x68;
inline constexpr uint32_t kInstdone = 0x6C;
inline constexpr uint32_t kInstps = 0x70;
inline constexpr uint32_t kActhd = 0x74;
inline constexpr uint32_t kDmaFadd = 0x78;
inline constexpr uint32_t kHwsPga = 0x80;
inline constexpr uint32_t kCmdBufCctl = 0x84;
inline constexpr uint32_t kId = 0x8C;
inline constexpr uint32_t kNopid = 0x94;
inline constexpr uint32_t kHwstam = 0x98;
inline constexpr uint32_t kMiMode = 0x9C;
inline constexpr uint32_t kImr = 0xA8;
inline constexpr uint32_t kEir = 0xB0;
inline constexpr uint32_t kEmr = 0xB4;
inline constexpr uint32_t kEsr = 0xB8;
inline constexpr uint32_t kInstpm = 0xC0;
inline constexpr uint32_t kCmdCctl = 0xC4;
inline constexpr uint32_t kGen8RPwrClkState = 0xC8;
inline constexpr uint32_t kResetCtl = 0xD0;
inline constexpr uint32_t kBbstate = 0x110;
inline constexpr uint32_t kSbbaddr = 0x114;
inline constexpr uint32_t kSbbstate = 0x118;
inline constexpr uint32_t kSbbaddrUdw = 0x11C;
inline constexpr uint32_t kBbaddr = 0x140;
inline constexpr uint32_t kBbOffset = 0x158;
inline constexpr uint32_t kBbaddrUdw = 0x168;
inline constexpr uint32_t kCcid = 0x180;
inline constexpr uint32_t kBbPerCtxPtr = 0x1C0;
inline constexpr uint32_t kIndirectCtx = 0x1C4;
inline constexpr uint32_t kIndirectCtxOffset = 0x1C8;
inline constexpr uint32_t kExeclistStatusLo = 0x234;
inline constexpr uint32_t kExeclistStatusHi = 0x238;
inline constexpr uint32_t kContextControl = 0x244;
inline constexpr uint32_t kSemaWaitPoll = 0x24C;
constexpr uint32_t gen8_ring_pdp_ldw(uint32_t n) { return 0x270 + (n) * 8; }
constexpr uint32_t gen8_ring_pdp_udw(uint32_t n) { return 0x270 + (n) * 8 + 4; }
inline constexpr uint32_t kModeGen7 = 0x29C;
inline constexpr uint32_t kTimestamp = 0x358;
inline constexpr uint32_t kTimestampUdw = 0x35C;
inline constexpr uint32_t kContextStatusPtr = 0x3A0;
inline constexpr uint32_t kCtxTimestamp = 0x3A8;
inline constexpr uint32_t kMiPredicateResult2 = 0x3BC;
inline constexpr uint32_t kMiPredicateSrc0 = 0x400;
inline constexpr uint32_t kMiPredicateSrc0Udw = 0x404;
inline constexpr uint32_t kMiPredicateSrc1 = 0x408;
inline constexpr uint32_t kMiPredicateSrc1Udw = 0x40C;
inline constexpr uint32_t kMiPredicateData = 0x410;
inline constexpr uint32_t kMiPredicateResult = 0x418;
inline constexpr uint32_t kMiPredicateResult1 = 0x41C;
constexpr uint32_t force_to_nonpriv(uint32_t i) { return (0x4D0) + (i) * 4; }
inline constexpr uint32_t kExeclistSqContents = 0x510;
inline constexpr uint32_t kExeclistControl = 0x550;
constexpr uint32_t gen8_ring_cs_gpr(uint32_t n) { return 0x600 + (n) * 8; }
constexpr uint32_t gen8_ring_cs_gpr_udw(uint32_t n) { return 0x600 + (n) * 8 + 4; }
inline constexpr uint32_t kGen11VcsSfcForcedLock = 0x88C;
inline constexpr uint32_t kGen11VcsSfcLockStatus = 0x890;
inline constexpr uint32_t kGen11VecsSfcUsage = 0x2014;
inline constexpr uint32_t kGen11VecsSfcLockAck = 0x2018;
inline constexpr uint32_t kGen11VecsSfcForcedLock = 0x201C;
}  // namespace ring

namespace field {
inline constexpr RegisterField kGen11RpmConfig0CrystalClockFreqMask{3, 3};
inline constexpr RegisterField kGen9RpmConfig0CrystalClockFreqMask{3, 1};
inline constexpr RegisterField kGen10RpmConfig0CtcShiftParameterMask{1, 2};
inline constexpr RegisterField kGen10GtNoaEnable{9, 1};
inline constexpr RegisterField kRc6CtxInDram{0, 1};
inline constexpr uint32_t kRc6CtxBaseMask = 0xFFFFFFF0;
inline constexpr RegisterField k3dChickenSfProvokingVertexFix{12, 1};
inline constexpr RegisterField k3dChickenSfDisableObjendCull{10, 1};
inline constexpr RegisterField k3dChicken3AaLineQualityFixEnable{5, 1};
inline constexpr RegisterField k3dChicken3SfDisableFastclipCull{5, 1};
inline constexpr RegisterField k3dChicken3SfDisablePipelinedAttrFetch{1, 1};
inline constexpr uint32_t kHswSelectiveReadAddressingShift = 0x2;
inline constexpr uint32_t kHswSelectiveWriteAddressShift = 0x4;
inline constexpr RegisterField kHswWaitForRc6ExitEnable{0, 1};
inline constexpr RegisterField kHswRcsContextEnable{7, 1};
inline constexpr RegisterField kHswRcsInhibit{8, 1};
inline constexpr uint32_t kGen8SelectiveWriteAddressShift = 0x4;
inline constexpr RegisterField kGen8SelectiveWriteAddressingEnable{6, 1};
inline constexpr uint32_t kGen8SelectiveReadSubsliceSelectShift = 0x9;
inline constexpr uint32_t kGen8SelectiveReadSliceSelectShift = 0xB;
inline constexpr RegisterField kGen8SelectiveReadAddressingEnable{13, 1};
inline constexpr RegisterField kGen9PreemptGpgpuSyncSwitchDisable{2, 1};
inline constexpr RegisterField kGen11Enable32PlaneMode{7, 1};
inline constexpr RegisterField kGen9FfscPerctxPreemptCtrl{14, 1};
inline constexpr RegisterField kGen9TsgBarrierAckDisable{8, 1};
inline constexpr RegisterField kGen9PooledEuLoadBalancingFixDisable{10, 1};
inline constexpr RegisterField kFfDopClockGateDisable{1, 1};
inline constexpr RegisterField kGen9Preempt3dObjectLevel{0, 1};
inline constexpr uint32_t kGamwEcoEnable64kIpsField = 0xF;
inline constexpr RegisterField kGamwEcoDevCtxReloadDisable{7, 1};
inline constexpr RegisterField kGamtEcoEnableInPlaceDecompress{18, 1};
inline constexpr RegisterField kGamtChknDisableL3CohPipe{31, 1};
inline constexpr RegisterField kGamtChknDisableDynamicCreditSharing{28, 1};
inline constexpr RegisterField kGamtChknDisableI2mCycleOnWrPort{24, 1};
inline constexpr RegisterField kFaultGttSel{4, 1};
inline constexpr RegisterField kFaultVaHighBits{0, 4};
inline constexpr RegisterField kGen11HashCtrlBit0{0, 1};
inline constexpr RegisterField kGen11HashCtrlBit4{12, 1};
inline constexpr uint32_t kGen8L3Lra1GpgpuDefaultValueBdw = 0x67F1427F;
inline constexpr uint32_t kGen8L3Lra1GpgpuDefaultValueChv = 0x5FF101FF;
inline constexpr uint32_t kGen9L3Lra1GpgpuDefaultValueSkl = 0x67F1427F;
inline constexpr uint32_t kGen9L3Lra1GpgpuDefaultValueBxt = 0x5FF101FF;
inline constexpr RegisterField kMmcdPcla{31, 1};
inline constexpr RegisterField kMmcdHotspotEn{27, 1};
inline constexpr RegisterField kWaitOnDepthStallDoneDisable{5, 1};
inline constexpr RegisterField kGen9FactorInClrValHiz{9, 1};
inline constexpr RegisterField kDisableRepackingForCompression{15, 1};
inline constexpr RegisterField kRcOpFlushEnable{0, 1};
inline constexpr RegisterField kHizRawStallOptDisable{2, 1};
inline constexpr RegisterField kMsaaOptimizationReducDisable{11, 1};
inline constexpr RegisterField kPixelSubspanCollectOptDisable{6, 1};
inline constexpr RegisterField kGen84x4StcOptimizationDisable{6, 1};
inline constexpr RegisterField kGen9PartialResolveInVcDisable{1, 1};
inline constexpr RegisterField kGen7Csc1RhwoOptDisableInRcc{10, 1};
inline constexpr RegisterField kGen9RhwoOptimizationDisable{14, 1};
inline constexpr RegisterField kGen9PbeCompressedHashSelection{13, 1};
inline constexpr RegisterField kGen9DisableGatherAtSetShaderCommonSlice{12, 1};
inline constexpr RegisterField kGen8SbeDisableReplayBufOptimization{8, 1};
inline constexpr RegisterField kGen8Csc2SbeVueCacheConservative{0, 1};
inline constexpr RegisterField kChvHz8x8ModeIn1x{15, 1};
inline constexpr RegisterField kHzDepthTestLeGeOptDisable{13, 1};
inline constexpr RegisterField kBdwHizPowerCompilerClockGatingDisable{3, 1};
inline constexpr RegisterField kGen8Errdetbctrl{9, 1};
inline constexpr RegisterField kHdcForceCsrNonCoherentOvrDisable{15, 1};
inline constexpr RegisterField kHdcFenceDestSlmDisable{14, 1};
inline constexpr RegisterField kHdcDonotFetchMemWhenMasked{11, 1};
inline constexpr RegisterField kHdcForceContextSaveRestoreNonCoherent{5, 1};
inline constexpr RegisterField kHdcForceNonCoherent{4, 1};
inline constexpr RegisterField kHdcBarrierPerformanceDisable{10, 1};
inline constexpr RegisterField kGen9PgctlSsbEu311Ack{14, 1};
inline constexpr RegisterField kGen9PgctlSsbEu210Ack{12, 1};
inline constexpr RegisterField kGen9PgctlSsbEu19Ack{10, 1};
inline constexpr RegisterField kGen9PgctlSsbEu08Ack{8, 1};
inline constexpr RegisterField kGen9PgctlSsaEu311Ack{6, 1};
inline constexpr RegisterField kGen9PgctlSsaEu210Ack{4, 1};
inline constexpr RegisterField kGen9PgctlSsaEu19Ack{2, 1};
inline constexpr RegisterField kGen9PgctlSsaEu08Ack{0, 1};
inline constexpr RegisterField kMsgIdleFwMask{9, 5};
inline constexpr uint32_t kMsgIdleFwShift = 0x9;
inline constexpr uint32_t kGen10L3bankPairCount = 0x4;
inline constexpr uint32_t kGen10L3bankMask = 0xF;
inline constexpr RegisterField kGen8EuDis0S1Mask{24, 8};
inline constexpr RegisterField kGen8EuDis0S0Mask{0, 24};
inline constexpr RegisterField kGen11EuDisMask{0, 8};
inline constexpr RegisterField kGen11GtSEnaMask{0, 8};
inline constexpr RegisterField kGen11GtVeboxDisableMask{16, 4};
inline constexpr RegisterField kGen11GtVdboxDisableMask{0, 8};
inline constexpr RegisterField kGen6GamunitClockGateDisable{22, 1};
inline constexpr RegisterField kGen6EuTcunitClockGateDisable{16, 1};
inline constexpr RegisterField kGen6BlbunitClockGateDisable{5, 1};
inline constexpr RegisterField kGen6CsunitClockGateDisable{7, 1};
inline constexpr RegisterField kGen6VfunitClockGateDisable{31, 1};
inline constexpr RegisterField kGen7VdsunitClockGateDisable{30, 1};
inline constexpr RegisterField kGen7TdlunitClockGateDisable{22, 1};
inline constexpr RegisterField kGen6RczunitClockGateDisable{13, 1};
inline constexpr RegisterField kGen6RcpbunitClockGateDisable{12, 1};
inline constexpr RegisterField kGen6RccunitClockGateDisable{11, 1};
inline constexpr RegisterField kGen6GrdomFull{0, 1};
inline constexpr RegisterField kGen6GrdomRender{1, 1};
inline constexpr RegisterField kGen6GrdomMedia{2, 1};
inline constexpr RegisterField kGen6GrdomBlt{3, 1};
inline constexpr RegisterField kGen6GrdomVecs{4, 1};
inline constexpr RegisterField kGen9GrdomGuc{5, 1};
inline constexpr RegisterField kGen8GrdomMedia2{7, 1};
inline constexpr RegisterField kGen11GrdomSfc3{20, 1};
inline constexpr RegisterField kGen11GrdomSfc2{19, 1};
inline constexpr RegisterField kGen11GrdomSfc1{18, 1};
inline constexpr RegisterField kGen11GrdomSfc0{17, 1};
inline constexpr RegisterField kGen11GrdomVecs4{16, 1};
inline constexpr RegisterField kGen11GrdomVecs3{15, 1};
inline constexpr RegisterField kGen11GrdomVecs2{14, 1};
inline constexpr RegisterField kGen11GrdomVecs{13, 1};
inline constexpr RegisterField kGen11GrdomMedia8{12, 1};
inline constexpr RegisterField kGen11GrdomMedia7{11, 1};
inline constexpr RegisterField kGen11GrdomMedia6{10, 1};
inline constexpr RegisterField kGen11GrdomMedia5{9, 1};
inline constexpr RegisterField kGen11GrdomMedia4{8, 1};
inline constexpr RegisterField kGen11GrdomMedia3{7, 1};
inline constexpr RegisterField kGen11GrdomMedia2{6, 1};
inline constexpr RegisterField kGen11GrdomMedia{5, 1};
inline constexpr RegisterField kGen11GrdomGuc{3, 1};
inline constexpr RegisterField kGen11GrdomBlt{2, 1};
inline constexpr RegisterField kGen7DopClockGateEnable{0, 1};
inline constexpr RegisterField kGen8DopClockGateCfclkEnable{2, 1};
inline constexpr RegisterField kGen8DopClockGateGucEnable{4, 1};
inline constexpr RegisterField kGen8DopClockGateMediaEnable{6, 1};
inline constexpr RegisterField kGen8GapsunitClockGateDisable{24, 1};
inline constexpr RegisterField kGen8SdeunitClockGateDisable{14, 1};
inline constexpr RegisterField kGen8HdcunitClockGateDisableHdcreq{28, 1};
inline constexpr RegisterField kVfunitClkgateDis{20, 1};
inline constexpr RegisterField kCg3ddiscfegClkgateDis{17, 1};
inline constexpr RegisterField kGamediaClkgateDis{11, 1};
inline constexpr RegisterField kHsunitClkgateDis{8, 1};
inline constexpr RegisterField kVsunitClkgateDis{3, 1};
inline constexpr RegisterField kVsunitClkgateDisTgl{19, 1};
inline constexpr RegisterField kPsdunitClkgateDis{5, 1};
inline constexpr RegisterField kDssRouterClkgateDis{28, 1};
inline constexpr RegisterField kGwunitClkgateDis{16, 1};
inline constexpr RegisterField kDfrDisable{9, 1};
inline constexpr RegisterField kGen6TurboDisable{31, 1};
inline constexpr uint32_t kGen9SwReqUnsliceRatioShift = 0x17;
inline constexpr RegisterField kGen6CagfMask{8, 7};
inline constexpr RegisterField kHswCagfMask{7, 7};
inline constexpr RegisterField kGen9CagfMask{23, 9};
inline constexpr RegisterField kGen6RpMediaTurbo{11, 1};
inline constexpr RegisterField kGen6RpMediaHwMode{9, 1};
inline constexpr RegisterField kGen6RpMediaIsGfx{8, 1};
inline constexpr RegisterField kGen6RpEnable{7, 1};
inline constexpr uint32_t kGen6RpswctlShift = 0x9;
inline constexpr uint32_t kGen6RpEiMask = 0xFFFFFF;
inline constexpr uint32_t kRcSwTargetStateShift = 0x10;
inline constexpr RegisterField kGen8PmintrDisableRedirectToGuc{31, 1};
inline constexpr RegisterField kAratExpiredIntrmsk{9, 1};
inline constexpr RegisterField kForcewakeMtEnable{5, 1};
inline constexpr RegisterField kGen9RenderPgEnable{0, 1};
inline constexpr RegisterField kGen9MediaPgEnable{1, 1};
inline constexpr RegisterField kGen11MediaSamplerPgEnable{2, 1};
inline constexpr RegisterField kCtcShiftParameterMask{1, 2};
inline constexpr RegisterField kCtcSourceParameterMask{0, 1};
inline constexpr RegisterField kGen9PwrgtMediaStatusMask{0, 1};
inline constexpr RegisterField kGen9PwrgtRenderStatusMask{1, 1};
inline constexpr RegisterField kGen7DisableDemandPrefetch{31, 1};
inline constexpr RegisterField kGen7DisableSamplerPrefetch{30, 1};
inline constexpr RegisterField kGen11ArbitrationPrioOrderMask{22, 6};
inline constexpr RegisterField kGen9GapsTsvCreditDisable{7, 1};
inline constexpr RegisterField kGen11HashCtrlExclMask{0, 7};
inline constexpr RegisterField kGen9LncfNoniaCoherentAtomicsEnable{0, 1};
inline constexpr RegisterField kGen11LqscCleanEvictDisable{6, 1};
inline constexpr RegisterField kGen8LqscRoPerfDis{27, 1};
inline constexpr RegisterField kGen8LqscFlushCoherentLines{21, 1};
inline constexpr RegisterField kGen8LqsqNoniaCoherentAtomicsEnable{22, 1};
inline constexpr RegisterField kEvictionPerfFixEnable{8, 1};
inline constexpr RegisterField kGen11CoherentPartialWriteMergeEnable{19, 1};
inline constexpr RegisterField kGen11BankHashAddrExclBit0{5, 1};
inline constexpr RegisterField kGen11LsnUnslcvcGafsHalfCl2Maxalloc{9, 1};
inline constexpr RegisterField kGen11LsnUnslcvcGafsHalfSfMaxalloc{7, 1};
inline constexpr RegisterField kGen7SingleSubscanDispatchEnable{10, 1};
inline constexpr RegisterField kGen7SbeSsCacheDispatchPortSharingDisable{4, 1};
inline constexpr RegisterField kGen7PsdSinglePortDispatchEnable{3, 1};
inline constexpr RegisterField kGen8StPoDisable{13, 1};
inline constexpr RegisterField kHswSampleCPerformance{9, 1};
inline constexpr RegisterField kGen8CentroidPixelOptDis{8, 1};
inline constexpr RegisterField kGen9DisableOclOobSuppressLogic{5, 1};
inline constexpr RegisterField kGen8SamplerPowerBypassDis{1, 1};
inline constexpr RegisterField kGen9DgMirrorFixEnable{5, 1};
inline constexpr RegisterField kGen9CcsTlbPrefetchEnable{3, 1};
inline constexpr RegisterField kEnableSmallpl{15, 1};
inline constexpr RegisterField kScDisablePowerOptimizationEbb{9, 1};
inline constexpr RegisterField kGen11SamplerEnableHeadlessMsg{5, 1};
inline constexpr RegisterField kGen11IndirectStateBaseAddrOverride{0, 1};
inline constexpr RegisterField kGen9SamplerHashCompressedReadAddr{8, 1};
inline constexpr RegisterField kGen9EnableYv12Bugfix{4, 1};
inline constexpr RegisterField kGen9EnableGpgpuPreemption{2, 1};
inline constexpr RegisterField kEnableEuCountForTdlFlush{10, 1};
inline constexpr RegisterField kDisableEcc{5, 1};
inline constexpr RegisterField kFloatBlendOptimizationEnable{4, 1};
inline constexpr RegisterField kEnablePrefetchIntoIc{3, 1};
inline constexpr RegisterField kDisablePrefetchIntoIc{3, 1};
inline constexpr RegisterField kGen11DisPick2ndEu{7, 1};
inline constexpr RegisterField kThreadExArbMode{2, 2};
inline constexpr RegisterField kHswRowChicken3L3GlobalAtomicsDisable{6, 1};
inline constexpr RegisterField kFlowControlEnable{15, 1};
inline constexpr RegisterField kUgmBackupMode{13, 1};
inline constexpr RegisterField kMdqArbitrationMode{12, 1};
inline constexpr RegisterField kPartialInstructionShootdownDisable{8, 1};
inline constexpr RegisterField kStallDopGatingDisable{5, 1};
inline constexpr RegisterField kThrottle125{2, 3};
inline constexpr RegisterField kDisableEarlyEot{1, 1};
inline constexpr RegisterField kBcsSrcY{0, 1};
inline constexpr RegisterField kBcsDstY{1, 1};
inline constexpr RegisterField kGfxFlshCntlEn{0, 1};
inline constexpr RegisterField kForcewakeKernel{0, 1};
inline constexpr RegisterField kForcewakeUser{1, 1};
inline constexpr RegisterField kForcewakeKernelFallback{15, 1};
inline constexpr uint32_t kGen6RcnMask = 0x7;
inline constexpr uint32_t kGen6Rc0 = 0x0;
inline constexpr uint32_t kGen6Rc3 = 0x2;
inline constexpr uint32_t kGen6Rc6 = 0x3;
inline constexpr uint32_t kGen6Rc7 = 0x4;
inline constexpr RegisterField kEngine1Mask{16, 16};
inline constexpr RegisterField kEngine0Mask{0, 16};
inline constexpr RegisterField kGen11IntrDataValid{31, 1};
inline constexpr uint32_t kOtherGucInstance = 0x0;
inline constexpr uint32_t kOtherGtpmInstance = 0x1;
inline constexpr uint32_t kOtherGscHeci2Instance = 0x3;
inline constexpr uint32_t kOtherKcrInstance = 0x4;
inline constexpr uint32_t kOtherGscInstance = 0x6;
inline constexpr uint32_t kOtherMediaGucInstance = 0x10;
inline constexpr uint32_t kOtherMediaGtpmInstance = 0x11;
inline constexpr uint32_t kGen7FfSchedMask = 0x77070;
inline constexpr RegisterField kGen8FfDsRefCntFfme{19, 1};
inline constexpr RegisterField kGen7FfVsRefCntFfme{15, 1};
inline constexpr uint32_t kGttCacheEnAll = 0xF0007FFF;
inline constexpr RegisterField kArbModeSwizzleSnb{4, 1};
inline constexpr RegisterField kArbModeSwizzleIvb{5, 1};
inline constexpr RegisterField kFpgaDbgRmNoclaim{31, 1};
inline constexpr uint32_t kGen9TimestampOverrideUsCounterDividerShift = 0x0;
inline constexpr uint32_t kGen9TimestampOverrideUsCounterDividerMask = 0x3FF;
inline constexpr uint32_t kGen9TimestampOverrideUsCounterDenominatorShift = 0xC;
inline constexpr uint32_t kGen6FencePitchShift = 0x20;
inline constexpr uint32_t kGen7FenceMaxPitchVal = 0x800;
inline constexpr RegisterField kGen6BdsmMask{20, 12};
inline constexpr RegisterField kGen11BdsmMask{20, 44};
inline constexpr RegisterField kGen6StolenReserved512k{4, 1};
inline constexpr RegisterField kGen7StolenReservedSizeMask{5, 1};
inline constexpr RegisterField kGen7StolenReserved256k{5, 1};
inline constexpr RegisterField kGen8StolenReserved2m{7, 1};
inline constexpr RegisterField kGen6StolenReservedEnable{0, 1};
inline constexpr uint32_t kGen6PcodeFreqIaRatioShift = 0x8;
inline constexpr uint32_t kGen6PcodeFreqRingRatioShift = 0x10;
inline constexpr RegisterField kGen11GuMiscGse{27, 1};
inline constexpr RegisterField kGen11MasterIrq{31, 1};
inline constexpr RegisterField kGen11PcuIrq{30, 1};
inline constexpr RegisterField kGen11GuMiscIrq{29, 1};
inline constexpr RegisterField kGen11DisplayIrq{16, 1};
inline constexpr RegisterField kGen11GtDw1Irq{1, 1};
inline constexpr RegisterField kGen11GtDw0Irq{0, 1};
inline constexpr RegisterField kGen6PcodeReady{31, 1};
inline constexpr RegisterField kGen6PcodeMbParam2{16, 8};
inline constexpr RegisterField kGen6PcodeMbParam1{8, 8};
inline constexpr RegisterField kGen6PcodeMbCommand{0, 8};
inline constexpr uint32_t kGen6PcodeErrorMask = 0xFF;
inline constexpr uint32_t kGen6PcodeSuccess = 0x0;
inline constexpr uint32_t kGen6PcodeIllegalCmd = 0x1;
inline constexpr uint32_t kGen6PcodeMinFreqTableGtRatioOutOfRange = 0x2;
inline constexpr uint32_t kGen6PcodeTimeout = 0x3;
inline constexpr uint32_t kGen6PcodeUnimplementedCmd = 0xFF;
inline constexpr uint32_t kGen7PcodeTimeout = 0x2;
inline constexpr uint32_t kGen7PcodeIllegalData = 0x3;
inline constexpr uint32_t kGen11PcodeIllegalSubcommand = 0x4;
inline constexpr uint32_t kGen11PcodeLocked = 0x6;
inline constexpr uint32_t kGen11PcodeRejected = 0x11;
inline constexpr uint32_t kGen7PcodeMinFreqTableGtRatioOutOfRange = 0x10;
inline constexpr uint32_t kGen6PcodeWriteRc6vids = 0x4;
inline constexpr uint32_t kGen6PcodeReadRc6vids = 0x5;
inline constexpr uint32_t kBdwPcodeDisplayFreqChangeReq = 0x18;
inline constexpr uint32_t kGen9PcodeReadMemLatency = 0x6;
inline constexpr RegisterField kGen9MemLatencyLevel37Mask{24, 8};
inline constexpr RegisterField kGen9MemLatencyLevel26Mask{16, 8};
inline constexpr RegisterField kGen9MemLatencyLevel15Mask{8, 8};
inline constexpr RegisterField kGen9MemLatencyLevel04Mask{0, 8};
inline constexpr uint32_t kSklPcodeLoadHdcpKeys = 0x5;
inline constexpr uint32_t kSklPcodeCdclkControl = 0x7;
inline constexpr uint32_t kSklCdclkPrepareForChange = 0x3;
inline constexpr uint32_t kSklCdclkReadyForChange = 0x1;
inline constexpr uint32_t kGen6PcodeWriteMinFreqTable = 0x8;
inline constexpr uint32_t kGen6PcodeReadMinFreqTable = 0x9;
inline constexpr uint32_t kGen6ReadOcParams = 0xC;
inline constexpr uint32_t kIclPcodeMemSubsysystemInfo = 0xD;
inline constexpr uint32_t kDisplayToPcodeCdclkMax = 0x28D;
inline constexpr RegisterField kDisplayToPcodeVoltageMask{0, 2};
inline constexpr RegisterField kDisplayToPcodeCdclkValid{27, 1};
inline constexpr RegisterField kDisplayToPcodePipeCountValid{31, 1};
inline constexpr RegisterField kDisplayToPcodeCdclkMask{16, 10};
inline constexpr RegisterField kDisplayToPcodePipeCountMask{28, 3};
inline constexpr uint32_t kIclPcodeSagvDeMemSsConfig = 0xE;
inline constexpr RegisterField kIclPcodeRepQgvMask{0, 2};
inline constexpr RegisterField kAdlsPcodeRepPsfMask{2, 2};
inline constexpr RegisterField kIclPcodeReqQgvPtMask{0, 8};
inline constexpr RegisterField kAdlsPcodeReqPsfPtMask{8, 3};
inline constexpr uint32_t kGen6PcodeReadDComp = 0x10;
inline constexpr uint32_t kGen6PcodeWriteDComp = 0x11;
inline constexpr uint32_t kIclPcodeExitTccold = 0x12;
inline constexpr uint32_t kHswPcodeDeWriteFreqReq = 0x17;
inline constexpr uint32_t kDisplayIpsControl = 0x19;
inline constexpr uint32_t kTglPcodeTccold = 0x26;
inline constexpr RegisterField kTglPcodeExitTccoldDataLExitFailed{0, 1};
inline constexpr uint32_t kTglPcodeExitTccoldDataLBlockReq = 0x0;
inline constexpr RegisterField kTglPcodeExitTccoldDataLUnblockReq{0, 1};
inline constexpr RegisterField kIpsPcodeControl{30, 1};
inline constexpr uint32_t kHswPcodeDynamicDutyCycleControl = 0x1A;
inline constexpr uint32_t kGen9PcodeSagvControl = 0x21;
inline constexpr uint32_t kGen9SagvDisable = 0x0;
inline constexpr uint32_t kGen9SagvIsDisabled = 0x1;
inline constexpr uint32_t kGen9SagvEnable = 0x3;
inline constexpr uint32_t kPcodePowerSetup = 0x7C;
inline constexpr uint32_t kPowerSetupSubcommandReadI1 = 0x4;
inline constexpr uint32_t kPowerSetupSubcommandWriteI1 = 0x5;
inline constexpr RegisterField kPowerSetupI1Watts{31, 1};
inline constexpr uint32_t kPowerSetupI1Shift = 0x6;
inline constexpr RegisterField kPowerSetupI1DataMask{0, 16};
inline constexpr uint32_t kPowerSetupSubcommandG8Enable = 0x6;
inline constexpr uint32_t kPcodeMboxFcScReadFusedP0 = 0x0;
inline constexpr uint32_t kPcodeMboxFcScReadFusedPn = 0x1;
inline constexpr uint32_t kPcodeMboxDomainNone = 0x0;
inline constexpr uint32_t kPcodeMboxDomainMediaff = 0x3;
inline constexpr RegisterField kRp0CapMask{0, 8};
inline constexpr RegisterField kRp1CapMask{8, 8};
inline constexpr RegisterField kRpnCapMask{16, 8};
inline constexpr RegisterField kRpeMask{8, 8};
inline constexpr uint32_t kGen8OaTimerPeriodMask = 0x3F;
inline constexpr uint32_t kGen8OaTimerPeriodShift = 0x2;
inline constexpr RegisterField kGen8OaTimerEnable{1, 1};
inline constexpr RegisterField kGen8OaCounterResume{0, 1};
inline constexpr uint32_t kGen8OaReportFormatShift = 0x2;
inline constexpr RegisterField kGen8OaSpecificContextEnable{1, 1};
inline constexpr RegisterField kGen8OaCounterEnable{0, 1};
inline constexpr RegisterField kGen9OaDebugDisableClkRatioReports{5, 1};
inline constexpr RegisterField kGen9OaDebugIncludeClkRatio{6, 1};
inline constexpr RegisterField kGen9OaDebugDisableGo10Reports{2, 1};
inline constexpr RegisterField kGen9OaDebugDisableCtxSwitchReports{1, 1};
inline constexpr RegisterField kGen8OastatusTailPointerWrap{17, 1};
inline constexpr RegisterField kGen8OastatusHeadPointerWrap{16, 1};
inline constexpr RegisterField kGen8OastatusOverrunStatus{3, 1};
inline constexpr RegisterField kGen8OastatusCounterOverflow{2, 1};
inline constexpr RegisterField kGen8OastatusOabufferOverflow{1, 1};
inline constexpr RegisterField kGen8OastatusReportLost{0, 1};
inline constexpr uint32_t kGen8OaheadptrMask = 0xFFFFFFC0;
inline constexpr uint32_t kGen8OatailptrMask = 0xFFFFFFC0;
inline constexpr RegisterField kOabufferSize256k{3, 1};
inline constexpr RegisterField kGen8OabufferMemSelectGgtt{0, 1};
inline constexpr uint32_t kTailAddr = 0x1FFFF8;
inline constexpr uint32_t kHeadWrapCount = 0xFFE00000;
inline constexpr uint32_t kHeadWrapOne = 0x200000;
inline constexpr uint32_t kHeadAddr = 0x1FFFFC;
inline constexpr RegisterField kHeadWaitI8xx{0, 1};
inline constexpr uint32_t kRingNrPages = 0x1FF000;
inline constexpr uint32_t kRingReportMask = 0x6;
inline constexpr uint32_t kRingReport64k = 0x2;
inline constexpr uint32_t kRingReport128k = 0x4;
inline constexpr uint32_t kRingNoReport = 0x0;
inline constexpr uint32_t kRingValidMask = 0x1;
inline constexpr uint32_t kRingValid = 0x1;
inline constexpr uint32_t kRingInvalid = 0x0;
inline constexpr RegisterField kRingWait{11, 1};
inline constexpr RegisterField kRingWaitSemaphore{10, 1};
inline constexpr RegisterField kGen8RcSemaIdleMsgDisable{12, 1};
inline constexpr RegisterField kGen8FfDopClockGateDisable{10, 1};
inline constexpr RegisterField kGen6BsdGoIndicator{4, 1};
inline constexpr RegisterField kGen6BsdSleepIndicator{3, 1};
inline constexpr RegisterField kGen6BsdSleepFlushDisable{2, 1};
inline constexpr RegisterField kGen6PsmiSleepMsgDisable{0, 1};
inline constexpr RegisterField kAsyncFlipPerfDisable{14, 1};
inline constexpr RegisterField kMiFlushEnable{12, 1};
inline constexpr RegisterField kTglNestedBbEn{12, 1};
inline constexpr RegisterField kModeIdle{9, 1};
inline constexpr RegisterField kStopRing{8, 1};
inline constexpr RegisterField kVsTimerDispatch{6, 1};
inline constexpr RegisterField kGen8RpcsEnable{31, 1};
inline constexpr RegisterField kGen8RpcsSCntEnable{18, 1};
inline constexpr uint32_t kGen8RpcsSCntShift = 0xF;
inline constexpr uint32_t kGen11RpcsSCntShift = 0xC;
inline constexpr RegisterField kGen8RpcsSsCntEnable{11, 1};
inline constexpr uint32_t kGen8RpcsSsCntShift = 0x8;
inline constexpr uint32_t kGen8RpcsEuMaxShift = 0x4;
inline constexpr uint32_t kGen8RpcsEuMinShift = 0x0;
inline constexpr RegisterField kResetCtlCatError{2, 1};
inline constexpr RegisterField kResetCtlReadyToReset{1, 1};
inline constexpr RegisterField kResetCtlRequestReset{0, 1};
inline constexpr RegisterField kRingBbPpgtt{5, 1};
inline constexpr RegisterField kCcidEn{0, 1};
inline constexpr RegisterField kCcidExtendedStateRestore{2, 1};
inline constexpr RegisterField kCcidExtendedStateSave{3, 1};
inline constexpr RegisterField kPerCtxBbForce{2, 1};
inline constexpr RegisterField kPerCtxBbValid{0, 1};
inline constexpr RegisterField kCtxCtrlEngineCtxRestoreInhibit{0, 1};
inline constexpr RegisterField kCtxCtrlRsCtxEnable{1, 1};
inline constexpr RegisterField kCtxCtrlEngineCtxSaveInhibit{2, 1};
inline constexpr RegisterField kCtxCtrlInhibitSynCtxSwitch{3, 1};
inline constexpr RegisterField kGfxRunListEnable{15, 1};
inline constexpr RegisterField kGfxInterruptSteering{14, 1};
inline constexpr RegisterField kGfxTlbInvalidateExplicit{13, 1};
inline constexpr RegisterField kGfxSurfaceFaultEnable{12, 1};
inline constexpr RegisterField kGfxReplayMode{11, 1};
inline constexpr RegisterField kGfxPsmiGranularity{10, 1};
inline constexpr RegisterField kGfxPpgttEnable{9, 1};
inline constexpr RegisterField kGen8GfxPpgtt48b{7, 1};
inline constexpr RegisterField kGfxForwardVblankAlways{5, 1};
inline constexpr RegisterField kGen11GfxDisableLegacyMode{3, 1};
inline constexpr RegisterField kLowerSliceEnabled{0, 1};
inline constexpr RegisterField kRingForceToNonprivDeny{30, 1};
inline constexpr RegisterField kRingForceToNonprivAddressMask{2, 24};
inline constexpr RegisterField kRingForceToNonprivAccessRd{28, 1};
inline constexpr RegisterField kRingForceToNonprivRange4{0, 1};
inline constexpr uint32_t kRingMaxNonprivSlots = 0xC;
inline constexpr RegisterField kElCtrlLoad{0, 1};
inline constexpr RegisterField kGen11VcsSfcForcedLockBit{0, 1};
inline constexpr RegisterField kGen11VcsSfcUsageBit{0, 1};
inline constexpr RegisterField kGen11VcsSfcLockAckBit{1, 1};
inline constexpr RegisterField kGen11VecsSfcUsageBit{0, 1};
inline constexpr RegisterField kGen11VecsSfcLockAckBit{0, 1};
inline constexpr RegisterField kGen11VecsSfcForcedLockBit{0, 1};
}  // namespace field

namespace genxml {
inline constexpr uint32_t kInstdone1 = 0x206C;   // 1 dword(s), gen110
inline constexpr RegisterField kInstdone1_Prb0RingEnable{0, 1};
inline constexpr RegisterField kInstdone1_VfgDone{1, 1};
inline constexpr RegisterField kInstdone1_VsDone{2, 1};
inline constexpr RegisterField kInstdone1_HsDone{3, 1};
inline constexpr RegisterField kInstdone1_TeDone{4, 1};
inline constexpr RegisterField kInstdone1_DsDone{5, 1};
inline constexpr RegisterField kInstdone1_GsDone{6, 1};
inline constexpr RegisterField kInstdone1_SolDone{7, 1};
inline constexpr RegisterField kInstdone1_ClDone{8, 1};
inline constexpr RegisterField kInstdone1_SfDone{9, 1};
inline constexpr RegisterField kInstdone1_Tdg1Done{11, 1};
inline constexpr RegisterField kInstdone1_Tdg0Done{12, 1};
inline constexpr RegisterField kInstdone1_UrbmDone{13, 1};
inline constexpr RegisterField kInstdone1_SvgDone{14, 1};
inline constexpr RegisterField kInstdone1_GafsDone{15, 1};
inline constexpr RegisterField kInstdone1_VfeDone{16, 1};
inline constexpr RegisterField kInstdone1_Tsg0Done{17, 1};
inline constexpr RegisterField kInstdone1_GafmDone{18, 1};
inline constexpr RegisterField kInstdone1_GamDone{19, 1};
inline constexpr RegisterField kInstdone1_RsDone{20, 1};
inline constexpr RegisterField kInstdone1_CsDone{21, 1};
inline constexpr RegisterField kInstdone1_SdeDone{22, 1};
inline constexpr RegisterField kInstdone1_RccfbcCsDone{23, 1};
inline constexpr RegisterField kInstdone1_Tsg1Done{24, 1};
inline constexpr uint32_t k3dChicken3 = 0x2090;   // 1 dword(s), gen110
inline constexpr RegisterField k3dChicken3_AaLineQualityFix{5, 1};
inline constexpr RegisterField k3dChicken3_AaLineQualityFixMask{21, 1};
inline constexpr uint32_t kCsDebugMode2 = 0x20D8;   // 1 dword(s), gen90
inline constexpr RegisterField kCsDebugMode2_3dRenderingInstructionDisable{0, 1};
inline constexpr RegisterField kCsDebugMode2_MediaInstructionDisable{1, 1};
inline constexpr RegisterField kCsDebugMode2_ConstantBufferAddressOffsetDisable{4, 1};
inline constexpr RegisterField kCsDebugMode2_DisableGatherAtSetShader{7, 1};
inline constexpr RegisterField kCsDebugMode2_3dRenderingInstructionDisableMask{16, 1};
inline constexpr RegisterField kCsDebugMode2_MediaInstructionDisableMask{17, 1};
inline constexpr RegisterField kCsDebugMode2_ConstantBufferAddressOffsetDisableMask{20, 1};
inline constexpr RegisterField kCsDebugMode2_DisableGatherAtSetShaderMask{23, 1};
inline constexpr uint32_t kCsInvocationCount = 0x2290;   // 2 dword(s), gen70
inline constexpr uint32_t kHsInvocationCount = 0x2300;   // 2 dword(s), gen70
inline constexpr uint32_t kDsInvocationCount = 0x2308;   // 2 dword(s), gen70
inline constexpr uint32_t kIaVerticesCount = 0x2310;   // 2 dword(s), gen70
inline constexpr uint32_t kIaPrimitivesCount = 0x2318;   // 2 dword(s), gen70
inline constexpr uint32_t kVsInvocationCount = 0x2320;   // 2 dword(s), gen70
inline constexpr uint32_t kGsInvocationCount = 0x2328;   // 2 dword(s), gen70
inline constexpr uint32_t kGsPrimitivesCount = 0x2330;   // 2 dword(s), gen70
inline constexpr uint32_t kClInvocationCount = 0x2338;   // 2 dword(s), gen70
inline constexpr uint32_t kClPrimitivesCount = 0x2340;   // 2 dword(s), gen70
inline constexpr uint32_t kPsInvocationCount = 0x2348;   // 2 dword(s), gen70
inline constexpr uint32_t kGpgpuDispatchdimx = 0x2500;   // 1 dword(s), gen70
inline constexpr uint32_t kGpgpuDispatchdimy = 0x2504;   // 1 dword(s), gen70
inline constexpr uint32_t kGpgpuDispatchdimz = 0x2508;   // 1 dword(s), gen70
inline constexpr uint32_t kCsChicken1 = 0x2580;   // 1 dword(s), gen110
inline constexpr RegisterField kCsChicken1_ReplayMode{0, 1};
inline constexpr RegisterField kCsChicken1_MediaAndGpgpuPreEmptionControl{1, 2};
inline constexpr RegisterField kCsChicken1_DisablePreemptionAndHighPriorityPausingDueTo3dprimitiveCommand{10, 1};
inline constexpr RegisterField kCsChicken1_ReplayModeMask{16, 1};
inline constexpr RegisterField kCsChicken1_MediaAndGpgpuPreEmptionControlMask{17, 2};
inline constexpr RegisterField kCsChicken1_DisablePreemptionAndHighPriorityPausingDueTo3dprimitiveCommandMask{26, 1};
inline constexpr uint32_t kSoNumPrimsWritten0 = 0x5200;   // 2 dword(s), gen70
inline constexpr uint32_t kSoNumPrimsWritten1 = 0x5208;   // 2 dword(s), gen70
inline constexpr uint32_t kSoNumPrimsWritten2 = 0x5210;   // 2 dword(s), gen70
inline constexpr uint32_t kSoNumPrimsWritten3 = 0x5218;   // 2 dword(s), gen70
inline constexpr uint32_t kSoPrimStorageNeeded0 = 0x5240;   // 2 dword(s), gen70
inline constexpr uint32_t kSoPrimStorageNeeded1 = 0x5248;   // 2 dword(s), gen70
inline constexpr uint32_t kSoPrimStorageNeeded2 = 0x5250;   // 2 dword(s), gen70
inline constexpr uint32_t kSoPrimStorageNeeded3 = 0x5258;   // 2 dword(s), gen70
inline constexpr uint32_t kSoWriteOffset0 = 0x5280;   // 1 dword(s), gen70
inline constexpr RegisterField kSoWriteOffset0_WriteOffset{2, 30};
inline constexpr uint32_t kSoWriteOffset1 = 0x5284;   // 1 dword(s), gen70
inline constexpr RegisterField kSoWriteOffset1_WriteOffset{2, 30};
inline constexpr uint32_t kSoWriteOffset2 = 0x5288;   // 1 dword(s), gen70
inline constexpr RegisterField kSoWriteOffset2_WriteOffset{2, 30};
inline constexpr uint32_t kSoWriteOffset3 = 0x528C;   // 1 dword(s), gen70
inline constexpr RegisterField kSoWriteOffset3_WriteOffset{2, 30};
inline constexpr uint32_t kCacheMode0 = 0x7000;   // 1 dword(s), gen110
inline constexpr RegisterField kCacheMode0_DisableByteSharingFor3dTyfLod1SurfacesFor3264128Bpp{0, 1};
inline constexpr RegisterField kCacheMode0_DisableClockGatingInThePixelBackend{1, 1};
inline constexpr RegisterField kCacheMode0_HierarchicalZDisable{3, 1};
inline constexpr RegisterField kCacheMode0_RccEvictionPolicy{4, 1};
inline constexpr RegisterField kCacheMode0_StcPmaOptimizationDisable{5, 1};
inline constexpr RegisterField kCacheMode0_StcReadHitWonlyOptimizationDisable{6, 1};
inline constexpr RegisterField kCacheMode0_DepthRelatedCachePipelinedFlushDisable{8, 1};
inline constexpr RegisterField kCacheMode0_SamplerL2TlbPrefetchEnable{9, 1};
inline constexpr RegisterField kCacheMode0_RczPmaNotPromotedAllocationStallOptimizationDisableDueToChangeInDepthParameters{10, 1};
inline constexpr RegisterField kCacheMode0_MsaaCompressionPlaneNumberThresholdForEllc{12, 3};
inline constexpr RegisterField kCacheMode0_DisableRepackingForCompression{15, 1};
inline constexpr RegisterField kCacheMode0_DisableByteSharingFor3dTyfLod1SurfacesFor3264128BppMask{16, 1};
inline constexpr RegisterField kCacheMode0_DisableClockGatingInThePixelBackendMask{17, 1};
inline constexpr RegisterField kCacheMode0_HierarchicalZDisableMask{19, 1};
inline constexpr RegisterField kCacheMode0_RccEvictionPolicyMask{20, 1};
inline constexpr RegisterField kCacheMode0_StcPmaOptimizationDisableMask{21, 1};
inline constexpr RegisterField kCacheMode0_StcReadHitWonlyOptimizationDisableMask{22, 1};
inline constexpr RegisterField kCacheMode0_DepthRelatedCachePipelinedFlushDisableMask{24, 1};
inline constexpr RegisterField kCacheMode0_SamplerL2TlbPrefetchEnableMask{25, 1};
inline constexpr RegisterField kCacheMode0_RczPmaNotPromotedAllocationStallOptimizationDisableDueToChangeInDepthParametersMask{26, 1};
inline constexpr RegisterField kCacheMode0_MsaaCompressionPlaneNumberThresholdForEllcMask{28, 3};
inline constexpr RegisterField kCacheMode0_DisableRepackingForCompressionMask{31, 1};
inline constexpr uint32_t kCacheMode1 = 0x7004;   // 1 dword(s), gen110
inline constexpr RegisterField kCacheMode1_PartialResolveDisableInVc{1, 1};
inline constexpr RegisterField kCacheMode1_RczPmaPromoted2NotPromotedAllocationStallOptimizationDisable{3, 1};
inline constexpr RegisterField kCacheMode1_McsCacheDisable{5, 1};
inline constexpr RegisterField kCacheMode1_MscRawHazardAvoidanceBit{9, 1};
inline constexpr RegisterField kCacheMode1_NpEarlyZFailsDisable{13, 1};
inline constexpr RegisterField kCacheMode1_BlendOptimizationFixDisable{14, 1};
inline constexpr RegisterField kCacheMode1_ColorCompressionDisable{15, 1};
inline constexpr RegisterField kCacheMode1_PartialResolveDisableInVcMask{17, 1};
inline constexpr RegisterField kCacheMode1_RczPmaPromoted2NotPromotedAllocationStallOptimizationDisableMask{19, 1};
inline constexpr RegisterField kCacheMode1_McsCacheDisableMask{21, 1};
inline constexpr RegisterField kCacheMode1_MscRawHazardAvoidanceBitMask{25, 1};
inline constexpr RegisterField kCacheMode1_NpEarlyZFailsDisableMask{29, 1};
inline constexpr RegisterField kCacheMode1_BlendOptimizationFixDisableMask{30, 1};
inline constexpr RegisterField kCacheMode1_ColorCompressionDisableMask{31, 1};
inline constexpr uint32_t kGtMode = 0x7008;   // 1 dword(s), gen110
inline constexpr RegisterField kGtMode_BindingTableAlignment{10, 1};
inline constexpr RegisterField kGtMode_BindingTableAlignmentMask{26, 1};
inline constexpr uint32_t kL3cntlreg = 0x7034;   // 1 dword(s), gen110
inline constexpr RegisterField kL3cntlreg_UrbAllocation{1, 7};
inline constexpr RegisterField kL3cntlreg_ErrorDetectionBehaviorControl{9, 1};
inline constexpr RegisterField kL3cntlreg_UseFullWays{10, 1};
inline constexpr RegisterField kL3cntlreg_RoAllocation{11, 7};
inline constexpr RegisterField kL3cntlreg_DcAllocation{18, 7};
inline constexpr RegisterField kL3cntlreg_AllAllocation{25, 7};
inline constexpr uint32_t kScInstdone = 0x7100;   // 1 dword(s), gen110
inline constexpr RegisterField kScInstdone_SvlDone{0, 1};
inline constexpr RegisterField kScInstdone_WmfeDone{1, 1};
inline constexpr RegisterField kScInstdone_WmbeDone{2, 1};
inline constexpr RegisterField kScInstdone_HizDone{3, 1};
inline constexpr RegisterField kScInstdone_StcDone{4, 1};
inline constexpr RegisterField kScInstdone_IzDone{5, 1};
inline constexpr RegisterField kScInstdone_SbeDone{6, 1};
inline constexpr RegisterField kScInstdone_RczDone{8, 1};
inline constexpr RegisterField kScInstdone_RccDone{9, 1};
inline constexpr RegisterField kScInstdone_RcpbeDone{10, 1};
inline constexpr RegisterField kScInstdone_RcpfeDone{11, 1};
inline constexpr RegisterField kScInstdone_DapbDone{12, 1};
inline constexpr RegisterField kScInstdone_DaprbeDone{13, 1};
inline constexpr RegisterField kScInstdone_SarbDone{15, 1};
inline constexpr RegisterField kScInstdone_Dc0Done{16, 1};
inline constexpr RegisterField kScInstdone_Dc1Done{17, 1};
inline constexpr RegisterField kScInstdone_Dc2Done{18, 1};
inline constexpr RegisterField kScInstdone_Dc3Done{19, 1};
inline constexpr RegisterField kScInstdone_Gw0Done{20, 1};
inline constexpr RegisterField kScInstdone_Gw1Done{21, 1};
inline constexpr RegisterField kScInstdone_Gw2Done{22, 1};
inline constexpr RegisterField kScInstdone_Gw3Done{23, 1};
inline constexpr RegisterField kScInstdone_TdcDone{24, 1};
inline constexpr RegisterField kScInstdone_SfbeDone{25, 1};
inline constexpr uint32_t kCommonSliceChicken4 = 0x7300;   // 1 dword(s), gen110
inline constexpr RegisterField kCommonSliceChicken4_EnableHardwareFilteringInWm{5, 1};
inline constexpr RegisterField kCommonSliceChicken4_EnableHardwareFilteringInWmMask{21, 1};
inline constexpr uint32_t kCommonSliceChicken3 = 0x7304;   // 1 dword(s), gen110
inline constexpr RegisterField kCommonSliceChicken3_PsThreadPanicDispatch{6, 2};
inline constexpr RegisterField kCommonSliceChicken3_StateCachePerfFixDisabled{13, 1};
inline constexpr RegisterField kCommonSliceChicken3_PsThreadPanicDispatchMask{22, 2};
inline constexpr RegisterField kCommonSliceChicken3_StateCachePerfFixDisabledMask{29, 1};
inline constexpr uint32_t kSliceCommonEcoChicken1 = 0x731C;   // 1 dword(s), gen110
inline constexpr RegisterField kSliceCommonEcoChicken1_StateCacheRedirectToCsSectionEnable{11, 1};
inline constexpr RegisterField kSliceCommonEcoChicken1_StateCacheRedirectToCsSectionEnableMask{27, 1};
inline constexpr uint32_t kPerfcnt1 = 0x91B8;   // 2 dword(s), gen75
inline constexpr uint32_t kPerfcnt2 = 0x91C0;   // 2 dword(s), gen75
inline constexpr uint32_t kRpstat0 = 0xA01C;   // 1 dword(s), gen90
inline constexpr RegisterField kRpstat0_PreviousGtFrequency{0, 9};
inline constexpr RegisterField kRpstat0_CurrentGtFrequency{23, 9};
inline constexpr uint32_t kTccntlreg = 0xB0A4;   // 1 dword(s), gen110
inline constexpr RegisterField kTccntlreg_UrbPartialWriteMergingEnable{0, 1};
inline constexpr RegisterField kTccntlreg_ColorZPartialWriteMergingEnable{1, 1};
inline constexpr RegisterField kTccntlreg_L3DataPartialWriteMergingEnable{2, 1};
inline constexpr RegisterField kTccntlreg_TcDisable{3, 1};
inline constexpr uint32_t kSamplerInstdone = 0xE160;   // 1 dword(s), gen110
inline constexpr RegisterField kSamplerInstdone_ImeDone{0, 1};
inline constexpr RegisterField kSamplerInstdone_Pl0Done{1, 1};
inline constexpr RegisterField kSamplerInstdone_So0Done{2, 1};
inline constexpr RegisterField kSamplerInstdone_Dg0Done{3, 1};
inline constexpr RegisterField kSamplerInstdone_Ft0Done{4, 1};
inline constexpr RegisterField kSamplerInstdone_Dm0Done{5, 1};
inline constexpr RegisterField kSamplerInstdone_ScDone{6, 1};
inline constexpr RegisterField kSamplerInstdone_Fl0Done{7, 1};
inline constexpr RegisterField kSamplerInstdone_QcDone{8, 1};
inline constexpr RegisterField kSamplerInstdone_SvsmDone{9, 1};
inline constexpr RegisterField kSamplerInstdone_Si0Done{10, 1};
inline constexpr RegisterField kSamplerInstdone_Mt0Done{11, 1};
inline constexpr RegisterField kSamplerInstdone_AvsDone{12, 1};
inline constexpr RegisterField kSamplerInstdone_IefDone{13, 1};
inline constexpr RegisterField kSamplerInstdone_CreDone{14, 1};
inline constexpr RegisterField kSamplerInstdone_SvsmArbSifm{15, 1};
inline constexpr RegisterField kSamplerInstdone_SvsmArb2{16, 1};
inline constexpr RegisterField kSamplerInstdone_SvsmArb1{17, 1};
inline constexpr RegisterField kSamplerInstdone_SvsmAdapter{18, 1};
inline constexpr RegisterField kSamplerInstdone_BdmDone{19, 1};
inline constexpr uint32_t kRowInstdone = 0xE164;   // 1 dword(s), gen80
inline constexpr RegisterField kRowInstdone_BcDone{0, 1};
inline constexpr RegisterField kRowInstdone_PsdDone{1, 1};
inline constexpr RegisterField kRowInstdone_DaprDone{3, 1};
inline constexpr RegisterField kRowInstdone_TdlDone{6, 1};
inline constexpr RegisterField kRowInstdone_IcDone{12, 1};
inline constexpr RegisterField kRowInstdone_Ma0Done{15, 1};
inline constexpr RegisterField kRowInstdone_Eu00DoneSs0{16, 1};
inline constexpr RegisterField kRowInstdone_Eu01DoneSs0{17, 1};
inline constexpr RegisterField kRowInstdone_Eu02DoneSs0{18, 1};
inline constexpr RegisterField kRowInstdone_Eu03DoneSs0{19, 1};
inline constexpr RegisterField kRowInstdone_Eu10DoneSs0{21, 1};
inline constexpr RegisterField kRowInstdone_Eu11DoneSs0{22, 1};
inline constexpr RegisterField kRowInstdone_Eu12DoneSs0{23, 1};
inline constexpr RegisterField kRowInstdone_Eu13DoneSs0{24, 1};
inline constexpr RegisterField kRowInstdone_Ma1DoneSs0{26, 1};
inline constexpr uint32_t kSamplerMode = 0xE18C;   // 1 dword(s), gen110
inline constexpr RegisterField kSamplerMode_HeaderlessMessageForPreEmptableContexts{5, 1};
inline constexpr RegisterField kSamplerMode_EnableSmallPl{15, 1};
inline constexpr RegisterField kSamplerMode_HeaderlessMessageForPreEmptableContextsMask{21, 1};
inline constexpr RegisterField kSamplerMode_EnableSmallPlMask{31, 1};
inline constexpr uint32_t kHalfSliceChicken7 = 0xE194;   // 1 dword(s), gen110
inline constexpr RegisterField kHalfSliceChicken7_EnabledTexelOffsetPrecisionFix{1, 1};
inline constexpr RegisterField kHalfSliceChicken7_EnabledTexelOffsetPrecisionFixMask{17, 1};
inline constexpr uint32_t kVcsInstdone = 0x1206C;   // 1 dword(s), gen110
inline constexpr RegisterField kVcsInstdone_RingEnable{0, 1};
inline constexpr RegisterField kVcsInstdone_UsbDone{1, 1};
inline constexpr RegisterField kVcsInstdone_QrcDone{2, 1};
inline constexpr RegisterField kVcsInstdone_SecDone{3, 1};
inline constexpr RegisterField kVcsInstdone_MpcDone{4, 1};
inline constexpr RegisterField kVcsInstdone_VftDone{5, 1};
inline constexpr RegisterField kVcsInstdone_BspDone{6, 1};
inline constexpr RegisterField kVcsInstdone_VlfDone{7, 1};
inline constexpr RegisterField kVcsInstdone_VopDone{8, 1};
inline constexpr RegisterField kVcsInstdone_VmcDone{9, 1};
inline constexpr RegisterField kVcsInstdone_VipDone{10, 1};
inline constexpr RegisterField kVcsInstdone_VitDone{11, 1};
inline constexpr RegisterField kVcsInstdone_VdsDone{12, 1};
inline constexpr RegisterField kVcsInstdone_VmxDone{13, 1};
inline constexpr RegisterField kVcsInstdone_VcpDone{14, 1};
inline constexpr RegisterField kVcsInstdone_VcdDone{15, 1};
inline constexpr RegisterField kVcsInstdone_VadDone{16, 1};
inline constexpr RegisterField kVcsInstdone_VmdDone{17, 1};
inline constexpr RegisterField kVcsInstdone_VisDone{18, 1};
inline constexpr RegisterField kVcsInstdone_VacDone{19, 1};
inline constexpr RegisterField kVcsInstdone_VamDone{20, 1};
inline constexpr RegisterField kVcsInstdone_JpgDone{21, 1};
inline constexpr RegisterField kVcsInstdone_VbpDone{22, 1};
inline constexpr RegisterField kVcsInstdone_VhrDone{23, 1};
inline constexpr RegisterField kVcsInstdone_VciDone{24, 1};
inline constexpr RegisterField kVcsInstdone_VinDone{26, 1};
inline constexpr RegisterField kVcsInstdone_VprDone{27, 1};
inline constexpr RegisterField kVcsInstdone_VtqDone{28, 1};
inline constexpr RegisterField kVcsInstdone_Reserved{29, 1};
inline constexpr RegisterField kVcsInstdone_VcsDone{30, 1};
inline constexpr RegisterField kVcsInstdone_GacDone{31, 1};
inline constexpr uint32_t kBcsInstdone = 0x2206C;   // 1 dword(s), gen75
inline constexpr RegisterField kBcsInstdone_RingEnable{0, 1};
inline constexpr RegisterField kBcsInstdone_BlitterIdle{1, 1};
inline constexpr RegisterField kBcsInstdone_GabIdle{2, 1};
inline constexpr RegisterField kBcsInstdone_BcsDone{3, 1};
}  // namespace genxml

namespace reg {
// Every fixed-offset register of the companion with its MCR flag and forcewake domain, in the companion's order.
inline constexpr RegisterInfo kRegisterTable[] = {
    {0xD00, false, FwDomain::kNone, "RPM_CONFIG0"},
    {0xD04, false, FwDomain::kNone, "RPM_CONFIG1"},
    {0xD08, false, FwDomain::kNone, "RCP_CONFIG"},
    {0xD40, false, FwDomain::kNone, "RC6_LOCATION"},
    {0xD48, false, FwDomain::kNone, "RC6_CTX_BASE"},
    {0xD84, false, FwDomain::kNone, "FORCEWAKE_ACK_RENDER_GEN9"},
    {0xFDC, false, FwDomain::kNone, "GEN8_MCR_SELECTOR"},
    {0x2090, false, FwDomain::kRender, "_3D_CHICKEN3"},
    {0x20CC, false, FwDomain::kRender, "WAIT_FOR_RC6_EXIT"},
    {0x20D4, false, FwDomain::kRender, "GEN9_CSFE_CHICKEN1_RCS"},
    {0x20E0, false, FwDomain::kRender, "GEN7_FF_SLICE_CS_CHICKEN1"},
    {0x20E4, false, FwDomain::kRender, "FF_SLICE_CS_CHICKEN2"},
    {0x20EC, false, FwDomain::kRender, "GEN9_CS_DEBUG_MODE1"},
    {0x2248, false, FwDomain::kRender, "GEN9_CTX_PREEMPT_REG"},
    {0x2290, false, FwDomain::kRender, "GPGPU_THREADS_DISPATCHED"},
    {0x2294, false, FwDomain::kRender, "GPGPU_THREADS_DISPATCHED_UDW"},
    {0x22A4, false, FwDomain::kRender, "GEN9_RCS_FE_FSM2"},
    {0x22AC, false, FwDomain::kRender, "GEN6_RCS_PWR_FSM"},
    {0x2300, false, FwDomain::kRender, "HS_INVOCATION_COUNT"},
    {0x2304, false, FwDomain::kRender, "HS_INVOCATION_COUNT_UDW"},
    {0x2308, false, FwDomain::kRender, "DS_INVOCATION_COUNT"},
    {0x230C, false, FwDomain::kRender, "DS_INVOCATION_COUNT_UDW"},
    {0x2310, false, FwDomain::kRender, "IA_VERTICES_COUNT"},
    {0x2314, false, FwDomain::kRender, "IA_VERTICES_COUNT_UDW"},
    {0x2318, false, FwDomain::kRender, "IA_PRIMITIVES_COUNT"},
    {0x231C, false, FwDomain::kRender, "IA_PRIMITIVES_COUNT_UDW"},
    {0x2320, false, FwDomain::kRender, "VS_INVOCATION_COUNT"},
    {0x2324, false, FwDomain::kRender, "VS_INVOCATION_COUNT_UDW"},
    {0x2328, false, FwDomain::kRender, "GS_INVOCATION_COUNT"},
    {0x232C, false, FwDomain::kRender, "GS_INVOCATION_COUNT_UDW"},
    {0x2330, false, FwDomain::kRender, "GS_PRIMITIVES_COUNT"},
    {0x2334, false, FwDomain::kRender, "GS_PRIMITIVES_COUNT_UDW"},
    {0x2338, false, FwDomain::kRender, "CL_INVOCATION_COUNT"},
    {0x233C, false, FwDomain::kRender, "CL_INVOCATION_COUNT_UDW"},
    {0x2340, false, FwDomain::kRender, "CL_PRIMITIVES_COUNT"},
    {0x2344, false, FwDomain::kRender, "CL_PRIMITIVES_COUNT_UDW"},
    {0x2348, false, FwDomain::kRender, "PS_INVOCATION_COUNT"},
    {0x234C, false, FwDomain::kRender, "PS_INVOCATION_COUNT_UDW"},
    {0x2350, false, FwDomain::kRender, "PS_DEPTH_COUNT"},
    {0x2354, false, FwDomain::kRender, "PS_DEPTH_COUNT_UDW"},
    {0x2420, false, FwDomain::kRender, "GEN7_3DPRIM_END_OFFSET"},
    {0x2430, false, FwDomain::kRender, "GEN7_3DPRIM_START_VERTEX"},
    {0x2434, false, FwDomain::kRender, "GEN7_3DPRIM_VERTEX_COUNT"},
    {0x2438, false, FwDomain::kRender, "GEN7_3DPRIM_INSTANCE_COUNT"},
    {0x243C, false, FwDomain::kRender, "GEN7_3DPRIM_START_INSTANCE"},
    {0x2440, false, FwDomain::kRender, "GEN7_3DPRIM_BASE_VERTEX"},
    {0x2500, false, FwDomain::kRender, "GEN7_GPGPU_DISPATCHDIMX"},
    {0x2504, false, FwDomain::kRender, "GEN7_GPGPU_DISPATCHDIMY"},
    {0x2508, false, FwDomain::kRender, "GEN7_GPGPU_DISPATCHDIMZ"},
    {0x2580, false, FwDomain::kRender, "GEN8_CS_CHICKEN1"},
    {0x4080, false, FwDomain::kGt, "GEN8_GAMW_ECO_DEV_RW_IA"},
    {0x4094, false, FwDomain::kGt, "GEN8_RING_FAULT_REG"},
    {0x40E0, false, FwDomain::kGt, "GEN8_PRIVATE_PAT_LO"},
    {0x40E4, false, FwDomain::kGt, "GEN8_PRIVATE_PAT_HI"},
    {0x4260, false, FwDomain::kGt, "GEN8_RTCR"},
    {0x4264, false, FwDomain::kGt, "GEN8_M1TCR"},
    {0x4268, false, FwDomain::kGt, "GEN8_M2TCR"},
    {0x426C, false, FwDomain::kGt, "GEN8_BTCR"},
    {0x4270, false, FwDomain::kGt, "GEN8_VTCR"},
    {0x4AB0, false, FwDomain::kGt, "GEN9_GAMT_ECO_REG_RW_IA"},
    {0x4AB8, false, FwDomain::kGt, "GAMT_CHKN_BIT_REG"},
    {0x4B10, false, FwDomain::kGt, "GEN8_FAULT_TLB_DATA0"},
    {0x4B14, false, FwDomain::kGt, "GEN8_FAULT_TLB_DATA1"},
    {0x4B80, false, FwDomain::kGt, "GEN11_GACB_PERF_CTRL"},
    {0x4DD4, false, FwDomain::kGt, "GEN8_L3_LRA_1_GPGPU"},
    {0x4DDC, false, FwDomain::kGt, "MMCD_MISC_CTRL"},
    {0x5584, true, FwDomain::kRender, "GEN8_WM_CHICKEN2"},
    {0x5588, false, FwDomain::kRender, "GEN9_WM_CHICKEN3"},
    {0x7000, false, FwDomain::kRender, "CACHE_MODE_0_GEN7"},
    {0x7004, false, FwDomain::kRender, "CACHE_MODE_1"},
    {0x7008, false, FwDomain::kRender, "GEN7_GT_MODE"},
    {0x7010, false, FwDomain::kRender, "GEN7_COMMON_SLICE_CHICKEN1"},
    {0x7014, false, FwDomain::kRender, "COMMON_SLICE_CHICKEN2"},
    {0x7018, false, FwDomain::kRender, "HIZ_CHICKEN"},
    {0x7034, false, FwDomain::kRender, "GEN8_L3CNTLREG"},
    {0x7300, false, FwDomain::kRender, "HDC_CHICKEN0"},
    {0x7304, false, FwDomain::kRender, "GEN8_HDC_CHICKEN1"},
    {0x7304, false, FwDomain::kRender, "GEN11_COMMON_SLICE_CHICKEN3"},
    {0x731C, false, FwDomain::kRender, "GEN9_SLICE_COMMON_ECO_CHICKEN1"},
    {0x8000, false, FwDomain::kGt, "MSG_IDLE_CS"},
    {0x8004, false, FwDomain::kGt, "MSG_IDLE_VCS0"},
    {0x8008, false, FwDomain::kGt, "MSG_IDLE_VCS1"},
    {0x800C, false, FwDomain::kGt, "MSG_IDLE_BCS"},
    {0x8010, false, FwDomain::kGt, "MSG_IDLE_VECS0"},
    {0x80C0, false, FwDomain::kGt, "MSG_IDLE_VCS2"},
    {0x80C4, false, FwDomain::kGt, "MSG_IDLE_VCS3"},
    {0x80C8, false, FwDomain::kGt, "MSG_IDLE_VCS4"},
    {0x80CC, false, FwDomain::kGt, "MSG_IDLE_VCS5"},
    {0x80D0, false, FwDomain::kGt, "MSG_IDLE_VCS6"},
    {0x80D4, false, FwDomain::kGt, "MSG_IDLE_VCS7"},
    {0x80D8, false, FwDomain::kGt, "MSG_IDLE_VECS1"},
    {0x80DC, false, FwDomain::kGt, "MSG_IDLE_VECS2"},
    {0x80E0, false, FwDomain::kGt, "MSG_IDLE_VECS3"},
    {0x9118, false, FwDomain::kGt, "GEN10_MIRROR_FUSE3"},
    {0x9134, false, FwDomain::kGt, "GEN11_EU_DISABLE"},
    {0x9138, false, FwDomain::kGt, "GEN11_GT_SLICE_ENABLE"},
    {0x913C, false, FwDomain::kGt, "GEN11_GT_SUBSLICE_DISABLE"},
    {0x9140, false, FwDomain::kGt, "GEN11_GT_VEBOX_VDBOX_DISABLE"},
    {0x9400, false, FwDomain::kGt, "GEN6_UCGCTL1"},
    {0x9404, false, FwDomain::kGt, "GEN6_UCGCTL2"},
    {0x941C, false, FwDomain::kGt, "GEN6_GDRST"},
    {0x9424, false, FwDomain::kGt, "GEN7_MISCCPCTL"},
    {0x9430, false, FwDomain::kGt, "GEN8_UCGCTL6"},
    {0x9434, false, FwDomain::kGt, "UNSLICE_UNIT_LEVEL_CLKGATE"},
    {0x94D4, false, FwDomain::kRender, "GEN11_SLICE_UNIT_LEVEL_CLKGATE"},
    {0x94E4, false, FwDomain::kRender, "UNSLICE_UNIT_LEVEL_CLKGATE2"},
    {0x9524, true, FwDomain::kRender, "GEN11_SUBSLICE_UNIT_LEVEL_CLKGATE"},
    {0x9550, true, FwDomain::kRender, "GEN10_DFR_RATIO_EN_AND_CHICKEN"},
    {0xA008, false, FwDomain::kGt, "GEN6_RPNSWREQ"},
    {0xA010, false, FwDomain::kGt, "GEN6_RP_DOWN_TIMEOUT"},
    {0xA014, false, FwDomain::kGt, "GEN6_RP_INTERRUPT_LIMITS"},
    {0xA01C, false, FwDomain::kGt, "GEN6_RPSTAT1"},
    {0xA024, false, FwDomain::kGt, "GEN6_RP_CONTROL"},
    {0xA02C, false, FwDomain::kGt, "GEN6_RP_UP_THRESHOLD"},
    {0xA030, false, FwDomain::kGt, "GEN6_RP_DOWN_THRESHOLD"},
    {0xA050, false, FwDomain::kGt, "GEN6_RP_CUR_UP_EI"},
    {0xA054, false, FwDomain::kGt, "GEN6_RP_CUR_UP"},
    {0xA058, false, FwDomain::kGt, "GEN6_RP_PREV_UP"},
    {0xA05C, false, FwDomain::kGt, "GEN6_RP_CUR_DOWN_EI"},
    {0xA060, false, FwDomain::kGt, "GEN6_RP_CUR_DOWN"},
    {0xA064, false, FwDomain::kGt, "GEN6_RP_PREV_DOWN"},
    {0xA068, false, FwDomain::kGt, "GEN6_RP_UP_EI"},
    {0xA06C, false, FwDomain::kGt, "GEN6_RP_DOWN_EI"},
    {0xA070, false, FwDomain::kGt, "GEN6_RP_IDLE_HYSTERSIS"},
    {0xA090, false, FwDomain::kGt, "GEN6_RC_CONTROL"},
    {0xA094, false, FwDomain::kGt, "GEN6_RC_STATE"},
    {0xA09C, false, FwDomain::kGt, "GEN6_RC6_WAKE_RATE_LIMIT"},
    {0xA0A0, false, FwDomain::kGt, "GEN10_MEDIA_WAKE_RATE_LIMIT"},
    {0xA0A8, false, FwDomain::kGt, "GEN6_RC_EVALUATION_INTERVAL"},
    {0xA0AC, false, FwDomain::kGt, "GEN6_RC_IDLE_HYSTERSIS"},
    {0xA0B0, false, FwDomain::kGt, "GEN6_RC_SLEEP"},
    {0xA0B0, false, FwDomain::kGt, "GEN6_RCUBMABDTMR"},
    {0xA0B8, false, FwDomain::kGt, "GEN6_RC6_THRESHOLD"},
    {0xA0C4, false, FwDomain::kGt, "GEN9_MEDIA_PG_IDLE_HYSTERESIS"},
    {0xA0C8, false, FwDomain::kGt, "GEN9_RENDER_PG_IDLE_HYSTERESIS"},
    {0xA168, false, FwDomain::kGt, "GEN6_PMINTRMSK"},
    {0xA180, false, FwDomain::kGt, "GEN8_MISC_CTRL0"},
    {0xA180, false, FwDomain::kGt, "ECOBUS"},
    {0xA188, false, FwDomain::kGt, "FORCEWAKE_GT_GEN9"},
    {0xA210, false, FwDomain::kGt, "GEN9_PG_ENABLE"},
    {0xA26C, false, FwDomain::kGt, "CTC_MODE"},
    {0xA278, false, FwDomain::kGt, "FORCEWAKE_RENDER_GEN9"},
    {0xA2A0, false, FwDomain::kGt, "GEN9_PWRGT_DOMAIN_STATUS"},
    {0xB000, false, FwDomain::kRender, "GEN7_SARCHKMD"},
    {0xB004, false, FwDomain::kRender, "GEN8_GARBCNTL"},
    {0xB008, false, FwDomain::kRender, "GEN9_SCRATCH_LNCF1"},
    {0xB100, true, FwDomain::kRender, "GEN8_L3SQCREG1"},
    {0xB118, true, FwDomain::kRender, "GEN8_L3SQCREG4"},
    {0xB11C, true, FwDomain::kRender, "GEN9_SCRATCH1"},
    {0xB140, true, FwDomain::kRender, "GEN11_SCRATCH2"},
    {0xB404, false, FwDomain::kRender, "GEN11_GLBLINVL"},
    {0xB43C, false, FwDomain::kRender, "GEN11_LSN_UNSLCVC"},
    {0xC3E8, false, FwDomain::kGt, "GUCPMTIMESTAMP"},
    {0xE100, true, FwDomain::kRender, "GEN8_HALF_SLICE_CHICKEN1"},
    {0xE160, true, FwDomain::kRender, "GEN8_SAMPLER_INSTDONE"},
    {0xE164, true, FwDomain::kRender, "GEN8_ROW_INSTDONE"},
    {0xE180, true, FwDomain::kRender, "HALF_SLICE_CHICKEN2"},
    {0xE184, true, FwDomain::kRender, "GEN8_HALF_SLICE_CHICKEN3"},
    {0xE188, true, FwDomain::kRender, "GEN9_HALF_SLICE_CHICKEN5"},
    {0xE18C, true, FwDomain::kRender, "GEN10_SAMPLER_MODE"},
    {0xE194, true, FwDomain::kRender, "GEN9_HALF_SLICE_CHICKEN7"},
    {0xE420, true, FwDomain::kRender, "GEN10_CACHE_MODE_SS"},
    {0xE458, false, FwDomain::kRender, "EU_PERF_CNTL0"},
    {0xE45C, false, FwDomain::kRender, "EU_PERF_CNTL4"},
    {0xE48C, true, FwDomain::kRender, "GEN9_ROW_CHICKEN4"},
    {0xE49C, true, FwDomain::kRender, "GEN9_ROW_CHICKEN3"},
    {0xE4F0, true, FwDomain::kRender, "GEN8_ROW_CHICKEN"},
    {0xE4F4, true, FwDomain::kRender, "GEN8_ROW_CHICKEN2"},
    {0xE558, false, FwDomain::kRender, "EU_PERF_CNTL1"},
    {0xE55C, false, FwDomain::kRender, "EU_PERF_CNTL5"},
    {0xE5F4, true, FwDomain::kRender, "ICL_HDC_MODE"},
    {0xE658, false, FwDomain::kRender, "EU_PERF_CNTL2"},
    {0xE65C, false, FwDomain::kRender, "EU_PERF_CNTL6"},
    {0xE758, false, FwDomain::kRender, "EU_PERF_CNTL3"},
    {0x22200, false, FwDomain::kGt, "BCS_SWCTRL"},
    {0x101008, false, FwDomain::kNone, "GFX_FLSH_CNTL_GEN6"},
    {0x130044, false, FwDomain::kNone, "FORCEWAKE_ACK_GT_GEN9"},
    {0x138060, false, FwDomain::kNone, "GEN6_GT_CORE_STATUS"},
    {0x138104, false, FwDomain::kNone, "GEN6_GT_GFX_RC6_LOCKED"},
    {0x138108, false, FwDomain::kNone, "GEN6_GT_GFX_RC6"},
    {0x190030, false, FwDomain::kNone, "GEN11_RENDER_COPY_INTR_ENABLE"},
    {0x190034, false, FwDomain::kNone, "GEN11_VCS_VECS_INTR_ENABLE"},
    {0x190038, false, FwDomain::kNone, "GEN11_GUC_SG_INTR_ENABLE"},
    {0x19003C, false, FwDomain::kNone, "GEN11_GPM_WGBOXPERF_INTR_ENABLE"},
    {0x190040, false, FwDomain::kNone, "GEN11_CRYPTO_RSVD_INTR_ENABLE"},
    {0x190044, false, FwDomain::kNone, "GEN11_GUNIT_CSME_INTR_ENABLE"},
    {0x190090, false, FwDomain::kNone, "GEN11_RCS0_RSVD_INTR_MASK"},
    {0x1900A0, false, FwDomain::kNone, "GEN11_BCS_RSVD_INTR_MASK"},
    {0x1900A8, false, FwDomain::kNone, "GEN11_VCS0_VCS1_INTR_MASK"},
    {0x1900AC, false, FwDomain::kNone, "GEN11_VCS2_VCS3_INTR_MASK"},
    {0x1900D0, false, FwDomain::kNone, "GEN11_VECS0_VECS1_INTR_MASK"},
    {0x1900E8, false, FwDomain::kNone, "GEN11_GUC_SG_INTR_MASK"},
    {0x1900EC, false, FwDomain::kNone, "GEN11_GPM_WGBOXPERF_INTR_MASK"},
    {0x1900F0, false, FwDomain::kNone, "GEN11_CRYPTO_RSVD_INTR_MASK"},
    {0x1900F4, false, FwDomain::kNone, "GEN11_GUNIT_CSME_INTR_MASK"},
    {0x20A0, false, FwDomain::kRender, "GEN7_FF_THREAD_MODE"},
    {0x4024, false, FwDomain::kGt, "HSW_GTT_CACHE_EN"},
    {0x4030, false, FwDomain::kGt, "ARB_MODE"},
    {0x42300, false, FwDomain::kNone, "FPGA_DBG"},
    {0x44074, false, FwDomain::kNone, "GEN9_TIMESTAMP_OVERRIDE"},
    {0x444E0, false, FwDomain::kNone, "GEN8_PCU_ISR"},
    {0x444E4, false, FwDomain::kNone, "GEN8_PCU_IMR"},
    {0x444E8, false, FwDomain::kNone, "GEN8_PCU_IIR"},
    {0x444EC, false, FwDomain::kNone, "GEN8_PCU_IER"},
    {0x1080C0, false, FwDomain::kNone, "GEN6_DSMBASE"},
    {0x108100, false, FwDomain::kNone, "GEN6_GSMBASE"},
    {0x1082C0, false, FwDomain::kNone, "GEN6_STOLEN_RESERVED"},
    {0x138128, false, FwDomain::kNone, "GEN6_PCODE_DATA0"},
    {0x13812C, false, FwDomain::kNone, "GEN6_PCODE_DATA1"},
    {0x444F0, false, FwDomain::kNone, "GEN11_GU_MISC_ISR"},
    {0x444F4, false, FwDomain::kNone, "GEN11_GU_MISC_IMR"},
    {0x444F8, false, FwDomain::kNone, "GEN11_GU_MISC_IIR"},
    {0x444FC, false, FwDomain::kNone, "GEN11_GU_MISC_IER"},
    {0x190010, false, FwDomain::kNone, "GEN11_GFX_MSTR_IRQ"},
    {0x138124, false, FwDomain::kNone, "GEN6_PCODE_MAILBOX"},
    {0x145994, false, FwDomain::kNone, "GEN6_RP_STATE_LIMITS"},
    {0x145998, false, FwDomain::kNone, "GEN6_RP_STATE_CAP"},
    {0x145EF0, false, FwDomain::kNone, "GEN10_FREQ_INFO_REC"},
    {0x2360, false, FwDomain::kRender, "GEN8_OACTXCONTROL"},
    {0x2364, false, FwDomain::kRender, "GEN8_OACTXID"},
    {0x23B4, false, FwDomain::kRender, "GEN8_OABUFFER_UDW"},
    {0x2B00, false, FwDomain::kGt, "GEN8_OACONTROL"},
    {0x2B04, false, FwDomain::kGt, "GEN8_OA_DEBUG"},
    {0x2B08, false, FwDomain::kGt, "GEN8_OASTATUS"},
    {0x2B0C, false, FwDomain::kGt, "GEN8_OAHEADPTR"},
    {0x2B10, false, FwDomain::kGt, "GEN8_OATAILPTR"},
    {0x2B14, false, FwDomain::kGt, "GEN8_OABUFFER"},
};
inline constexpr uint32_t kRegisterTableCount = 227;
}  // namespace reg

}  // namespace hardware::intel_icl
