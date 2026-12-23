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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn403.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_video {

namespace v43 = reg::vcn403;
namespace v4 = reg::vcn40;
namespace v5 = reg::vcn50;

// The registers of one generation. 5.0.1 and 5.0.2 use the VCN 5.0.0 header; they have no clock-gating, MPC, GFX8 or RAS registers in
// these sequences (`is_403` false, those members unused).
struct Vcn403Regs {
  VcnModel model;
  bool is_403;
  reg::Reg status, cgc_ctrl, cgc_gate, suvd_cgc_gate, suvd_cgc_ctrl, vcpu_cntl, mastint, lmi_ctrl, lmi_ctrl2, lmi_status, mpc_cntl, muxa0,
      muxb0, mux, soft_reset, rb_arb_ctrl, gfx8_addr_config, gfx10_addr_config;
  reg::Reg cache_lo, cache_hi, cache1_lo, cache1_hi, cache2_lo, cache2_hi, offset0, size0, offset1, size1, offset2, size2;
  reg::Reg nc0_lo, nc0_hi, nc_offset0, nc_size0;
  reg::Reg rb1_db_ctrl, rb_enable, rb_base_lo, rb_base_hi, rb_size, rb_rptr, rb_wptr, power_status, dpg_pause, ras_cntl, vcpu_int_en2,
      sys_int_en;
  uint32_t power_state_mask;   // UVD_POWER_STATUS.UVD_POWER_STATUS: 2 bits on 4.0.3, 1 bit on 5.0.x
  uint32_t ring_enable;        // VCN_RB_ENABLE.RB_EN (4.0.3) or RB1_EN (5.0.x)
};

namespace {

constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }

constexpr reg::Reg kNone{0, 0, false};

constexpr Vcn403Regs kRegs403{VcnModel::Vcn403, true,
    v43::kUvdStatus, v43::kUvdCgcCtrl, v43::kUvdCgcGate, v43::kUvdSuvdCgcGate, v43::kUvdSuvdCgcCtrl, v43::kUvdVcpuCntl, v43::kUvdMastintEn,
    v43::kUvdLmiCtrl, v43::kUvdLmiCtrl2, v43::kUvdLmiStatus, v43::kUvdMpcCntl, v43::kUvdMpcSetMuxa0, v43::kUvdMpcSetMuxb0, v43::kUvdMpcSetMux,
    v43::kUvdSoftReset, v43::kUvdRbArbCtrl, v43::kUvdGfx8AddrConfig, v43::kUvdGfx10AddrConfig,
    v43::kUvdLmiVcpuCache64bitBarLow, v43::kUvdLmiVcpuCache64bitBarHigh, v43::kUvdLmiVcpuCache164bitBarLow, v43::kUvdLmiVcpuCache164bitBarHigh,
    v43::kUvdLmiVcpuCache264bitBarLow, v43::kUvdLmiVcpuCache264bitBarHigh, v43::kUvdVcpuCacheOffset0, v43::kUvdVcpuCacheSize0,
    v43::kUvdVcpuCacheOffset1, v43::kUvdVcpuCacheSize1, v43::kUvdVcpuCacheOffset2, v43::kUvdVcpuCacheSize2,
    v43::kUvdLmiVcpuNc064bitBarLow, v43::kUvdLmiVcpuNc064bitBarHigh, v43::kUvdVcpuNoncacheOffset0, v43::kUvdVcpuNoncacheSize0,
    v43::kVcnRb1DbCtrl, v43::kVcnRbEnable, v43::kUvdRbBaseLo, v43::kUvdRbBaseHi, v43::kUvdRbSize, v43::kUvdRbRptr, v43::kUvdRbWptr,
    v43::kUvdPowerStatus, v43::kUvdDpgPause, v43::kVcnRasCntl, v43::kUvdVcpuIntEn2, v43::kUvdSysIntEn,
    v43::kUvdPowerStatus_UvdPowerStatus.mask(), v43::kVcnRbEnable_RbEn.mask()};

constexpr Vcn403Regs kRegs501{VcnModel::Vcn501, false,
    v5::kUvdStatus, kNone, kNone, kNone, kNone, v5::kUvdVcpuCntl, v5::kUvdMastintEn,
    v5::kUvdLmiCtrl, v5::kUvdLmiCtrl2, v5::kUvdLmiStatus, kNone, kNone, kNone, kNone,
    v5::kUvdSoftReset, v5::kUvdRbArbCtrl, kNone, v5::kUvdGfx10AddrConfig,
    v5::kUvdLmiVcpuCache64bitBarLow, v5::kUvdLmiVcpuCache64bitBarHigh, v5::kUvdLmiVcpuCache164bitBarLow, v5::kUvdLmiVcpuCache164bitBarHigh,
    v5::kUvdLmiVcpuCache264bitBarLow, v5::kUvdLmiVcpuCache264bitBarHigh, v5::kUvdVcpuCacheOffset0, v5::kUvdVcpuCacheSize0,
    v5::kUvdVcpuCacheOffset1, v5::kUvdVcpuCacheSize1, v5::kUvdVcpuCacheOffset2, v5::kUvdVcpuCacheSize2,
    v5::kUvdLmiVcpuNc064bitBarLow, v5::kUvdLmiVcpuNc064bitBarHigh, v5::kUvdVcpuNoncacheOffset0, v5::kUvdVcpuNoncacheSize0,
    v5::kVcnRb1DbCtrl, v5::kVcnRbEnable, v5::kUvdRbBaseLo, v5::kUvdRbBaseHi, v5::kUvdRbSize, v5::kUvdRbRptr, v5::kUvdRbWptr,
    v5::kUvdPowerStatus, v5::kUvdDpgPause, kNone, kNone, kNone,
    v5::kUvdPowerStatus_UvdPowerStatus.mask(), v5::kVcnRbEnable_Rb1En.mask()};

constexpr Vcn403Regs with_model(Vcn403Regs r, VcnModel model) {
  r.model = model;
  return r;
}
constexpr Vcn403Regs kRegs502 = with_model(kRegs501, VcnModel::Vcn502);

const Vcn403Regs* regs_for(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn403: return &kRegs403;
    case VcnModel::Vcn501: return &kRegs501;
    case VcnModel::Vcn502: return &kRegs502;
    default: return nullptr;
  }
}

