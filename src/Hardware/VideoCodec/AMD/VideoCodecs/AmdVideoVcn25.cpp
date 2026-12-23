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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn25.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_video {

namespace v25 = reg::vcn25;
namespace v3 = reg::vcn30;

// The registers of one generation. 2.5 has no UVD_SOFT_RESET, UVD_SUVD_CGC_GATE2 or UVD_GFX10_ADDR_CONFIG in these sequences, 3.0 no
// UVD_GFX8_ADDR_CONFIG and no RAS registers (`is_30` selects; the absent members are unused).
struct Vcn25Regs {
  VcnModel model;
  bool is_30;
  reg::Reg status, power_status, dpg_pause, cgc_ctrl, cgc_gate, suvd_cgc_gate, suvd_cgc_gate2, suvd_cgc_ctrl, vcpu_cntl, mastint, lmi_ctrl,
      lmi_ctrl2, lmi_status, mpc_cntl, muxa0, muxb0, mux, soft_reset, rb_arb_ctrl, addr_config;
  reg::Reg cache_lo, cache_hi, cache1_lo, cache1_hi, cache2_lo, cache2_hi, offset0, size0, offset1, size1, offset2, size2;
  reg::Reg nc0_lo, nc0_hi, nc_offset0, nc_size0;
  reg::Reg rb_vmid, rb_cntl, rb_rptr, rb_wptr, rb_wptr_cntl, rb_rptr_addr, rb_bar_lo, rb_bar_hi, scratch2;
  reg::Reg enc_rptr[2], enc_wptr[2], enc_base_lo[2], enc_base_hi[2], enc_size[2];
  reg::Reg ras_cntl, vcpu_int_en, sys_int_en;
  uint32_t suvd_gate_blocks, suvd_modes, cgc_modes_on;
};

namespace {

constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }
constexpr reg::Reg kNone{0, 0, false};

// The IB register-check pair of amdgpu_vcn.h (driver-local constants, the same on 2.0 to 3.x).
constexpr reg::Reg kRegXxMask{reg::local::amdgpu_vcn::kUvdRegXxMask, static_cast<uint8_t>(reg::local::amdgpu_vcn::kUvdRegXxMaskBaseIdx), false};
constexpr reg::Reg kIbRegCheck{reg::local::amdgpu_vcn::kUvdRbcXxIbRegCheck,
                               static_cast<uint8_t>(reg::local::amdgpu_vcn::kUvdRbcXxIbRegCheckBaseIdx), false};

// Clock gating (resolved from the reference driver, status file). UVD_CGC_GATE: SYS..VCPU (bits 18:0) and MMSCH (20). UVD_CGC_CTRL modes:
// UDEC_RE..VCPU (29:11) and MMSCH_MODE (31); 2.5 leaves MMSCH_MODE out when it gates again. UVD_SUVD_CGC_GATE: 2.5 bits 24:0 except IME
// (16), 3.0 every bit except UVD_SC (14), with UVD_SUVD_CGC_GATE2 bits 4:0. UVD_SUVD_CGC_CTRL modes: 2.5 bits 9:0, 3.0 bits 17:0 except
// UVD_SC_MODE (6) and FBC_PCLK/FBC_CCLK (29:28).
constexpr uint32_t kCgcTiming = v3::kUvdCgcCtrl_ClkGateDlyTimer.place(1) | v3::kUvdCgcCtrl_ClkOffDelay.place(4);
constexpr uint32_t kDyn = v3::kUvdCgcCtrl_DynClockMode.mask();
constexpr uint32_t kCgcGateBlocks = 0x7FFFFu | v3::kUvdCgcGate_Mmsch.mask();
constexpr uint32_t kCgcModes = 0x3FFFF800u | v3::kUvdCgcCtrl_MmschMode.mask();
constexpr uint32_t kCgcModes25On = 0x3FFFF800u;
constexpr uint32_t kSuvdGate25 = 0x1FFFFFFu & ~v25::kUvdSuvdCgcGate_Ime.mask();
constexpr uint32_t kSuvdGate30 = 0xFFFFFFFFu & ~v3::kUvdSuvdCgcGate_UvdSc.mask();
constexpr uint32_t kSuvdGate2_30 = v3::kUvdSuvdCgcGate2_Mpbe0.mask() | v3::kUvdSuvdCgcGate2_Mpbe1.mask() | v3::kUvdSuvdCgcGate2_SitAv1.mask() |
                                   v3::kUvdSuvdCgcGate2_SdbAv1.mask() | v3::kUvdSuvdCgcGate2_Mpc1.mask();
constexpr uint32_t kSuvdModes25 = 0x3FFu;
constexpr uint32_t kSuvdModes30 = (0x3FFFFu & ~v3::kUvdSuvdCgcCtrl_UvdScMode.mask()) | v3::kUvdSuvdCgcCtrl_FbcPclk.mask() |
                                  v3::kUvdSuvdCgcCtrl_FbcCclk.mask();
static_assert(kCgcTiming == 0x104 && kCgcGateBlocks == 0x17FFFF && kCgcModes == 0xBFFFF800u);
static_assert(kSuvdGate25 == 0x1FEFFFF && kSuvdGate30 == 0xFFFFBFFFu && kSuvdGate2_30 == 0x1F && kSuvdModes30 == 0x3003FFBF);
static_assert(v25::kUvdSuvdCgcCtrl_SiteMode.shift == 9 && v3::kUvdSuvdCgcCtrl_Mpc1Mode.shift == 17 && v3::kUvdCgcGate_Vcpu.shift == 18);
static_assert(same(v25::kUvdCgcCtrl_DynClockMode, v3::kUvdCgcCtrl_DynClockMode) &&
              same(v25::kUvdCgcCtrl_ClkGateDlyTimer, v3::kUvdCgcCtrl_ClkGateDlyTimer) &&
              same(v25::kUvdCgcCtrl_ClkOffDelay, v3::kUvdCgcCtrl_ClkOffDelay) && same(v25::kUvdCgcGate_Mmsch, v3::kUvdCgcGate_Mmsch) &&
              same(v25::kUvdCgcCtrl_MmschMode, v3::kUvdCgcCtrl_MmschMode) && same(v25::kUvdCgcCtrl_UdecReMode, v3::kUvdCgcCtrl_UdecReMode) &&
              same(v25::kUvdCgcCtrl_VcpuMode, v3::kUvdCgcCtrl_VcpuMode));

// The fields the sequences name sit at the same place on both headers; the code names the 3.0 ones.
static_assert(same(v25::kUvdVcpuCntl_ClkEn, v3::kUvdVcpuCntl_ClkEn) && same(v25::kUvdVcpuCntl_BlkRst, v3::kUvdVcpuCntl_BlkRst) &&
              same(v25::kUvdVcpuCntl_PrbTimeoutVal, v3::kUvdVcpuCntl_PrbTimeoutVal) &&
              same(v25::kUvdRbArbCtrl_VcpuDis, v3::kUvdRbArbCtrl_VcpuDis) && same(v25::kUvdMastintEn_VcpuEn, v3::kUvdMastintEn_VcpuEn) &&
              same(v25::kUvdLmiCtrl2_StallArbUmc, v3::kUvdLmiCtrl2_StallArbUmc) &&
              same(v25::kUvdPowerStatus_UvdPowerStatus, v3::kUvdPowerStatus_UvdPowerStatus) &&
              same(v25::kUvdPowerStatus_UvdPgMode, v3::kUvdPowerStatus_UvdPgMode) &&
              same(v25::kUvdPowerStatus_UvdPgEn, v3::kUvdPowerStatus_UvdPgEn) &&
              same(v25::kUvdPowerStatus_StallDpgPowerUp, v3::kUvdPowerStatus_StallDpgPowerUp) &&
              same(v25::kUvdDpgPause_NjPauseDpgReq, v3::kUvdDpgPause_NjPauseDpgReq) &&
              same(v25::kUvdDpgPause_NjPauseDpgAck, v3::kUvdDpgPause_NjPauseDpgAck) &&
              same(v25::kUvdLmiCtrl_WriteCleanTimer, v3::kUvdLmiCtrl_WriteCleanTimer) &&
              same(v25::kUvdLmiCtrl_VcpuDataCoherencyEn, v3::kUvdLmiCtrl_VcpuDataCoherencyEn) &&
              same(v25::kUvdLmiCtrl_CrcReset, v3::kUvdLmiCtrl_CrcReset) && same(v25::kUvdLmiStatus_UmcReadCleanRaw, v3::kUvdLmiStatus_UmcReadCleanRaw) &&
              same(v25::kUvdRbcRbCntl_RbRptrWrEn, v3::kUvdRbcRbCntl_RbRptrWrEn) && same(v25::kUvdRbcRbCntl_RbBufsz, v3::kUvdRbcRbCntl_RbBufsz) &&
              same(v25::kUvdMpcCntl_ReplacementMode, v3::kUvdMpcCntl_ReplacementMode));

constexpr uint32_t kClkEn = v3::kUvdVcpuCntl_ClkEn.mask(), kBlkRst = v3::kUvdVcpuCntl_BlkRst.mask();
constexpr uint32_t kVcpuDis = v3::kUvdRbArbCtrl_VcpuDis.mask();
constexpr uint32_t kMastintVcpu = v3::kUvdMastintEn_VcpuEn.mask();
constexpr uint32_t kStallArbUmc = v3::kUvdLmiCtrl2_StallArbUmc.mask();
constexpr uint32_t kSoftLmi = v3::kUvdSoftReset_LmiSoftReset.mask(), kSoftLmiUmc = v3::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kPowerState = v3::kUvdPowerStatus_UvdPowerStatus.mask();
constexpr uint32_t kPgMode = v3::kUvdPowerStatus_UvdPgMode.mask(), kPgEn = v3::kUvdPowerStatus_UvdPgEn.mask();
constexpr uint32_t kStallDpg = v3::kUvdPowerStatus_StallDpgPowerUp.mask();
constexpr uint32_t kPowerTilesOff = 1, kPowerOn = 2;   // UVD_POWER_STATUS: 1 gated by the firmware, 2 UVDM and UVDU on
constexpr uint32_t kPauseReq = v3::kUvdDpgPause_NjPauseDpgReq.mask(), kPauseAck = v3::kUvdDpgPause_NjPauseDpgAck.mask();
constexpr uint32_t kWptrMask = 0x7FFFFFFFu;
constexpr uint32_t kRbNoFetch = v3::kUvdRbcRbCntl_RbNoFetch.mask();
static_assert(kPowerState == 3 && v3::kUvdStatus_VcpuReport.shift == 1);

constexpr uint32_t kLmiCtrlEnables = v3::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v3::kUvdLmiCtrl_MaskMcUrgent.mask() |
                                     v3::kUvdLmiCtrl_DataCoherencyEn.mask() | v3::kUvdLmiCtrl_VcpuDataCoherencyEn.mask();
constexpr uint32_t kLmiClean = v3::kUvdLmiStatus_VcpuLmiWriteClean.mask() | v3::kUvdLmiStatus_ReadClean.mask() |
                               v3::kUvdLmiStatus_WriteClean.mask() | v3::kUvdLmiStatus_WriteCleanRaw.mask();
constexpr uint32_t kUmcClean = v3::kUvdLmiStatus_UmcReadCleanRaw.mask() | v3::kUvdLmiStatus_UmcWriteCleanRaw.mask();
constexpr uint32_t kLmiCtrl25Timer = 0x8;   // 2.5 without DPG: WRITE_CLEAN_TIMER = 8 in place of the low byte

constexpr uint32_t kMpcReplacement = v3::kUvdMpcCntl_ReplacementMode.place(2);
constexpr uint32_t kMuxA0 = 1u | (2u << 8) | (3u << 16) | (4u << 24), kMuxB0 = kMuxA0;   // the 8-bit-step literal (status file)
constexpr uint32_t kMux = v3::kUvdMpcSetMux_Set0.place(0) | v3::kUvdMpcSetMux_Set1.place(1) | v3::kUvdMpcSetMux_Set2.place(2);
static_assert(kMux == 0x88 && kMpcReplacement == 0x10);

// DPG start values.
constexpr uint32_t kDpgVcpuCntl = v3::kUvdVcpuCntl_PrbTimeoutVal.place(0xFF) | kClkEn;
constexpr uint32_t kDpgLmiCtrl = kLmiCtrl25Timer | v3::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v3::kUvdLmiCtrl_ReqMode.mask() |
                                 v3::kUvdLmiCtrl_CrcReset.mask() | v3::kUvdLmiCtrl_MaskMcUrgent.mask() | v3::kUvdLmiCtrl_DataCoherencyEn.mask() |
                                 v3::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() | v3::kUvdLmiCtrl_WriteCleanTimer.place(8) | 0x00100000u;
static_assert(kDpgVcpuCntl == 0x0FF00200 && kDpgLmiCtrl == 0x00307308);
constexpr uint32_t kDpgSuvdGate = 1;
constexpr uint32_t kRasCntl = v25::kVcnRasCntl_VcpuVcodecRearm.mask() | v25::kVcnRasCntl_VcpuVcodecIhEn.mask() |
                              v25::kVcnRasCntl_VcpuVcodecPmiEn.mask() | v25::kVcnRasCntl_VcpuVcodecStallEn.mask();
constexpr uint32_t kRasVcpuIntEn = v25::kUvdVcpuIntEn_RascntlVcpuVcodecEn.mask();
constexpr uint32_t kRasSysIntEn = v25::kUvdSysIntEn_RascntlVcpuVcodecEn.mask();
static_assert(kRasCntl == 0x1111 && kRasVcpuIntEn == 0x400000 && kRasSysIntEn == 0x04000000);

constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBootPollUs = 10'000, kBlkRstPulseUs = 10'000;

constexpr Vcn25Regs kRegs25{VcnModel::Vcn25, false,
    v25::kUvdStatus, v25::kUvdPowerStatus, v25::kUvdDpgPause, v25::kUvdCgcCtrl, v25::kUvdCgcGate, v25::kUvdSuvdCgcGate, kNone,
    v25::kUvdSuvdCgcCtrl, v25::kUvdVcpuCntl, v25::kUvdMastintEn, v25::kUvdLmiCtrl, v25::kUvdLmiCtrl2, v25::kUvdLmiStatus, v25::kUvdMpcCntl,
    v25::kUvdMpcSetMuxa0, v25::kUvdMpcSetMuxb0, v25::kUvdMpcSetMux, kNone, v25::kUvdRbArbCtrl, v25::kUvdGfx8AddrConfig,
    v25::kUvdLmiVcpuCache64bitBarLow, v25::kUvdLmiVcpuCache64bitBarHigh, v25::kUvdLmiVcpuCache164bitBarLow, v25::kUvdLmiVcpuCache164bitBarHigh,
    v25::kUvdLmiVcpuCache264bitBarLow, v25::kUvdLmiVcpuCache264bitBarHigh, v25::kUvdVcpuCacheOffset0, v25::kUvdVcpuCacheSize0,
    v25::kUvdVcpuCacheOffset1, v25::kUvdVcpuCacheSize1, v25::kUvdVcpuCacheOffset2, v25::kUvdVcpuCacheSize2,
    v25::kUvdLmiVcpuNc064bitBarLow, v25::kUvdLmiVcpuNc064bitBarHigh, v25::kUvdVcpuNoncacheOffset0, v25::kUvdVcpuNoncacheSize0,
    v25::kUvdLmiRbcRbVmid, v25::kUvdRbcRbCntl, v25::kUvdRbcRbRptr, v25::kUvdRbcRbWptr, v25::kUvdRbcRbWptrCntl, v25::kUvdRbcRbRptrAddr,
    v25::kUvdLmiRbcRb64bitBarLow, v25::kUvdLmiRbcRb64bitBarHigh, v25::kUvdScratch2,
    {v25::kUvdRbRptr, v25::kUvdRbRptr2}, {v25::kUvdRbWptr, v25::kUvdRbWptr2}, {v25::kUvdRbBaseLo, v25::kUvdRbBaseLo2},
    {v25::kUvdRbBaseHi, v25::kUvdRbBaseHi2}, {v25::kUvdRbSize, v25::kUvdRbSize2},
    v25::kVcnRasCntl, v25::kUvdVcpuIntEn, v25::kUvdSysIntEn,
    kSuvdGate25, kSuvdModes25, kCgcModes25On};

constexpr Vcn25Regs kRegs30{VcnModel::Vcn30, true,
    v3::kUvdStatus, v3::kUvdPowerStatus, v3::kUvdDpgPause, v3::kUvdCgcCtrl, v3::kUvdCgcGate, v3::kUvdSuvdCgcGate, v3::kUvdSuvdCgcGate2,
    v3::kUvdSuvdCgcCtrl, v3::kUvdVcpuCntl, v3::kUvdMastintEn, v3::kUvdLmiCtrl, v3::kUvdLmiCtrl2, v3::kUvdLmiStatus, v3::kUvdMpcCntl,
    v3::kUvdMpcSetMuxa0, v3::kUvdMpcSetMuxb0, v3::kUvdMpcSetMux, v3::kUvdSoftReset, v3::kUvdRbArbCtrl, v3::kUvdGfx10AddrConfig,
    v3::kUvdLmiVcpuCache64bitBarLow, v3::kUvdLmiVcpuCache64bitBarHigh, v3::kUvdLmiVcpuCache164bitBarLow, v3::kUvdLmiVcpuCache164bitBarHigh,
    v3::kUvdLmiVcpuCache264bitBarLow, v3::kUvdLmiVcpuCache264bitBarHigh, v3::kUvdVcpuCacheOffset0, v3::kUvdVcpuCacheSize0,
    v3::kUvdVcpuCacheOffset1, v3::kUvdVcpuCacheSize1, v3::kUvdVcpuCacheOffset2, v3::kUvdVcpuCacheSize2,
    v3::kUvdLmiVcpuNc064bitBarLow, v3::kUvdLmiVcpuNc064bitBarHigh, v3::kUvdVcpuNoncacheOffset0, v3::kUvdVcpuNoncacheSize0,
    v3::kUvdLmiRbcRbVmid, v3::kUvdRbcRbCntl, v3::kUvdRbcRbRptr, v3::kUvdRbcRbWptr, v3::kUvdRbcRbWptrCntl, v3::kUvdRbcRbRptrAddr,
    v3::kUvdLmiRbcRb64bitBarLow, v3::kUvdLmiRbcRb64bitBarHigh, v3::kUvdScratch2,
    {v3::kUvdRbRptr, v3::kUvdRbRptr2}, {v3::kUvdRbWptr, v3::kUvdRbWptr2}, {v3::kUvdRbBaseLo, v3::kUvdRbBaseLo2},
    {v3::kUvdRbBaseHi, v3::kUvdRbBaseHi2}, {v3::kUvdRbSize, v3::kUvdRbSize2},
    kNone, kNone, kNone,
    kSuvdGate30, kSuvdModes30, kCgcModes};

const Vcn25Regs* regs_for(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn25: return &kRegs25;
    case VcnModel::Vcn30: return &kRegs30;
    default: return nullptr;
  }
}

