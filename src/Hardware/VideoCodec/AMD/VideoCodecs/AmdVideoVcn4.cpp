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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn4.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_video {

namespace v4 = reg::vcn40;
namespace v45 = reg::vcn405;
namespace v5 = reg::vcn50;

// The registers of one generation. VCN 4.0.5 places every register the sequences name where VCN 4.0 does (checked below); VCN 5.0 has
// no clock-gating, MPC or RAS registers in these sequences (`has_cg_mpc` false, those members unused).
struct Vcn4Regs {
  VcnModel model;
  bool has_cg_mpc, has_ras;
  reg::Reg status, cgc_ctrl, cgc_gate, suvd_cgc_gate, suvd_cgc_ctrl, vcpu_cntl, mastint, lmi_ctrl, lmi_ctrl2, lmi_status, mpc_cntl, muxa0,
      muxb0, mux, soft_reset, rb_arb_ctrl, gfx10_addr_config;
  reg::Reg cache_lo, cache_hi, cache1_lo, cache1_hi, cache2_lo, cache2_hi, offset0, size0, offset1, size1, offset2, size2;
  reg::Reg nc0_lo, nc0_hi, nc_offset0, nc_size0;
  reg::Reg rb1_db_ctrl, rb_enable, rb_base_lo, rb_base_hi, rb_size, rb_rptr, rb_wptr, power_status, dpg_pause, ras_cntl, sys_int_en;
  uint32_t power_state_mask;   // UVD_POWER_STATUS.UVD_POWER_STATUS: 2 bits on 4.x, 1 bit on 5.x
};

namespace {

constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }
constexpr bool same(reg::Reg a, reg::Reg b) { return a.dword == b.dword && a.segment == b.segment; }

static_assert(same(v4::kUvdStatus, v45::kUvdStatus) && same(v4::kUvdCgcCtrl, v45::kUvdCgcCtrl) && same(v4::kUvdCgcGate, v45::kUvdCgcGate) &&
              same(v4::kUvdSuvdCgcGate, v45::kUvdSuvdCgcGate) && same(v4::kUvdSuvdCgcCtrl, v45::kUvdSuvdCgcCtrl) &&
              same(v4::kUvdVcpuCntl, v45::kUvdVcpuCntl) && same(v4::kUvdMastintEn, v45::kUvdMastintEn) &&
              same(v4::kUvdLmiCtrl, v45::kUvdLmiCtrl) && same(v4::kUvdLmiCtrl2, v45::kUvdLmiCtrl2) &&
              same(v4::kUvdLmiStatus, v45::kUvdLmiStatus) && same(v4::kUvdMpcCntl, v45::kUvdMpcCntl) &&
              same(v4::kUvdMpcSetMuxa0, v45::kUvdMpcSetMuxa0) && same(v4::kUvdMpcSetMuxb0, v45::kUvdMpcSetMuxb0) &&
              same(v4::kUvdMpcSetMux, v45::kUvdMpcSetMux) && same(v4::kUvdSoftReset, v45::kUvdSoftReset) &&
              same(v4::kUvdRbArbCtrl, v45::kUvdRbArbCtrl) && same(v4::kUvdGfx10AddrConfig, v45::kUvdGfx10AddrConfig) &&
              same(v4::kUvdLmiVcpuCache64bitBarLow, v45::kUvdLmiVcpuCache64bitBarLow) &&
              same(v4::kUvdLmiVcpuCache164bitBarLow, v45::kUvdLmiVcpuCache164bitBarLow) &&
              same(v4::kUvdLmiVcpuCache264bitBarHigh, v45::kUvdLmiVcpuCache264bitBarHigh) &&
              same(v4::kUvdVcpuCacheOffset0, v45::kUvdVcpuCacheOffset0) && same(v4::kUvdVcpuCacheSize2, v45::kUvdVcpuCacheSize2) &&
              same(v4::kUvdLmiVcpuNc064bitBarLow, v45::kUvdLmiVcpuNc064bitBarLow) &&
              same(v4::kUvdVcpuNoncacheSize0, v45::kUvdVcpuNoncacheSize0) && same(v4::kVcnRb1DbCtrl, v45::kVcnRb1DbCtrl) &&
              same(v4::kVcnRbEnable, v45::kVcnRbEnable) && same(v4::kUvdRbBaseLo, v45::kUvdRbBaseLo) &&
              same(v4::kUvdRbSize, v45::kUvdRbSize) && same(v4::kUvdRbRptr, v45::kUvdRbRptr) && same(v4::kUvdRbWptr, v45::kUvdRbWptr) &&
              same(v4::kUvdPowerStatus, v45::kUvdPowerStatus) && same(v4::kUvdDpgPause, v45::kUvdDpgPause));

constexpr reg::Reg kNone{0, 0, false};

constexpr Vcn4Regs kRegs40{VcnModel::Vcn40, true, true,
    v4::kUvdStatus, v4::kUvdCgcCtrl, v4::kUvdCgcGate, v4::kUvdSuvdCgcGate, v4::kUvdSuvdCgcCtrl, v4::kUvdVcpuCntl, v4::kUvdMastintEn,
    v4::kUvdLmiCtrl, v4::kUvdLmiCtrl2, v4::kUvdLmiStatus, v4::kUvdMpcCntl, v4::kUvdMpcSetMuxa0, v4::kUvdMpcSetMuxb0, v4::kUvdMpcSetMux,
    v4::kUvdSoftReset, v4::kUvdRbArbCtrl, v4::kUvdGfx10AddrConfig,
    v4::kUvdLmiVcpuCache64bitBarLow, v4::kUvdLmiVcpuCache64bitBarHigh, v4::kUvdLmiVcpuCache164bitBarLow, v4::kUvdLmiVcpuCache164bitBarHigh,
    v4::kUvdLmiVcpuCache264bitBarLow, v4::kUvdLmiVcpuCache264bitBarHigh, v4::kUvdVcpuCacheOffset0, v4::kUvdVcpuCacheSize0,
    v4::kUvdVcpuCacheOffset1, v4::kUvdVcpuCacheSize1, v4::kUvdVcpuCacheOffset2, v4::kUvdVcpuCacheSize2,
    v4::kUvdLmiVcpuNc064bitBarLow, v4::kUvdLmiVcpuNc064bitBarHigh, v4::kUvdVcpuNoncacheOffset0, v4::kUvdVcpuNoncacheSize0,
    v4::kVcnRb1DbCtrl, v4::kVcnRbEnable, v4::kUvdRbBaseLo, v4::kUvdRbBaseHi, v4::kUvdRbSize, v4::kUvdRbRptr, v4::kUvdRbWptr,
    v4::kUvdPowerStatus, v4::kUvdDpgPause, v4::kVcnRasCntl, v4::kUvdSysIntEn, v4::kUvdPowerStatus_UvdPowerStatus.mask()};

constexpr Vcn4Regs with_model(Vcn4Regs r, VcnModel model, bool ras) {
  r.model = model;
  r.has_ras = ras;
  return r;
}
constexpr Vcn4Regs kRegs405 = with_model(kRegs40, VcnModel::Vcn405, false);

constexpr Vcn4Regs kRegs50{VcnModel::Vcn50, false, false,
    v5::kUvdStatus, kNone, kNone, kNone, kNone, v5::kUvdVcpuCntl, v5::kUvdMastintEn,
    v5::kUvdLmiCtrl, v5::kUvdLmiCtrl2, v5::kUvdLmiStatus, kNone, kNone, kNone, kNone,
    v5::kUvdSoftReset, v5::kUvdRbArbCtrl, v5::kUvdGfx10AddrConfig,
    v5::kUvdLmiVcpuCache64bitBarLow, v5::kUvdLmiVcpuCache64bitBarHigh, v5::kUvdLmiVcpuCache164bitBarLow, v5::kUvdLmiVcpuCache164bitBarHigh,
    v5::kUvdLmiVcpuCache264bitBarLow, v5::kUvdLmiVcpuCache264bitBarHigh, v5::kUvdVcpuCacheOffset0, v5::kUvdVcpuCacheSize0,
    v5::kUvdVcpuCacheOffset1, v5::kUvdVcpuCacheSize1, v5::kUvdVcpuCacheOffset2, v5::kUvdVcpuCacheSize2,
    v5::kUvdLmiVcpuNc064bitBarLow, v5::kUvdLmiVcpuNc064bitBarHigh, v5::kUvdVcpuNoncacheOffset0, v5::kUvdVcpuNoncacheSize0,
    v5::kVcnRb1DbCtrl, v5::kVcnRbEnable, v5::kUvdRbBaseLo, v5::kUvdRbBaseHi, v5::kUvdRbSize, v5::kUvdRbRptr, v5::kUvdRbWptr,
    v5::kUvdPowerStatus, v5::kUvdDpgPause, kNone, kNone, v5::kUvdPowerStatus_UvdPowerStatus.mask()};

const Vcn4Regs* regs_for(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn40: return &kRegs40;
    case VcnModel::Vcn405: return &kRegs405;
    case VcnModel::Vcn50: return &kRegs50;
    default: return nullptr;
  }
}