// The fields the sequences use sit at the same place on 4.0.3 and 5.0 (and on 4.0, whose resolved clock-gating values are reused); the
// code names the 4.0.3 ones.
static_assert(same(v43::kUvdVcpuCntl_BlkRst, v5::kUvdVcpuCntl_BlkRst) && same(v43::kUvdVcpuCntl_ClkEn, v5::kUvdVcpuCntl_ClkEn) &&
              same(v43::kUvdVcpuCntl_PrbTimeoutVal, v5::kUvdVcpuCntl_PrbTimeoutVal) &&
              same(v43::kUvdRbArbCtrl_VcpuDis, v5::kUvdRbArbCtrl_VcpuDis) && same(v43::kVcnRb1DbCtrl_Offset, v5::kVcnRb1DbCtrl_Offset) &&
              same(v43::kVcnRb1DbCtrl_En, v5::kVcnRb1DbCtrl_En) && same(v43::kUvdPowerStatus_UvdPgMode, v5::kUvdPowerStatus_UvdPgMode) &&
              same(v43::kUvdPowerStatus_UvdPgEn, v5::kUvdPowerStatus_UvdPgEn) &&
              same(v43::kUvdDpgPause_NjPauseDpgReq, v5::kUvdDpgPause_NjPauseDpgReq) &&
              same(v43::kUvdDpgPause_NjPauseDpgAck, v5::kUvdDpgPause_NjPauseDpgAck) &&
              same(v43::kUvdMastintEn_VcpuEn, v5::kUvdMastintEn_VcpuEn) && same(v43::kUvdLmiCtrl2_StallArbUmc, v5::kUvdLmiCtrl2_StallArbUmc) &&
              same(v43::kUvdLmiCtrl2_ReOfldMifWrReqNum, v5::kUvdLmiCtrl2_ReOfldMifWrReqNum) &&
              same(v43::kUvdSoftReset_LmiSoftReset, v5::kUvdSoftReset_LmiSoftReset) &&
              same(v43::kUvdSoftReset_LmiUmcSoftReset, v5::kUvdSoftReset_LmiUmcSoftReset) &&
              same(v43::kUvdLmiStatus_UmcWriteCleanRaw, v5::kUvdLmiStatus_UmcWriteCleanRaw) &&
              same(v43::kUvdLmiStatus_UmcReadCleanRaw, v5::kUvdLmiStatus_UmcReadCleanRaw) &&
              same(v43::kUvdLmiStatus_WriteCleanRaw, v5::kUvdLmiStatus_WriteCleanRaw) &&
              same(v43::kUvdLmiCtrl_VcpuDataCoherencyEn, v5::kUvdLmiCtrl_VcpuDataCoherencyEn) &&
              same(v43::kUvdLmiCtrl_WriteCleanTimer, v5::kUvdLmiCtrl_WriteCleanTimer) &&
              same(v43::kUvdLmiCtrl_ReqMode, v5::kUvdLmiCtrl_ReqMode) && same(v43::kUvdLmiCtrl_CrcReset, v5::kUvdLmiCtrl_CrcReset));