bool is_26(IpVersion v) { return v.major == 2 && v.minor == 6; }

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

constexpr uint32_t rb_cntl(uint32_t order) {
  return v3::kUvdRbcRbCntl_RbBufsz.place(order) | v3::kUvdRbcRbCntl_RbBlksz.place(1) | kRbNoFetch | v3::kUvdRbcRbCntl_RbNoUpdate.mask() |
         v3::kUvdRbcRbCntl_RbRptrWrEn.mask();
}

constexpr SharedQueue kEncodeQueues[2] = {SharedQueue::EncodeGeneral, SharedQueue::EncodeLowLatency};

}  // namespace

uint32_t vcn25_dpg_records(IpVersion version) {
  switch (vcn_model(version)) {
    case VcnModel::Vcn25: return is_26(version) ? 37 : 34;
    case VcnModel::Vcn30: return 35;
    default: return 0;
  }
}

EngineStatus AmdVideoVcn25::finish() { return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok; }

EngineStatus AmdVideoVcn25::check(const AmdVideoVcn25Config& c) const {
  const VcnTraits traits = vcn_traits(c.version);
  if (regs_for(traits.model) == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.instance >= traits.max_instances) [[unlikely]] return EngineStatus::BadConfig;
  const VcnLayout& l = c.layout;
  if (l.buffer_bytes == 0 || l.stack.offset != l.firmware_part || l.context.offset != l.stack.offset + l.stack.bytes ||
      l.shared.offset != l.context.offset + l.context.bytes || l.buffer_bytes < l.shared.offset + l.shared.bytes) [[unlikely]]
    return EngineStatus::BadConfig;
  if (c.psp_load != (l.firmware_part == 0)) [[unlikely]] return EngineStatus::BadConfig;
  if (c.vcpu_buffer == 0 || (c.vcpu_buffer & (kGpuPage - 1)) != 0 || c.vcpu_buffer > UINT64_MAX - l.buffer_bytes) [[unlikely]]
    return EngineStatus::BadConfig;
  if (c.psp_load && (c.psp_tmr == 0 || (c.psp_tmr & (kGpuPage - 1)) != 0)) [[unlikely]] return EngineStatus::BadConfig;
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order) || c.ring == 0 || (c.ring & 0xFF) != 0) [[unlikely]] return EngineStatus::BadConfig;
  const uint32_t rings = traits.encode_rings < 2 ? traits.encode_rings : 2;
  for (uint32_t i = 0; i < rings; ++i) {
    const AmdVideoVcn25Config::EncodeRing& e = c.encode[i];
    if (e.address == 0 || (e.address & 63) != 0 || e.bytes == 0 || (e.bytes & 63) != 0 || e.wptr >= e.bytes / 4) [[unlikely]]
      return EngineStatus::BadConfig;
  }
  if (c.shared == nullptr || c.shared->kind() != FwSharedKind::Vcn1To3) [[unlikely]] return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn25::check_dpg(const AmdVideoVcn25Config& c, const AmdVideoPsp* psp) const {
  const EngineStatus base = check(c);
  if (base != EngineStatus::Ok) [[unlikely]] return base;
  if (c.dpg_sram.empty()) return EngineStatus::Ok;
  if (psp == nullptr || c.dpg_sram_address == 0 || (c.dpg_sram_address & 3) != 0 || c.dpg_sram.size() / 2 < vcn25_dpg_records(c.version) ||
      c.instance > 1) [[unlikely]]
    return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

bool AmdVideoVcn25::clock_gating_off(const Vcn25Regs& r, bool mgcg) {
  regs_.write(r.cgc_ctrl, ((regs_.read(r.cgc_ctrl) & ~kDyn) | (mgcg ? kDyn : 0u)) | kCgcTiming);
  regs_.clear_bits(r.cgc_gate, kCgcGateBlocks);
  const bool released = wait_soc15(regs_, time_, r.cgc_gate, 0xFFFFFFFFu, 0);
  regs_.clear_bits(r.cgc_ctrl, kCgcModes);
  regs_.set_bits(r.suvd_cgc_gate, r.suvd_gate_blocks);
  if (r.is_30) regs_.set_bits(r.suvd_cgc_gate2, kSuvdGate2_30);
  regs_.clear_bits(r.suvd_cgc_ctrl, r.suvd_modes);
  return released;
}

void AmdVideoVcn25::clock_gating_on(const Vcn25Regs& r, bool mgcg) {
  regs_.set_bits(r.cgc_ctrl, (mgcg ? kDyn : 0u) | kCgcTiming);
  regs_.set_bits(r.cgc_ctrl, r.cgc_modes_on);
  regs_.set_bits(r.suvd_cgc_ctrl, r.suvd_modes);
}

void AmdVideoVcn25::program_windows(const Vcn25Regs& r, const AmdVideoVcn25Config& c) {
  const VcnLayout& l = c.layout;
  const uint64_t firmware_base = c.psp_load ? c.psp_tmr : c.vcpu_buffer;
  regs_.write(r.cache_lo, lo32(firmware_base));
  regs_.write(r.cache_hi, hi32(firmware_base));
  regs_.write(r.offset0, l.firmware.offset_register);
  regs_.write(r.size0, l.firmware.size_register);
  const uint64_t stack = c.vcpu_buffer + l.stack.offset, context = c.vcpu_buffer + l.context.offset, shared = c.vcpu_buffer + l.shared.offset;
  regs_.write(r.cache1_lo, lo32(stack));
  regs_.write(r.cache1_hi, hi32(stack));
  regs_.write(r.offset1, 0);
  regs_.write(r.size1, l.stack.size_register);
  regs_.write(r.cache2_lo, lo32(context));
  regs_.write(r.cache2_hi, hi32(context));
  regs_.write(r.offset2, 0);
  regs_.write(r.size2, l.context.size_register);
  regs_.write(r.nc0_lo, lo32(shared));
  regs_.write(r.nc0_hi, hi32(shared));
  regs_.write(r.nc_offset0, 0);
  regs_.write(r.nc_size0, l.shared.size_register);
  regs_.write(r.addr_config, c.gb_addr_config);
  if (!r.is_30) regs_.write(r.addr_config, c.gb_addr_config);   // 2.5 writes UVD_GFX8_ADDR_CONFIG twice (status file)
}

void AmdVideoVcn25::program_windows_dpg(const Vcn25Regs& r, const AmdVideoVcn25Config& c, DpgWriter& w) {
  // 9.2 through DPG writes, as on VCN 2.0: with the SRAM image the firmware window's size and the stack window's address are recorded as
  // 0, and with PSP load also the firmware window's address (the PSP fills them in).
  const VcnLayout& l = c.layout;
  const bool indirect = w.indirect();
  uint64_t firmware_base = c.vcpu_buffer;
  uint32_t firmware_offset = l.firmware.offset_register;
  if (c.psp_load) {
    firmware_base = indirect ? 0 : c.psp_tmr;
    firmware_offset = 0;
  }
  w.write(r.cache_lo, lo32(firmware_base));
  w.write(r.cache_hi, hi32(firmware_base));
  w.write(r.offset0, firmware_offset);
  w.write(r.size0, indirect ? 0 : l.firmware.size_register);
  const uint64_t stack = indirect ? 0 : c.vcpu_buffer + l.stack.offset;
  w.write(r.cache1_lo, lo32(stack));
  w.write(r.cache1_hi, hi32(stack));
  w.write(r.offset1, 0);
  w.write(r.size1, l.stack.size_register);
  const uint64_t context = c.vcpu_buffer + l.context.offset, shared = c.vcpu_buffer + l.shared.offset;
  w.write(r.cache2_lo, lo32(context));
  w.write(r.cache2_hi, hi32(context));
  w.write(r.offset2, 0);
  w.write(r.size2, l.context.size_register);
  w.write(r.nc0_lo, lo32(shared));
  w.write(r.nc0_hi, hi32(shared));
  w.write(r.nc_offset0, 0);
  w.write(r.nc_size0, l.shared.size_register);
  w.write(r.addr_config, c.gb_addr_config);   // once, GFX8 on 2.5 and GFX10 on 3.0
}

bool AmdVideoVcn25::boot_vcpu(const Vcn25Regs& r) {
  // Ten attempts of 100 polls 10 ms apart for UVD_STATUS bit 1, BLK_RST pulsed (10 ms on, 10 ms off) between attempts.
  for (uint32_t attempt = 0; attempt < kBootAttempts; ++attempt) {
    if (wait_any(regs_, time_, r.status, kVcnStatusIdle, kBootPolls, kBootPollUs)) return true;
    if (regs_.fault()) [[unlikely]] return false;
    regs_.set_bits(r.vcpu_cntl, kBlkRst);
    time_.delay_us(kBlkRstPulseUs);
    regs_.clear_bits(r.vcpu_cntl, kBlkRst);
    time_.delay_us(kBlkRstPulseUs);
  }
  return false;
}

void AmdVideoVcn25::encode_rings(const Vcn25Regs& r, const AmdVideoVcn25Config& c, bool at_zero) {
  // Each encode ring inside its fw_shared ring-reset handshake. Start: RPTR = WPTR = the ring's write pointer, then base and size. Pause:
  // base and size, then RPTR = WPTR = 0.
  const uint32_t rings = vcn_traits(c.version).encode_rings;
  for (uint32_t i = 0; i < rings && i < 2; ++i) {
    const AmdVideoVcn25Config::EncodeRing& e = c.encode[i];
    (void)c.shared->set_queue_mode(kEncodeQueues[i], fwshared::kQueueRingReset);   // kind checked: cannot fail
    if (!at_zero) {
      regs_.write(r.enc_rptr[i], e.wptr);
      regs_.write(r.enc_wptr[i], e.wptr);
    }
    regs_.write(r.enc_base_lo[i], lo32(e.address));
    regs_.write(r.enc_base_hi[i], hi32(e.address));
    regs_.write(r.enc_size[i], e.bytes / 4);
    if (at_zero) {
      regs_.write(r.enc_rptr[i], 0);
      regs_.write(r.enc_wptr[i], 0);
    }
    (void)c.shared->clear_queue_mode(kEncodeQueues[i], fwshared::kQueueRingReset);
  }
}

EngineStatus AmdVideoVcn25::start(const AmdVideoVcn25Config& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const Vcn25Regs& r = *regs_for(vcn_model(c.version));
  uint32_t order = 0;
  (void)ring_order(c.ring_bytes, &order);   // checked above
  dpg_active_ = dpg_paused_ = false;
  regs_.clear_fault();
  if (r.is_30) {
    const EngineStatus power = vcn_ungate_tiles(regs_, time_, r.model, c.power_gating, c.instance);
    if (power != EngineStatus::Ok) [[unlikely]] return power;
    regs_.clear_fault();
  } else {
    (void)regs_.update(r.power_status, kPowerState, 0);   // 2.5: anti-hang off (the tiles are the SMU's)
  }
  regs_.set_bits(r.status, kVcnStatusBusy);
  if (!clock_gating_off(r, c.mgcg)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(r.status, 0);
    if (r.is_30) (void)vcn_gate_tiles(regs_, time_, r.model, c.power_gating);
    return EngineStatus::PowerTimeout;
  }
  regs_.set_bits(r.vcpu_cntl, kClkEn);
  regs_.clear_bits(r.mastint, kMastintVcpu);
  if (r.is_30) {
    regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);
    regs_.clear_bits(r.soft_reset, kSoftLmi | kSoftLmiUmc);
    regs_.set_bits(r.lmi_ctrl, kLmiCtrlEnables);
  } else {
    regs_.write(r.lmi_ctrl, (regs_.read(r.lmi_ctrl) & ~v3::kUvdLmiCtrl_WriteCleanTimer.mask()) | kLmiCtrl25Timer | kLmiCtrlEnables);
  }
  (void)regs_.update(r.mpc_cntl, v3::kUvdMpcCntl_ReplacementMode.mask(), kMpcReplacement);
  regs_.write(r.muxa0, kMuxA0);
  regs_.write(r.muxb0, kMuxB0);
  regs_.write(r.mux, kMux);
  program_windows(r, c);
  if (!r.is_30) regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);
  regs_.clear_bits(r.rb_arb_ctrl, kVcpuDis);
  regs_.clear_bits(r.vcpu_cntl, kBlkRst);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!boot_vcpu(r)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.set_bits(r.rb_arb_ctrl, kVcpuDis);
    regs_.set_bits(r.vcpu_cntl, kBlkRst);
    regs_.clear_bits(r.vcpu_cntl, kClkEn);
    regs_.write(r.status, 0);
    if (r.is_30) (void)vcn_gate_tiles(regs_, time_, r.model, c.power_gating);
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(r.mastint, kMastintVcpu);
  regs_.clear_bits(r.status, kVcnStatusBusy);   // 2 << VCPU_REPORT
  regs_.write(r.rb_vmid, 0);
  // The decode ring, the RBC held idle (no fetch, no update), inside the decode ring-reset handshake.
  regs_.write(r.rb_cntl, rb_cntl(order));
  (void)c.shared->set_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);   // kind checked: cannot fail
  regs_.write(r.rb_bar_lo, lo32(c.ring));
  regs_.write(r.rb_bar_hi, hi32(c.ring));
  regs_.write(r.rb_rptr, 0);
  if (r.is_30) regs_.write(r.scratch2, 0);
  const uint32_t wptr = regs_.read(r.rb_rptr);
  regs_.write(r.rb_wptr, wptr);
  if (r.is_30) (void)c.shared->set_rb_wptr(wptr);
  (void)c.shared->clear_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);
  encode_rings(r, c, false);
  (void)regs_.read(r.status);   // every write above has landed before a submission
  return finish();
}