// The fields the sequences use sit at the same place on 4.0, 4.0.5 and 5.0; the code names the VCN 4.0 ones.
static_assert(same(v4::kUvdVcpuCntl_BlkRst, v5::kUvdVcpuCntl_BlkRst) && same(v4::kUvdVcpuCntl_ClkEn, v5::kUvdVcpuCntl_ClkEn) &&
              same(v4::kUvdVcpuCntl_PrbTimeoutVal, v5::kUvdVcpuCntl_PrbTimeoutVal) && same(v4::kUvdRbArbCtrl_VcpuDis, v5::kUvdRbArbCtrl_VcpuDis) &&
              same(v4::kVcnRbEnable_Rb1En, v5::kVcnRbEnable_Rb1En) && same(v4::kVcnRb1DbCtrl_Offset, v5::kVcnRb1DbCtrl_Offset) &&
              same(v4::kVcnRb1DbCtrl_En, v5::kVcnRb1DbCtrl_En) && same(v4::kUvdPowerStatus_UvdPgMode, v5::kUvdPowerStatus_UvdPgMode) &&
              same(v4::kUvdPowerStatus_UvdPgEn, v5::kUvdPowerStatus_UvdPgEn) && same(v4::kUvdDpgPause_NjPauseDpgReq, v5::kUvdDpgPause_NjPauseDpgReq) &&
              same(v4::kUvdDpgPause_NjPauseDpgAck, v5::kUvdDpgPause_NjPauseDpgAck) && same(v4::kUvdMastintEn_VcpuEn, v5::kUvdMastintEn_VcpuEn) &&
              same(v4::kUvdLmiCtrl2_StallArbUmc, v5::kUvdLmiCtrl2_StallArbUmc) &&
              same(v4::kUvdLmiCtrl2_ReOfldMifWrReqNum, v5::kUvdLmiCtrl2_ReOfldMifWrReqNum) &&
              same(v4::kUvdSoftReset_LmiSoftReset, v5::kUvdSoftReset_LmiSoftReset) &&
              same(v4::kUvdSoftReset_LmiUmcSoftReset, v5::kUvdSoftReset_LmiUmcSoftReset) &&
              same(v4::kUvdLmiStatus_UmcWriteCleanRaw, v5::kUvdLmiStatus_UmcWriteCleanRaw) &&
              same(v4::kUvdLmiCtrl_VcpuDataCoherencyEn, v5::kUvdLmiCtrl_VcpuDataCoherencyEn));