static_assert(same(v43::kUvdCgcCtrl_DynClockMode, v4::kUvdCgcCtrl_DynClockMode) &&
              same(v43::kUvdCgcCtrl_ClkGateDlyTimer, v4::kUvdCgcCtrl_ClkGateDlyTimer) &&
              same(v43::kUvdCgcCtrl_ClkOffDelay, v4::kUvdCgcCtrl_ClkOffDelay) && same(v43::kUvdCgcGate_Vcpu, v4::kUvdCgcGate_Vcpu) &&
              same(v43::kUvdCgcGate_Mmsch, v4::kUvdCgcGate_Mmsch) && same(v43::kUvdCgcCtrl_MmschMode, v4::kUvdCgcCtrl_MmschMode) &&
              same(v43::kUvdCgcCtrl_UdecReMode, v4::kUvdCgcCtrl_UdecReMode) && same(v43::kUvdCgcCtrl_VcpuMode, v4::kUvdCgcCtrl_VcpuMode) &&
              same(v43::kUvdSuvdCgcGate_Ime, v4::kUvdSuvdCgcGate_Ime) && same(v43::kUvdSuvdCgcGate_ImeHevc, v4::kUvdSuvdCgcGate_ImeHevc) &&
              same(v43::kUvdSuvdCgcCtrl_SiteMode, v4::kUvdSuvdCgcCtrl_SiteMode) &&
              same(v43::kUvdMpcCntl_ReplacementMode, v4::kUvdMpcCntl_ReplacementMode));

constexpr uint32_t kClkEn = v43::kUvdVcpuCntl_ClkEn.mask(), kBlkRst = v43::kUvdVcpuCntl_BlkRst.mask();
constexpr uint32_t kVcpuDis = v43::kUvdRbArbCtrl_VcpuDis.mask();
constexpr uint32_t kMastintVcpu = v43::kUvdMastintEn_VcpuEn.mask();
constexpr uint32_t kStallArbUmc = v43::kUvdLmiCtrl2_StallArbUmc.mask();
constexpr uint32_t kSoftLmi = v43::kUvdSoftReset_LmiSoftReset.mask(), kSoftLmiUmc = v43::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kPgMode = v43::kUvdPowerStatus_UvdPgMode.mask(), kPgEn = v43::kUvdPowerStatus_UvdPgEn.mask();
constexpr uint32_t kPauseReq = v43::kUvdDpgPause_NjPauseDpgReq.mask(), kPauseAck = v43::kUvdDpgPause_NjPauseDpgAck.mask();
constexpr uint32_t kPowerTilesOff = 1;                 // UVD_POWER_STATUS state 1 (the DPG start's anti-hang state, the pause's wait)
constexpr uint32_t kStatusIdle = 2, kStatusBusy = 4;   // UVD_STATUS IDLE (2 << VCPU_REPORT on these versions) and UVD_BUSY
static_assert(v43::kUvdStatus_VcpuReport.shift == 1 && v5::kUvdStatus_VcpuReport.shift == 1);