EngineStatus AmdVideoVcn25::start_dpg(const AmdVideoVcn25Config& c, AmdVideoPsp* psp) {
  const EngineStatus valid = check_dpg(c, psp);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const Vcn25Regs& r = *regs_for(vcn_model(c.version));
  uint32_t order = 0;
  (void)ring_order(c.ring_bytes, &order);   // checked above
  sram_bytes_ = 0;
  dpg_active_ = dpg_paused_ = false;
  regs_.clear_fault();
  if (!r.is_30) {
    // 2.5: the start's anti-hang write and busy mark come before it branches to the DPG start.
    (void)regs_.update(r.power_status, kPowerState, 0);
    regs_.set_bits(r.status, kVcnStatusBusy);
  }
  // State 1, then dynamic mode with UVD_PG_EN; the tiles are left to the firmware.
  (void)regs_.update(r.power_status, kPowerState, kPowerTilesOff);
  regs_.set_bits(r.power_status, kPgMode | kPgEn);
  DpgSramRecorder recorder(c.dpg_sram);
  const bool indirect = !c.dpg_sram.empty();
  DpgWriter w(regs_, r.model, indirect ? &recorder : nullptr);
  w.write(r.cgc_ctrl, (c.mgcg ? kDyn : 0u) | kCgcTiming);   // every mode bit 0
  w.write(r.cgc_gate, 0);
  w.write(r.suvd_cgc_gate, kDpgSuvdGate);
  w.write(r.suvd_cgc_ctrl, 0);
  w.write(r.vcpu_cntl, kDpgVcpuCntl | kBlkRst);
  w.write(r.mastint, 0);
  w.write(r.lmi_ctrl, kDpgLmiCtrl);
  w.write(r.mpc_cntl, kMpcReplacement);
  w.write(r.muxa0, kMuxA0);
  w.write(r.muxb0, kMuxB0);
  w.write(r.mux, kMux);
  program_windows_dpg(r, c, w);
  w.write(kRegXxMask, kVcn10RegXxMask);
  w.write(kIbRegCheck, kVcn10IbRegCheck);
  w.write(r.lmi_ctrl2, 0);
  if (is_26(c.version)) {
    w.write(r.ras_cntl, kRasCntl);
    w.write(r.vcpu_int_en, kRasVcpuIntEn);
    w.write(r.sys_int_en, kRasSysIntEn);
  }
  w.write(r.rb_arb_ctrl, 0);
  w.write(r.vcpu_cntl, kDpgVcpuCntl);
  w.write(r.mastint, kMastintVcpu);
  if (r.is_30) w.write(r.vcpu_cntl, kDpgVcpuCntl);   // 3.0 repeats it after VCPU_EN
  if (!w.valid() || w.fault() || regs_.fault()) [[unlikely]] {
    regs_.clear_bits(r.power_status, kPgMode);   // back out of dynamic mode: nothing runs
    return EngineStatus::RegisterFault;
  }
  if (indirect) {
    if (!psp->load_dpg_sram(c.instance, c.dpg_sram_address, recorder.bytes())) [[unlikely]] {
      regs_.clear_bits(r.power_status, kPgMode);
      return EngineStatus::LoadFailed;
    }
    sram_bytes_ = recorder.bytes();
  }
  dpg_active_ = true;
  // The decode ring: the RBC idle and DPG power-up stalled while the pointers are reset.
  regs_.write(r.rb_cntl, rb_cntl(order));
  regs_.set_bits(r.power_status, kStallDpg);
  (void)c.shared->set_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);
  regs_.write(r.rb_wptr_cntl, 0);
  regs_.write(r.rb_rptr_addr, hi32(c.ring) >> 2);
  regs_.write(r.rb_bar_lo, lo32(c.ring));
  regs_.write(r.rb_bar_hi, hi32(c.ring));
  regs_.write(r.rb_rptr, 0);
  regs_.write(r.scratch2, 0);
  const uint32_t wptr = regs_.read(r.rb_rptr);
  regs_.write(r.rb_wptr, wptr);
  if (r.is_30) {
    (void)c.shared->set_rb_rptr(0);
    (void)c.shared->set_rb_wptr(wptr);
  }
  (void)c.shared->clear_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);
  regs_.clear_bits(r.power_status, kStallDpg);
  (void)regs_.read(r.status);
  return finish();
}