constexpr uint32_t kClkEn = v4::kUvdVcpuCntl_ClkEn.mask(), kBlkRst = v4::kUvdVcpuCntl_BlkRst.mask();
constexpr uint32_t kVcpuDis = v4::kUvdRbArbCtrl_VcpuDis.mask();
constexpr uint32_t kMastintVcpu = v4::kUvdMastintEn_VcpuEn.mask();
constexpr uint32_t kStallArbUmc = v4::kUvdLmiCtrl2_StallArbUmc.mask();
constexpr uint32_t kSoftLmi = v4::kUvdSoftReset_LmiSoftReset.mask(), kSoftLmiUmc = v4::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kRb1En = v4::kVcnRbEnable_Rb1En.mask();
constexpr uint32_t kPgMode = v4::kUvdPowerStatus_UvdPgMode.mask(), kPgEn = v4::kUvdPowerStatus_UvdPgEn.mask();
constexpr uint32_t kPauseReq = v4::kUvdDpgPause_NjPauseDpgReq.mask(), kPauseAck = v4::kUvdDpgPause_NjPauseDpgAck.mask();
constexpr uint32_t kPowerTilesOff = 1, kPowerOn = 2;   // UVD_POWER_STATUS states (2 = UVDM and UVDU on)
constexpr uint32_t kStatusIdle = 2, kStatusBusy = 4;   // UVD_STATUS IDLE and UVD_BUSY (2 << VCPU_REPORT: the same bit)
static_assert(v4::kUvdStatus_VcpuReport.shift == 1);

constexpr uint32_t kLmiCtrlEnables = v4::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v4::kUvdLmiCtrl_MaskMcUrgent.mask() |
                                     v4::kUvdLmiCtrl_DataCoherencyEn.mask() | v4::kUvdLmiCtrl_VcpuDataCoherencyEn.mask();
constexpr uint32_t kLmiClean = v4::kUvdLmiStatus_VcpuLmiWriteClean.mask() | v4::kUvdLmiStatus_ReadClean.mask() |
                               v4::kUvdLmiStatus_WriteClean.mask() | v4::kUvdLmiStatus_WriteCleanRaw.mask();