constexpr uint32_t kLmiCtrlEnables = v43::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v43::kUvdLmiCtrl_MaskMcUrgent.mask() |
                                     v43::kUvdLmiCtrl_DataCoherencyEn.mask() | v43::kUvdLmiCtrl_VcpuDataCoherencyEn.mask();
constexpr uint32_t kLmiClean = v43::kUvdLmiStatus_VcpuLmiWriteClean.mask() | v43::kUvdLmiStatus_ReadClean.mask() |
                               v43::kUvdLmiStatus_WriteClean.mask() | v43::kUvdLmiStatus_WriteCleanRaw.mask();
constexpr uint32_t kUmcClean = v43::kUvdLmiStatus_UmcReadCleanRaw.mask() | v43::kUvdLmiStatus_UmcWriteCleanRaw.mask();

// MPC set-up (7.6 step 7), as on VCN 1.0 to 4.0.
constexpr uint32_t kMpcReplacement = v43::kUvdMpcCntl_ReplacementMode.place(2);
constexpr uint32_t kMuxA0 = 1u | (2u << 8) | (3u << 16) | (4u << 24), kMuxB0 = kMuxA0;
constexpr uint32_t kMux = v43::kUvdMpcSetMux_Set0.place(0) | v43::kUvdMpcSetMux_Set1.place(1) | v43::kUvdMpcSetMux_Set2.place(2);
static_assert(kMuxA0 == 0x04030201 && kMux == 0x88);

// Software clock gating of 4.0.3 without DPG: the VCN 4.0 values (resolved from the reference driver, status file), the fields being at
// the same places (checked above).
constexpr uint32_t kCgcTiming = v43::kUvdCgcCtrl_ClkGateDlyTimer.place(1) | v43::kUvdCgcCtrl_ClkOffDelay.place(4);
constexpr uint32_t kCgcGateBlocks = 0x7FFFFu | v43::kUvdCgcGate_Mmsch.mask();
constexpr uint32_t kCgcModes = 0x3FFFF800u | v43::kUvdCgcCtrl_MmschMode.mask();
constexpr uint32_t kSuvdGateBlocks = 0x1FEFFFFu, kSuvdModes = 0x3FFu;
static_assert(kCgcGateBlocks == 0x17FFFF && kCgcModes == 0xBFFFF800u && kCgcTiming == 0x104);
// DPG clock gating of 4.0.3 (7.7 step 3): UVD_CGC_CTRL = (MGCG ? DYN_CLOCK_MODE : 0) | delays, UVD_CGC_GATE = 0, UVD_SUVD_CGC_GATE = 1,
// UVD_SUVD_CGC_CTRL = 0.
constexpr uint32_t kDpgSuvdGate = 1;

// DPG start values (Sequences 5.1 steps 4, 6, 10, 11).
constexpr uint32_t kDpgVcpuCntl = v43::kUvdVcpuCntl_PrbTimeoutVal.place(0xFF) | kClkEn;
constexpr uint32_t kDpgLmiCtrl = v43::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v43::kUvdLmiCtrl_ReqMode.mask() | v43::kUvdLmiCtrl_CrcReset.mask() |
                                 v43::kUvdLmiCtrl_MaskMcUrgent.mask() | v43::kUvdLmiCtrl_DataCoherencyEn.mask() |
                                 v43::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() | v43::kUvdLmiCtrl_WriteCleanTimer.place(8) | 0x00100000u;
static_assert(kDpgVcpuCntl == 0x0FF00200 && kDpgLmiCtrl == 0x00307308);
constexpr uint32_t kDpgLmiCtrl2 = v43::kUvdLmiCtrl2_ReOfldMifWrReqNum.place(0x1F);
constexpr uint32_t kRasCntl = v43::kVcnRasCntl_VcpuVcodecRearm.mask() | v43::kVcnRasCntl_VcpuVcodecIhEn.mask() |
                              v43::kVcnRasCntl_VcpuVcodecPmiEn.mask() | v43::kVcnRasCntl_VcpuVcodecStallEn.mask();