EngineStatus AmdVideoVcn25::pause_dpg(const AmdVideoVcn25Config& c, bool pause) {
  const Vcn25Regs* rp = regs_for(vcn_model(c.version));
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (!dpg_active_ || c.shared == nullptr || c.shared->kind() != FwSharedKind::Vcn1To3) [[unlikely]] return EngineStatus::BadConfig;
  if (pause == dpg_paused_) return EngineStatus::Ok;
  const Vcn25Regs& r = *rp;
  regs_.clear_fault();
  const uint32_t request = regs_.read(r.dpg_pause) & ~kPauseAck;
  if (!pause) {
    regs_.write(r.dpg_pause, request & ~kPauseReq);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    dpg_paused_ = false;
    // 2.5 waits for the firmware to gate the engine again; 3.0 does not wait.
    if (!r.is_30 && !wait_soc15(regs_, time_, r.power_status, kPowerState, kPowerTilesOff)) [[unlikely]]
      return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
    return EngineStatus::Ok;
  }
  if (!wait_soc15(regs_, time_, r.power_status, kPowerState, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  regs_.write(r.dpg_pause, request | kPauseReq);
  if (!wait_soc15(regs_, time_, r.dpg_pause, kPauseAck, kPauseAck)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(r.dpg_pause, request & ~kPauseReq);   // withdraw the request the firmware never took
    return EngineStatus::PowerTimeout;
  }
  regs_.set_bits(r.power_status, kStallDpg);
  encode_rings(r, c, true);
  if (r.is_30 && vcn_traits(c.version).encode_rings != 0) {
    // 3.0 (not 3.0.33): the decode pointers back from fw_shared `rb`.
    uint32_t rptr = 0, wptr = 0;
    (void)c.shared->rb_pointers(&rptr, &wptr);   // kind checked: cannot fail
    regs_.write(r.rb_rptr, rptr);
    regs_.write(r.rb_wptr, wptr);
  }
  regs_.clear_bits(r.power_status, kStallDpg);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_paused_ = true;   // the request stands and the rings are programmed: unpause is what undoes it
  if (!wait_soc15(regs_, time_, r.power_status, kPowerState, kPowerOn)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn25::set_decode_wptr(const AmdVideoVcn25Config& c, uint32_t wptr) {
  const Vcn25Regs* r = regs_for(vcn_model(c.version));
  if (r == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (r->is_30 && dpg_active_) {
    if (c.shared == nullptr || !c.shared->set_rb_wptr(wptr)) [[unlikely]] return EngineStatus::BadConfig;
  }
  regs_.clear_fault();
  if (r->is_30 && dpg_active_) regs_.write(r->scratch2, wptr);
  regs_.write(r->rb_wptr, wptr);
  return finish();
}

EngineStatus AmdVideoVcn25::stop_dpg(const Vcn25Regs& r, const AmdVideoVcn25Config& c) {
  // 15.4 with DPG: (3.0) unpaused, gated by the firmware, every ring drained, gated again, then dynamic mode off. A wait that runs out
  // refuses the stop with Busy and leaves DPG on.
  if (r.is_30) {
    const EngineStatus unpaused = pause_dpg(c, false);
    if (unpaused != EngineStatus::Ok) [[unlikely]] return unpaused;
  }
  regs_.clear_fault();
  if (!wait_soc15(regs_, time_, r.power_status, kPowerState, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t wptr = regs_.read(r.enc_wptr[i]);
    if (!wait_soc15(regs_, time_, r.enc_rptr[i], 0xFFFFFFFFu, wptr)) [[unlikely]]
      return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  }
  const uint32_t decode_wptr = regs_.read(r.rb_wptr) & kWptrMask;
  if (!wait_soc15(regs_, time_, r.rb_rptr, 0xFFFFFFFFu, decode_wptr)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  if (!wait_soc15(regs_, time_, r.power_status, kPowerState, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  regs_.clear_bits(r.power_status, kPgMode);
  (void)regs_.read(r.status);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_active_ = dpg_paused_ = false;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn25::stop(const AmdVideoVcn25Config& c) {
  const Vcn25Regs* rp = regs_for(vcn_model(c.version));
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  const Vcn25Regs& r = *rp;
  if (dpg_active_) return stop_dpg(r, c);
  regs_.clear_fault();
  const bool idle = wait_soc15(regs_, time_, r.status, 0x7, kVcnStatusIdle);
  if (!idle) [[unlikely]] return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  if (!wait_soc15(regs_, time_, r.lmi_status, kLmiClean, kLmiClean)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  regs_.set_bits(r.lmi_ctrl2, kStallArbUmc);
  if (!wait_soc15(regs_, time_, r.lmi_status, kUmcClean, kUmcClean)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  regs_.set_bits(r.rb_arb_ctrl, kVcpuDis);
  regs_.set_bits(r.vcpu_cntl, kBlkRst);
  regs_.clear_bits(r.vcpu_cntl, kClkEn);
  if (r.is_30) {
    regs_.set_bits(r.soft_reset, kSoftLmiUmc);
    regs_.set_bits(r.soft_reset, kSoftLmi);
  }
  regs_.write(r.status, 0);
  clock_gating_on(r, c.mgcg);
  if (r.is_30) {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    const EngineStatus power = vcn_gate_tiles(regs_, time_, r.model, c.power_gating);
    if (power != EngineStatus::Ok) [[unlikely]] return power;
  } else {
    (void)regs_.update(r.power_status, kPowerState, kPowerState);   // 2.5: anti-hang on
  }
  (void)regs_.read(r.status);
  return finish();
}

}  // namespace hardware::amd_video