constexpr uint32_t kUmcClean = v4::kUvdLmiStatus_UmcReadCleanRaw.mask() | v4::kUvdLmiStatus_UmcWriteCleanRaw.mask();

// MPC set-up (7.6 step 7).
constexpr uint32_t kMpcReplacement = v4::kUvdMpcCntl_ReplacementMode.place(2);
// The document's MUXA0/MUXB0 value: VARA_1..4 / VARB_1..4 = 1, 2, 3, 4 in 8-bit steps, as on VCN 1.0 / 2.0 (AmdVideoVcn.cpp).
constexpr uint32_t kMuxA0 = 1u | (2u << 8) | (3u << 16) | (4u << 24);
constexpr uint32_t kMuxB0 = kMuxA0;
constexpr uint32_t kMux = v4::kUvdMpcSetMux_Set0.place(0) | v4::kUvdMpcSetMux_Set1.place(1) | v4::kUvdMpcSetMux_Set2.place(2);
static_assert(kMuxA0 == 0x04030201 && kMuxB0 == 0x04030201 && kMux == 0x88);

// Software clock gating of VCN 4.0 / 4.0.5 (15.1; values resolved from the reference driver, status file): UVD_CGC_CTRL gate delay 1 and
// off delay 4, every sub-block gate SYS..VCPU and MMSCH, every mode SYS..VCPU and MMSCH, the SUVD gates SRE..IME_HEVC without IME, the
// SUVD modes SRE..SITE.
constexpr uint32_t kCgcTiming = v4::kUvdCgcCtrl_ClkGateDlyTimer.place(1) | v4::kUvdCgcCtrl_ClkOffDelay.place(4);
constexpr uint32_t kCgcGateBlocks = 0x7FFFFu | v4::kUvdCgcGate_Mmsch.mask();
static_assert(v4::kUvdCgcGate_Vcpu.shift == 18 && kCgcGateBlocks == 0x17FFFF);
constexpr uint32_t kCgcModes = 0x3FFFF800u | v4::kUvdCgcCtrl_MmschMode.mask();
static_assert(v4::kUvdCgcCtrl_UdecReMode.shift == 11 && v4::kUvdCgcCtrl_VcpuMode.shift == 29 && kCgcModes == 0xBFFFF800u);
constexpr uint32_t kSuvdGateBlocks = 0x1FEFFFFu;   // SRE[0] to IME_HEVC[24] without IME[16]
static_assert(v4::kUvdSuvdCgcGate_Ime.shift == 16 && v4::kUvdSuvdCgcGate_ImeHevc.shift == 24);
constexpr uint32_t kSuvdModes = 0x3FFu;            // SRE_MODE[0] to SITE_MODE[9]
static_assert(v4::kUvdSuvdCgcCtrl_SiteMode.shift == 9);
constexpr uint32_t kDpgSuvdGate = 1;               // DPG: UVD_SUVD_CGC_GATE = 1 (SRE only)

// DPG start values (7.7 steps 4, 6, 9, 11; Sequences 5.1 step 6).
constexpr uint32_t kDpgVcpuCntl = v4::kUvdVcpuCntl_PrbTimeoutVal.place(0xFF) | kClkEn;
constexpr uint32_t kDpgLmiCtrlBit20 = 0x00100000u;   // the document's literal
constexpr uint32_t kDpgLmiCtrl = v4::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v4::kUvdLmiCtrl_ReqMode.mask() | v4::kUvdLmiCtrl_CrcReset.mask() |
                                 v4::kUvdLmiCtrl_MaskMcUrgent.mask() | v4::kUvdLmiCtrl_DataCoherencyEn.mask() |
                                 v4::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() | v4::kUvdLmiCtrl_WriteCleanTimer.place(8) | kDpgLmiCtrlBit20;
static_assert(kDpgVcpuCntl == 0x0FF00200 && kDpgLmiCtrl == 0x00307308);
constexpr uint32_t kDpgLmiCtrl2 = v4::kUvdLmiCtrl2_ReOfldMifWrReqNum.place(0x1F);
constexpr uint32_t kRasCntl = v4::kVcnRasCntl_VcpuVcodecRearm.mask() | v4::kVcnRasCntl_VcpuVcodecIhEn.mask() |
                              v4::kVcnRasCntl_VcpuVcodecPmiEn.mask() | v4::kVcnRasCntl_VcpuVcodecStallEn.mask();
constexpr uint32_t kRasSysIntEn = v4::kUvdSysIntEn_RascntlVcpuVcodecEn.mask();
static_assert(kRasCntl == 0x1111 && kRasSysIntEn == 0x04000000);

constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBootPollUs = 10'000, kBlkRstPulseUs = 10'000;
constexpr uint32_t kDoorbellMax = (1u << 26) - 1;   // VCN_RB1_DB_CTRL.OFFSET
static_assert(v4::kVcnRb1DbCtrl_Offset.bits == 26);

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

bool is_vcn53(IpVersion v) { return v.major == 5 && v.minor == 3; }
FwSharedKind shared_kind_for(VcnModel model) { return model == VcnModel::Vcn50 ? FwSharedKind::Vcn5 : FwSharedKind::Vcn4; }

}  // namespace

EngineStatus AmdVideoVcn4::finish() { return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok; }

EngineStatus AmdVideoVcn4::check(const AmdVideoVcn4Config& c, const AmdVideoPsp* psp) const {
  const VcnModel model = vcn_model(c.version);
  if (regs_for(model) == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  const VcnLayout& l = c.layout;
  if (l.buffer_bytes == 0 || l.stack.offset != l.firmware_part || l.context.offset != l.stack.offset + l.stack.bytes ||
      l.shared.offset != l.context.offset + l.context.bytes || l.buffer_bytes < l.shared.offset + l.shared.bytes) [[unlikely]]
    return EngineStatus::BadConfig;
  if (c.psp_load != (l.firmware_part == 0)) [[unlikely]] return EngineStatus::BadConfig;
  if ((c.vcpu_buffer & (kGpuPage - 1)) != 0 || c.vcpu_buffer == 0 || c.vcpu_buffer > UINT64_MAX - l.buffer_bytes) [[unlikely]]
    return EngineStatus::BadConfig;
  if (c.psp_load && (c.psp_tmr == 0 || (c.psp_tmr & (kGpuPage - 1)) != 0)) [[unlikely]] return EngineStatus::BadConfig;
  if (c.ring == 0 || (c.ring & 63) != 0 || c.ring_bytes == 0 || (c.ring_bytes & 63) != 0) [[unlikely]] return EngineStatus::BadConfig;
  if (c.doorbell > kDoorbellMax) [[unlikely]] return EngineStatus::BadConfig;
  if (c.shared == nullptr || c.shared->kind() != shared_kind_for(model)) [[unlikely]] return EngineStatus::BadConfig;
  if (is_vcn53(c.version) && c.psp_load && psp == nullptr) [[unlikely]] return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn4::check_dpg(const AmdVideoVcn4Config& c, const AmdVideoPsp* psp) const {
  const EngineStatus base = check(c, psp);
  if (base != EngineStatus::Ok) [[unlikely]] return base;
  if (c.dpg_sram.empty()) return EngineStatus::Ok;
  if (psp == nullptr || c.dpg_sram_address == 0 || (c.dpg_sram_address & 3) != 0 || c.dpg_sram.size() / 2 < kVcn4DpgRecords ||
      c.instance > 1) [[unlikely]]
    return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn4::security_level(const AmdVideoVcn4Config& c, AmdVideoPsp* psp) {
  // Sequences 4.2: VCN 5.3 with PSP-loaded firmware asks the PSP for SET_MMHUB_ECO_SEC_LEVEL before starting.
  if (!is_vcn53(c.version) || !c.psp_load) return EngineStatus::Ok;
  return psp->set_mmhub_eco_security_level() ? EngineStatus::Ok : EngineStatus::LoadFailed;
}

bool AmdVideoVcn4::clock_gating_off(const Vcn4Regs& r) {
  // UVD_CGC_CTRL: dynamic mode off, delays OR-ed in; every gate cleared and the register read back as 0; modes off; SUVD gates on and
  // SUVD modes off.
  regs_.write(r.cgc_ctrl, (regs_.read(r.cgc_ctrl) & ~v4::kUvdCgcCtrl_DynClockMode.mask()) | kCgcTiming);
  regs_.clear_bits(r.cgc_gate, kCgcGateBlocks);
  const bool released = wait_soc15(regs_, time_, r.cgc_gate, 0xFFFFFFFFu, 0);
  regs_.clear_bits(r.cgc_ctrl, kCgcModes);
  regs_.set_bits(r.suvd_cgc_gate, kSuvdGateBlocks);
  regs_.clear_bits(r.suvd_cgc_ctrl, kSuvdModes);
  return released;
}

void AmdVideoVcn4::clock_gating_on(const Vcn4Regs& r) {
  regs_.set_bits(r.cgc_ctrl, kCgcTiming);   // dynamic mode stays as it is (0), delays OR-ed in
  regs_.set_bits(r.cgc_ctrl, kCgcModes);
  regs_.set_bits(r.suvd_cgc_ctrl, kSuvdModes);
}

void AmdVideoVcn4::program_windows(const Vcn4Regs& r, const AmdVideoVcn4Config& c) {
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
}

void AmdVideoVcn4::program_windows_dpg(const Vcn4Regs& r, const AmdVideoVcn4Config& c, DpgWriter& w) {
  // 9.2 through DPG writes. With the SRAM image the PSP fills the firmware window's size and the stack window's address, and with PSP
  // load also the firmware window's address; they are recorded as 0 (Sequences 5.1 step 8: "VCN 4.0 does the same").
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
  w.write(r.gfx10_addr_config, c.gb_addr_config);
}

bool AmdVideoVcn4::boot_vcpu(const Vcn4Regs& r) {
  // Up to 10 attempts of 100 polls 10 ms apart for UVD_STATUS bit 1, pulsing BLK_RST (10 ms on, 10 ms off) between attempts (7.8).
  for (uint32_t attempt = 0; attempt < kBootAttempts; ++attempt) {
    if (wait_any(regs_, time_, r.status, kStatusIdle, kBootPolls, kBootPollUs)) return true;
    if (regs_.fault()) [[unlikely]] return false;
    regs_.set_bits(r.vcpu_cntl, kBlkRst);
    time_.delay_us(kBlkRstPulseUs);
    regs_.clear_bits(r.vcpu_cntl, kBlkRst);
    time_.delay_us(kBlkRstPulseUs);
  }
  return false;
}

void AmdVideoVcn4::abandon(const Vcn4Regs& r, const AmdVideoVcn4Config& c) {
  // A VCPU that never started is blocked from the registers, held in reset with its clock off, the busy mark cleared and the tiles gated
  // again: nothing runs.
  regs_.set_bits(r.rb_arb_ctrl, kVcpuDis);
  regs_.set_bits(r.vcpu_cntl, kBlkRst);
  regs_.clear_bits(r.vcpu_cntl, kClkEn);
  regs_.write(r.status, 0);
  (void)vcn_gate_tiles(regs_, time_, r.model, c.power_gating);
}

void AmdVideoVcn4::start_ring(const Vcn4Regs& r, const AmdVideoVcn4Config& c, bool doorbell_first) {
  // 7.8 steps 1 to 7: the doorbell (before the ring without DPG, after it with DPG), the base and size, the ring disabled while both
  // pointers are reset inside the fw_shared sq ring-reset handshake, then enabled and the handshake (and any DPG hold-off) cleared.
  const uint32_t doorbell = v4::kVcnRb1DbCtrl_Offset.place(c.doorbell) | v4::kVcnRb1DbCtrl_En.mask();
  if (doorbell_first) regs_.write(r.rb1_db_ctrl, doorbell);
  regs_.write(r.rb_base_lo, lo32(c.ring));
  regs_.write(r.rb_base_hi, hi32(c.ring));
  regs_.write(r.rb_size, c.ring_bytes / 4);
  regs_.clear_bits(r.rb_enable, kRb1En);
  (void)c.shared->set_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset);   // the kind was checked: cannot fail
  regs_.write(r.rb_rptr, 0);
  regs_.write(r.rb_wptr, 0);
  regs_.write(r.rb_wptr, regs_.read(r.rb_rptr));
  ring_wptr_ = regs_.read(r.rb_wptr);
  regs_.set_bits(r.rb_enable, kRb1En);
  (void)c.shared->clear_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset | fwshared::kQueueDpgHoldOff);
  if (!doorbell_first) regs_.write(r.rb1_db_ctrl, doorbell);
  (void)regs_.read(r.status);   // one read-back so that every write above has landed before a submission
}

EngineStatus AmdVideoVcn4::start(const AmdVideoVcn4Config& c, AmdVideoPsp* psp) {
  const EngineStatus valid = check(c, psp);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const Vcn4Regs& r = *regs_for(vcn_model(c.version));
  const EngineStatus level = security_level(c, psp);
  if (level != EngineStatus::Ok) [[unlikely]] return level;
  dpg_active_ = dpg_paused_ = false;
  // 1: static power gating off (PGFSM on 4.0, DLDO islands on 4.0.5 and 5.x).
  const EngineStatus power = vcn_ungate_tiles(regs_, time_, r.model, c.power_gating, c.instance);
  if (power != EngineStatus::Ok) [[unlikely]] return power;
  regs_.clear_fault();
  regs_.set_bits(r.status, kStatusBusy);                                        // 2
  if (r.has_cg_mpc && !c.mgcg && !clock_gating_off(r)) [[unlikely]] {           // 3
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(r.status, 0);
    (void)vcn_gate_tiles(regs_, time_, r.model, c.power_gating);
    return EngineStatus::PowerTimeout;
  }
  regs_.set_bits(r.vcpu_cntl, kClkEn);                                          // 4
  regs_.clear_bits(r.mastint, kMastintVcpu);                                    // 5
  regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);                                  // LMI MC and UMC channels on
  regs_.clear_bits(r.soft_reset, kSoftLmi | kSoftLmiUmc);
  regs_.set_bits(r.lmi_ctrl, kLmiCtrlEnables);                                  // 6
  if (r.has_cg_mpc) {                                                           // 7
    (void)regs_.update(r.mpc_cntl, v4::kUvdMpcCntl_ReplacementMode.mask(), kMpcReplacement);
    regs_.write(r.muxa0, kMuxA0);
    regs_.write(r.muxb0, kMuxB0);
    regs_.write(r.mux, kMux);
  }
  program_windows(r, c);                                                        // 8
  regs_.write(r.gfx10_addr_config, c.gb_addr_config);
  regs_.clear_bits(r.rb_arb_ctrl, kVcpuDis);                                    // VCPU register access unblocked
  regs_.clear_bits(r.vcpu_cntl, kBlkRst);                                       // the VCPU boots
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!boot_vcpu(r)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    abandon(r, c);
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(r.mastint, kMastintVcpu);                                      // 15
  regs_.clear_bits(r.status, kStatusBusy);                                      // 16
  start_ring(r, c, true);
  return finish();
}