constexpr uint32_t kRasVcpuIntEn2 = v43::kUvdVcpuIntEn2_RascntlVcpuVcodecEn.mask();
constexpr uint32_t kRasSysIntEn = v43::kUvdSysIntEn_RascntlVcpuVcodecEn.mask();
static_assert(kRasCntl == 0x1111 && kRasVcpuIntEn2 == 0x2 && kRasSysIntEn == 0x04000000);

constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBlkRstPulseUs = 10'000;
constexpr uint32_t kDoorbellMax = (1u << 26) - 1;   // VCN_RB1_DB_CTRL.OFFSET
static_assert(v43::kVcnRb1DbCtrl_Offset.bits == 26);

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

FwSharedKind shared_kind_for(VcnModel model) { return model == VcnModel::Vcn403 ? FwSharedKind::Vcn4 : FwSharedKind::Vcn5; }

}  // namespace

uint32_t vcn403_boot_poll_us(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn403: return 10'000;
    case VcnModel::Vcn501: return 100'000;
    case VcnModel::Vcn502: return 1'000'000;
    default: return 0;
  }
}

EngineStatus AmdVideoVcn403::finish() { return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok; }

EngineStatus AmdVideoVcn403::check(const AmdVideoVcn403Config& c) const {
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
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn403::check_dpg(const AmdVideoVcn403Config& c, const AmdVideoPsp* psp) const {
  const EngineStatus base = check(c);
  if (base != EngineStatus::Ok) [[unlikely]] return base;
  if (c.dpg_sram.empty()) return EngineStatus::Ok;
  if (psp == nullptr || !c.psp_load || c.dpg_sram_address == 0 || (c.dpg_sram_address & 3) != 0 || c.dpg_sram.size() / 2 < kVcn403DpgRecords)
      [[unlikely]]
    return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn403::program_doorbell(const AmdVideoVcn403Config& c) {
  const VcnModel model = vcn_model(c.version);
  if (model != VcnModel::Vcn403) [[unlikely]] return model == VcnModel::Vcn501 || model == VcnModel::Vcn502 ? EngineStatus::BadConfig
                                                                                                           : EngineStatus::Unsupported;
  if (c.doorbell > kDoorbellMax) [[unlikely]] return EngineStatus::BadConfig;
  regs_.clear_fault();
  regs_.write(kRegs403.rb1_db_ctrl, v43::kVcnRb1DbCtrl_Offset.place(c.doorbell) | v43::kVcnRb1DbCtrl_En.mask());
  (void)regs_.read(kRegs403.rb1_db_ctrl);
  return finish();
}

bool AmdVideoVcn403::clock_gating_off(const Vcn403Regs& r) {
  regs_.write(r.cgc_ctrl, (regs_.read(r.cgc_ctrl) & ~v43::kUvdCgcCtrl_DynClockMode.mask()) | kCgcTiming);
  regs_.clear_bits(r.cgc_gate, kCgcGateBlocks);
  const bool released = wait_soc15(regs_, time_, r.cgc_gate, 0xFFFFFFFFu, 0);
  regs_.clear_bits(r.cgc_ctrl, kCgcModes);
  regs_.set_bits(r.suvd_cgc_gate, kSuvdGateBlocks);
  regs_.clear_bits(r.suvd_cgc_ctrl, kSuvdModes);
  return released;
}

void AmdVideoVcn403::clock_gating_on(const Vcn403Regs& r) {
  regs_.set_bits(r.cgc_ctrl, kCgcTiming);
  regs_.set_bits(r.cgc_ctrl, kCgcModes);
  regs_.set_bits(r.suvd_cgc_ctrl, kSuvdModes);
}

void AmdVideoVcn403::program_windows(const Vcn403Regs& r, const AmdVideoVcn403Config& c) {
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
  if (r.is_403) regs_.write(r.gfx8_addr_config, c.gb_addr_config);   // 5.0.x drop it on this path (Sequences 5.1)
  regs_.write(r.gfx10_addr_config, c.gb_addr_config);
}

void AmdVideoVcn403::program_windows_dpg(const Vcn403Regs& r, const AmdVideoVcn403Config& c, DpgWriter& w) {
  // Sequences 5.1 step 8: in indirect mode the firmware window's address, OFFSET0, SIZE0, the stack window's address and OFFSET1 are
  // recorded as 0 (the PSP fills them in). Through the LMA window the values of 9.2.
  const VcnLayout& l = c.layout;
  const bool indirect = w.indirect();
  const uint64_t firmware_base = indirect ? 0 : (c.psp_load ? c.psp_tmr : c.vcpu_buffer);
  w.write(r.cache_lo, lo32(firmware_base));
  w.write(r.cache_hi, hi32(firmware_base));
  w.write(r.offset0, indirect ? 0 : l.firmware.offset_register);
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
  w.write(r.nc0_lo, lo32(shared));   // NC0 BAR = fw_shared
  w.write(r.nc0_hi, hi32(shared));
  w.write(r.nc_offset0, 0);
  w.write(r.nc_size0, l.shared.size_register);
  if (r.is_403) w.write(r.gfx8_addr_config, c.gb_addr_config);
  w.write(r.gfx10_addr_config, c.gb_addr_config);
}

bool AmdVideoVcn403::boot_vcpu(const Vcn403Regs& r) {
  // Up to 10 attempts of 100 polls for UVD_STATUS bit 1 with the version's delay between polls, pulsing BLK_RST (10 ms on, 10 ms off)
  // between attempts (7.8, Sequences 5.1).
  const uint32_t interval = vcn403_boot_poll_us(r.model);
  for (uint32_t attempt = 0; attempt < kBootAttempts; ++attempt) {
    if (wait_any(regs_, time_, r.status, kStatusIdle, kBootPolls, interval)) return true;
    if (regs_.fault()) [[unlikely]] return false;
    regs_.set_bits(r.vcpu_cntl, kBlkRst);
    time_.delay_us(kBlkRstPulseUs);
    regs_.clear_bits(r.vcpu_cntl, kBlkRst);
    time_.delay_us(kBlkRstPulseUs);
  }
  return false;
}

void AmdVideoVcn403::start_ring(const Vcn403Regs& r, const AmdVideoVcn403Config& c) {
  // Sequences 5.1 steps 16 to 21 (5.0.x set FW_QUEUE_RING_RESET before, at step 14).
  regs_.write(r.rb_base_lo, lo32(c.ring));
  regs_.write(r.rb_base_hi, hi32(c.ring));
  regs_.write(r.rb_size, c.ring_bytes / 4);
  regs_.clear_bits(r.rb_enable, r.ring_enable);
  if (r.is_403) (void)c.shared->set_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset);   // kind checked: cannot fail
  regs_.write(r.rb_rptr, 0);
  regs_.write(r.rb_wptr, 0);
  if (r.model == VcnModel::Vcn501) regs_.write(r.rb_wptr, regs_.read(r.rb_rptr));
  ring_wptr_ = regs_.read(r.rb_wptr);
  regs_.set_bits(r.rb_enable, r.ring_enable);
  (void)c.shared->clear_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset | fwshared::kQueueDpgHoldOff);
  if (!r.is_403) {
    regs_.write(r.rb1_db_ctrl, v43::kVcnRb1DbCtrl_Offset.place(c.doorbell) | v43::kVcnRb1DbCtrl_En.mask());
    (void)regs_.read(r.rb1_db_ctrl);
  }
  (void)regs_.read(r.status);   // every write above has landed before a submission
}

EngineStatus AmdVideoVcn403::start(const AmdVideoVcn403Config& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const Vcn403Regs& r = *regs_for(vcn_model(c.version));
  dpg_active_ = dpg_paused_ = false;
  regs_.clear_fault();
  regs_.set_bits(r.status, kStatusBusy);
  if (r.is_403 && !c.mgcg && !clock_gating_off(r)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(r.status, 0);
    return EngineStatus::PowerTimeout;
  }
  regs_.set_bits(r.vcpu_cntl, kClkEn);
  regs_.clear_bits(r.mastint, kMastintVcpu);
  regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);
  regs_.clear_bits(r.soft_reset, kSoftLmi | kSoftLmiUmc);
  regs_.set_bits(r.lmi_ctrl, kLmiCtrlEnables);
  if (r.is_403) {
    (void)regs_.update(r.mpc_cntl, v43::kUvdMpcCntl_ReplacementMode.mask(), kMpcReplacement);
    regs_.write(r.muxa0, kMuxA0);
    regs_.write(r.muxb0, kMuxB0);
    regs_.write(r.mux, kMux);
  }
  program_windows(r, c);
  regs_.clear_bits(r.rb_arb_ctrl, kVcpuDis);
  regs_.clear_bits(r.vcpu_cntl, kBlkRst);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!boot_vcpu(r)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.set_bits(r.rb_arb_ctrl, kVcpuDis);
    regs_.set_bits(r.vcpu_cntl, kBlkRst);
    regs_.clear_bits(r.vcpu_cntl, kClkEn);
    regs_.write(r.status, 0);
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(r.mastint, kMastintVcpu);
  regs_.clear_bits(r.status, kStatusBusy);
  if (!r.is_403) (void)c.shared->set_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset);
  start_ring(r, c);
  return finish();
}