EngineStatus AmdVideoVcn4::start_dpg(const AmdVideoVcn4Config& c, AmdVideoPsp* psp) {
  const EngineStatus valid = check_dpg(c, psp);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const Vcn4Regs& r = *regs_for(vcn_model(c.version));
  const EngineStatus level = security_level(c, psp);
  if (level != EngineStatus::Ok) [[unlikely]] return level;
  sram_bytes_ = 0;
  dpg_active_ = dpg_paused_ = false;
  regs_.clear_fault();
  // 1: the anti-hang state 1 first (an engine left gated would hang otherwise), then dynamic mode with power gating enabled.
  (void)regs_.update(r.power_status, r.power_state_mask, kPowerTilesOff);
  regs_.set_bits(r.power_status, kPgMode | kPgEn);
  // 2: the writes below go to the SRAM image or through the LMA window.
  DpgSramRecorder recorder(c.dpg_sram);
  const bool indirect = !c.dpg_sram.empty();
  DpgWriter w(regs_, r.model, indirect ? &recorder : nullptr);
  if (r.has_cg_mpc && !c.mgcg) {                                                // 3: clock gating (4.0, 4.0.5)
    w.write(r.cgc_ctrl, kCgcTiming);
    w.write(r.cgc_gate, 0);
    w.write(r.suvd_cgc_gate, kDpgSuvdGate);
    w.write(r.suvd_cgc_ctrl, 0);
  }
  w.write(r.vcpu_cntl, kDpgVcpuCntl | kBlkRst);                                 // 4
  w.write(r.mastint, 0);                                                        // 5
  w.write(r.lmi_ctrl, kDpgLmiCtrl);                                             // 6
  if (r.has_cg_mpc) {                                                           // 7
    w.write(r.mpc_cntl, kMpcReplacement);
    w.write(r.muxa0, kMuxA0);
    w.write(r.muxb0, kMuxB0);
    w.write(r.mux, kMux);
  }
  program_windows_dpg(r, c, w);                                                 // 8
  w.write(r.vcpu_cntl, kDpgVcpuCntl);                                           // 12 of 7.7 for VCN 4: BLK_RST released
  w.write(r.lmi_ctrl2, kDpgLmiCtrl2);                                           // 11
  if (r.has_ras && c.ras) {                                                     // RAS poison reporting before the master interrupt
    w.write(r.ras_cntl, kRasCntl);
    w.write(r.sys_int_en, kRasSysIntEn);
  }
  w.write(r.mastint, kMastintVcpu);                                             // 12
  if (!w.valid() || w.fault() || regs_.fault()) [[unlikely]] {
    regs_.clear_bits(r.power_status, kPgMode);   // back out of dynamic mode: nothing runs
    return EngineStatus::RegisterFault;
  }
  if (indirect) {                                                               // 13
    if (!psp->load_dpg_sram(c.instance, c.dpg_sram_address, recorder.bytes())) [[unlikely]] {
      regs_.clear_bits(r.power_status, kPgMode);
      return EngineStatus::LoadFailed;
    }
    sram_bytes_ = recorder.bytes();
  }
  dpg_active_ = true;
  start_ring(r, c, false);                                                      // 14: the unified ring, the doorbell last
  return finish();
}