EngineStatus AmdVideoVcn403::start_dpg(const AmdVideoVcn403Config& c, AmdVideoPsp* psp) {
  const EngineStatus valid = check_dpg(c, psp);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const Vcn403Regs& r = *regs_for(vcn_model(c.version));
  sram_bytes_ = 0;
  dpg_active_ = dpg_paused_ = false;
  regs_.clear_fault();
  // 1: state 1 first, then dynamic mode (4.0.3 with UVD_PG_EN).
  (void)regs_.update(r.power_status, r.power_state_mask, kPowerTilesOff);
  regs_.set_bits(r.power_status, r.is_403 ? kPgMode | kPgEn : kPgMode);
  // 2: the AID marker opens the image; the writes below are normalized to the AID unless RRMT is on.
  DpgSramRecorder recorder(c.dpg_sram);
  const bool indirect = !c.dpg_sram.empty();
  if (indirect) recorder.record(kDpgAidMarker, r.model == VcnModel::Vcn502 ? c.physical_instance : c.aid);
  DpgWriter w(regs_, r.model, indirect ? &recorder : nullptr, c.rrmt);
  if (r.is_403) {                                                               // 3
    w.write(r.cgc_ctrl, (c.mgcg ? v43::kUvdCgcCtrl_DynClockMode.mask() : 0u) | kCgcTiming);
    w.write(r.cgc_gate, 0);
    w.write(r.suvd_cgc_gate, kDpgSuvdGate);
    w.write(r.suvd_cgc_ctrl, 0);
  }
  w.write(r.vcpu_cntl, kDpgVcpuCntl | kBlkRst);                                 // 4
  w.write(r.mastint, 0);                                                        // 5
  w.write(r.lmi_ctrl, kDpgLmiCtrl);                                             // 6
  if (r.is_403) {                                                               // 7
    w.write(r.mpc_cntl, kMpcReplacement);
    w.write(r.muxa0, kMuxA0);
    w.write(r.muxb0, kMuxB0);
    w.write(r.mux, kMux);
  }
  program_windows_dpg(r, c, w);                                                 // 8
  w.write(r.vcpu_cntl, kDpgVcpuCntl);                                           // 9
  w.write(r.lmi_ctrl2, kDpgLmiCtrl2);                                           // 10
  if (r.is_403 && c.ras) {                                                      // 11
    w.write(r.ras_cntl, kRasCntl);
    w.write(r.vcpu_int_en2, kRasVcpuIntEn2);
    w.write(r.sys_int_en, kRasSysIntEn);
  }
  w.write(r.mastint, kMastintVcpu);                                             // 12
  if (!w.valid() || w.fault() || regs_.fault()) [[unlikely]] {
    regs_.clear_bits(r.power_status, kPgMode);   // back out of dynamic mode: nothing runs
    return EngineStatus::RegisterFault;
  }
  if (indirect) {                                                               // 13: VCN0_RAM for every instance
    if (!psp->load_dpg_sram(0, c.dpg_sram_address, recorder.bytes())) [[unlikely]] {
      regs_.clear_bits(r.power_status, kPgMode);
      return EngineStatus::LoadFailed;
    }
    sram_bytes_ = recorder.bytes();
  }
  dpg_active_ = true;
  if (!r.is_403) (void)c.shared->set_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset);   // 14
  const EngineStatus paused = request_pause(r);                                 // 15
  if (paused != EngineStatus::Ok) [[unlikely]] return paused;
  start_ring(r, c);                                                             // 16 to 21
  return finish();
}

EngineStatus AmdVideoVcn403::request_pause(const Vcn403Regs& r) {
  regs_.clear_fault();
  const uint32_t request = regs_.read(r.dpg_pause) & ~kPauseAck;
  if (r.is_403 && !wait_soc15(regs_, time_, r.power_status, r.power_state_mask, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  regs_.write(r.dpg_pause, request | kPauseReq);
  if (!wait_soc15(regs_, time_, r.dpg_pause, kPauseAck, kPauseAck)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(r.dpg_pause, request & ~kPauseReq);   // withdraw the request the firmware never took
    return EngineStatus::PowerTimeout;
  }
  dpg_paused_ = true;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn403::pause_dpg(const AmdVideoVcn403Config& c, bool pause) {
  const Vcn403Regs* rp = regs_for(vcn_model(c.version));
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (!dpg_active_) [[unlikely]] return EngineStatus::BadConfig;
  if (pause == dpg_paused_) return EngineStatus::Ok;
  if (pause) return request_pause(*rp);
  regs_.clear_fault();
  const uint32_t request = regs_.read(rp->dpg_pause) & ~kPauseAck;
  regs_.write(rp->dpg_pause, request & ~kPauseReq);   // unpause: no wait
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_paused_ = false;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn403::stop_dpg(const Vcn403Regs& r, const AmdVideoVcn403Config& c) {
  // 15.4 with DPG: unpause, UVD_POWER_STATUS == 1, the ring drained (read pointer == write pointer), PG_MODE cleared. A wait that runs
  // out refuses with Busy and leaves DPG on.
  const EngineStatus unpaused = pause_dpg(c, false);
  if (unpaused != EngineStatus::Ok) [[unlikely]] return unpaused;
  regs_.clear_fault();
  if (!wait_soc15(regs_, time_, r.power_status, r.power_state_mask, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  const uint32_t wptr = regs_.read(r.rb_wptr);
  if (!wait_soc15(regs_, time_, r.rb_rptr, 0xFFFFFFFFu, wptr)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  regs_.clear_bits(r.power_status, kPgMode);
  (void)regs_.read(r.status);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_active_ = dpg_paused_ = false;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn403::stop(const AmdVideoVcn403Config& c) {
  const Vcn403Regs* rp = regs_for(vcn_model(c.version));
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.shared == nullptr || c.shared->kind() != shared_kind_for(rp->model)) [[unlikely]] return EngineStatus::BadConfig;
  const Vcn403Regs& r = *rp;
  (void)c.shared->set_queue_mode(SharedQueue::Unified, fwshared::kQueueDpgHoldOff);
  if (dpg_active_) return stop_dpg(r, c);
  regs_.clear_fault();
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
  regs_.set_bits(r.rb_arb_ctrl, kVcpuDis);
  regs_.set_bits(r.vcpu_cntl, kBlkRst);
  regs_.clear_bits(r.vcpu_cntl, kClkEn);
  regs_.set_bits(r.soft_reset, kSoftLmiUmc);
  regs_.set_bits(r.soft_reset, kSoftLmi);
  regs_.write(r.status, 0);
  if (r.is_403 && !c.mgcg) clock_gating_on(r);
  (void)regs_.read(r.status);
  return finish();
}

}  // namespace hardware::amd_video