EngineStatus AmdVideoVcn4::pause_dpg(const AmdVideoVcn4Config& c, bool pause) {
  const Vcn4Regs* rp = regs_for(vcn_model(c.version));
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (!dpg_active_) [[unlikely]] return EngineStatus::BadConfig;
  if (pause == dpg_paused_) return EngineStatus::Ok;
  const Vcn4Regs& r = *rp;
  regs_.clear_fault();
  const uint32_t request = regs_.read(r.dpg_pause) & ~kPauseAck;
  if (!pause) {
    regs_.write(r.dpg_pause, request & ~kPauseReq);   // unpause: no wait
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    dpg_paused_ = false;
    return EngineStatus::Ok;
  }
  if (!wait_soc15(regs_, time_, r.power_status, r.power_state_mask, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  regs_.write(r.dpg_pause, request | kPauseReq);
  if (!wait_soc15(regs_, time_, r.dpg_pause, kPauseAck, kPauseAck)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(r.dpg_pause, request & ~kPauseReq);   // withdraw the request the firmware never took
    return EngineStatus::PowerTimeout;
  }
  dpg_paused_ = true;   // the request stands: unpause is what undoes it
  if (r.model != VcnModel::Vcn50 && !wait_soc15(regs_, time_, r.power_status, r.power_state_mask, kPowerOn)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn4::stop_dpg(const Vcn4Regs& r, const AmdVideoVcn4Config& c) {
  // 15.4 with DPG. 4.0 and 5.0 unpause first; 4.0.5 does not. Then gated by the firmware, the ring drained, (4.0 and 4.0.5) gated again,
  // dynamic mode off. A wait that runs out refuses with Busy and leaves DPG on.
  if (r.model != VcnModel::Vcn405) {
    const EngineStatus unpaused = pause_dpg(c, false);
    if (unpaused != EngineStatus::Ok) [[unlikely]] return unpaused;
  }
  regs_.clear_fault();
  if (!wait_soc15(regs_, time_, r.power_status, r.power_state_mask, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  const uint32_t wptr = regs_.read(r.rb_wptr);
  if (!wait_soc15(regs_, time_, r.rb_rptr, 0xFFFFFFFFu, wptr)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  if (r.model != VcnModel::Vcn50 && !wait_soc15(regs_, time_, r.power_status, r.power_state_mask, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  regs_.clear_bits(r.power_status, kPgMode);
  (void)regs_.read(r.status);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_active_ = dpg_paused_ = false;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn4::stop(const AmdVideoVcn4Config& c) {
  const Vcn4Regs* rp = regs_for(vcn_model(c.version));
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.shared == nullptr || c.shared->kind() != shared_kind_for(rp->model)) [[unlikely]] return EngineStatus::BadConfig;
  const Vcn4Regs& r = *rp;
  (void)c.shared->set_queue_mode(SharedQueue::Unified, fwshared::kQueueDpgHoldOff);   // the firmware holds off DPG from here
  if (dpg_active_) return stop_dpg(r, c);
  regs_.clear_fault();
  // 1 to 3: idle, memory interface drained, UMC stalled and drained.
  const bool idle = wait_soc15(regs_, time_, r.status, 0x7, kStatusIdle);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!idle) [[unlikely]] return EngineStatus::Busy;
  const bool drained = wait_soc15(regs_, time_, r.lmi_status, kLmiClean, kLmiClean);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!drained) [[unlikely]] return EngineStatus::Busy;
  regs_.set_bits(r.lmi_ctrl2, kStallArbUmc);
  const bool umc = wait_soc15(regs_, time_, r.lmi_status, kUmcClean, kUmcClean);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!umc) [[unlikely]] return EngineStatus::Busy;
  regs_.set_bits(r.rb_arb_ctrl, kVcpuDis);                                      // VCPU register access blocked
  regs_.set_bits(r.vcpu_cntl, kBlkRst);                                         // VCPU in reset
  regs_.clear_bits(r.vcpu_cntl, kClkEn);                                        // 4
  regs_.set_bits(r.soft_reset, kSoftLmiUmc);                                    // 5
  regs_.set_bits(r.soft_reset, kSoftLmi);
  regs_.write(r.status, 0);                                                     // 6
  if (r.has_cg_mpc && !c.mgcg) clock_gating_on(r);                              // 7
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  const EngineStatus gated = vcn_gate_tiles(regs_, time_, r.model, c.power_gating);
  if (gated != EngineStatus::Ok) [[unlikely]] return gated;
  (void)regs_.read(r.status);
  return finish();
}

}  // namespace hardware::amd_video
