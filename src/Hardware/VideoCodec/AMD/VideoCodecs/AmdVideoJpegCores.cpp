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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpegCores.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_video {

namespace {

constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }
constexpr reg::Reg kNone{0, 0xFF, false};

// The registers of one version. The ring and JMI registers are ring 0's; ring k's are displaced by delta(k).
struct CoreRegs {
  reg::Reg power_status, pgfsm_config, pgfsm_status, cgc_ctrl, cgc_gate, gfx8, gfx10, jmi, sys_int, db_ctrl, core_rst;
  reg::Reg vmid, bar_lo, bar_hi, rb_cntl, rptr, wptr, size, stall, clean, drop;
  uint32_t max_rings;
};

namespace a = reg::vcn403;
constexpr CoreRegs k403{a::kUvdJpegPowerStatus, a::kUvdPgfsmConfig, a::kUvdPgfsmStatus, a::kJpegCgcCtrl, a::kJpegCgcGate,
                        a::kJpegDecGfx8AddrConfig, a::kJpegDecGfx10AddrConfig, a::kUvdJmiCntl, a::kJpegSysIntEn, a::kVcnJpegDbCtrl,
                        a::kJpegCoreRstCtrl, a::kUvdJmi0UvdLmiJrbcRbVmid, a::kUvdJmi0UvdLmiJrbcRb64bitBarLow,
                        a::kUvdJmi0UvdLmiJrbcRb64bitBarHigh, a::kUvdJrbc0UvdJrbcRbCntl, a::kUvdJrbc0UvdJrbcRbRptr,
                        a::kUvdJrbc0UvdJrbcRbWptr, a::kUvdJrbc0UvdJrbcRbSize, a::kUvdJmi0UvdJmiClientStall,
                        a::kUvdJmi0UvdJmiClientCleanStatus, a::kUvdJmi0JpegLmiDrop, 8};
// 5.0.1 / 5.0.2 use the VCN 5.0.0 header; the JMI0 client registers and JPEG_CORE_RST_CTRL are driver-local constants of jpeg_v5_0_1.c.
namespace b = reg::vcn50;
namespace l = reg::local::jpeg_v5_0_1;
constexpr reg::Reg local_reg(uint32_t dword, uint32_t base_index) { return reg::Reg{dword, static_cast<uint8_t>(base_index), false}; }
constexpr CoreRegs k501{b::kUvdJpegPowerStatus, kNone, kNone, kNone, kNone, kNone, b::kJpegDecGfx10AddrConfig, b::kUvdJmiCntl,
                        b::kJpegSysIntEn, b::kVcnJpegDbCtrl, local_reg(l::kJpegCoreRstCtrl, l::kJpegCoreRstCtrlBaseIdx),
                        b::kUvdLmiJrbcRbVmid, b::kUvdLmiJrbcRb64bitBarLow, b::kUvdLmiJrbcRb64bitBarHigh, b::kUvdJrbcRbCntl,
                        b::kUvdJrbcRbRptr, b::kUvdJrbcRbWptr, b::kUvdJrbcRbSize,
                        local_reg(l::kUvdJmi0UvdJmiClientStall, l::kUvdJmi0UvdJmiClientStallBaseIdx),
                        local_reg(l::kUvdJmi0UvdJmiClientCleanStatus, l::kUvdJmi0UvdJmiClientCleanStatusBaseIdx),
                        local_reg(l::kUvdJmi0JpegLmiDrop, l::kUvdJmi0JpegLmiDropBaseIdx), 10};
// The 5.0.1 constants agree with the 4.0.3 header and with the 5.0.2 constants.
static_assert(l::kUvdJrbc0UvdJrbcRbWptr == b::kUvdJrbcRbWptr.dword && l::kUvdJmi0UvdJmiClientStall == a::kUvdJmi0UvdJmiClientStall.dword &&
              l::kJpegCoreRstCtrl == a::kJpegCoreRstCtrl.dword && l::kUvdJmi0JpegLmiDrop == a::kUvdJmi0JpegLmiDrop.dword &&
              reg::local::jpeg_v5_0_2::kJpegCoreRstCtrl == l::kJpegCoreRstCtrl &&
              reg::local::jpeg_v5_0_2::kUvdJmi0UvdJmiClientCleanStatus == l::kUvdJmi0UvdJmiClientCleanStatus);
// Ring 9 of 5.0.x (delta 0x40 x 9 - 0x440) lands on its named UVD_JRBC9_* registers.
static_assert(int64_t{l::kUvdJrbc0UvdJrbcRbWptr} + 0x40 * 9 - 0x440 == l::kUvdJrbc9UvdJrbcRbWptr &&
              l::kUvdJrbc9UvdJrbcRbWptrBaseIdx == l::kUvdJrbc0UvdJrbcRbWptrBaseIdx);

static_assert(same(a::kJpegSysIntEn_Djrbc0, b::kJpegSysIntEn_Djrbc0) && same(a::kUvdJmiCntl_SoftReset, b::kUvdJmiCntl_SoftReset) &&
              same(a::kUvdJpegPowerStatus_JpegPowerStatus, b::kUvdJpegPowerStatus_JpegPowerStatus) &&
              same(a::kUvdJpegPowerStatus_JpegPgMode, b::kUvdJpegPowerStatus_JpegPgMode) &&
              same(a::kVcnJpegDbCtrl_Offset, b::kVcnJpegDbCtrl_Offset) && same(a::kVcnJpegDbCtrl_En, b::kVcnJpegDbCtrl_En) &&
              same(a::kUvdJrbc0UvdJrbcRbCntl_RbNoFetch, b::kUvdJrbcRbCntl_RbNoFetch) &&
              same(a::kUvdJrbc0UvdJrbcRbCntl_RbRptrWrEn, b::kUvdJrbcRbCntl_RbRptrWrEn));

constexpr uint32_t kAntiHang = a::kUvdJpegPowerStatus_JpegPowerStatus.mask();
constexpr uint32_t kPgMode = a::kUvdJpegPowerStatus_JpegPgMode.mask();
constexpr reg::Field kUvdj = a::kUvdPgfsmConfig_UvdjPwrConfig;
constexpr uint32_t kDjrbc0 = a::kJpegSysIntEn_Djrbc0.mask();
constexpr uint32_t kRbNoFetch = a::kUvdJrbc0UvdJrbcRbCntl_RbNoFetch.mask(), kRbRptrWrEn = a::kUvdJrbc0UvdJrbcRbCntl_RbRptrWrEn.mask();
constexpr uint32_t kMaxRingDwords = 0xFFFFF;
constexpr uint32_t kMaxDoorbell = a::kVcnJpegDbCtrl_Offset.mask() >> a::kVcnJpegDbCtrl_Offset.shift;
// 4.0.3 clock gating: the decoder mode bit the driver moves is JPEG0_DEC_MODE << 1 (JPEG1_DEC_MODE, bit 17), with the dynamic mode and
// the delays; the gates are JMCIF, JRBBM and one decoder per ring.
constexpr uint32_t kDyn = a::kJpegCgcCtrl_DynClockMode.mask();
constexpr uint32_t kDecModeShifted = a::kJpegCgcCtrl_Jpeg0DecMode.mask() << 1;
constexpr uint32_t kTimingMask = a::kJpegCgcCtrl_ClkGateDlyTimer.mask() | a::kJpegCgcCtrl_ClkOffDelay.mask();
constexpr uint32_t kTiming = a::kJpegCgcCtrl_ClkGateDlyTimer.place(1) | a::kJpegCgcCtrl_ClkOffDelay.place(4);
constexpr uint32_t kGateShared = a::kJpegCgcGate_Jmcif.mask() | a::kJpegCgcGate_Jrbbm.mask();
// The core reset: all five JMI clients of the core.
constexpr uint32_t kClients = 0x1F;

const CoreRegs* regs_for(JpegModel model) {
  switch (model) {
    case JpegModel::Jpeg403: return &k403;
    case JpegModel::Jpeg501: return &k501;
    default: return nullptr;
  }
}

// The interrupt bit of a ring (6.7, 6.8).
uint32_t ring_interrupt(JpegModel model, uint32_t ring) {
  return model == JpegModel::Jpeg501 && ring >= 8 ? kDjrbc0 << (ring + 12) : kDjrbc0 << ring;
}

}  // namespace

bool jpeg_core_delta(JpegModel model, uint32_t ring, int32_t* delta) {
  const CoreRegs* r = regs_for(model);
  if (r == nullptr || ring >= r->max_rings) [[unlikely]] return false;
  const int32_t k = static_cast<int32_t>(ring);
  if (k == 0) *delta = 0;
  else if (k <= 8) *delta = 0x40 * k - 0xC80;
  else *delta = 0x40 * k - 0x440;
  return true;
}

EngineStatus AmdVideoJpegCores::check(const AmdVideoJpegCoresConfig& c) const {
  const CoreRegs* r = regs_for(c.model);
  if (r == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.rings == 0 || c.rings > r->max_rings) [[unlikely]] return EngineStatus::BadConfig;
  for (uint32_t k = 0; k < c.rings; ++k) {
    const AmdVideoJpegCoresConfig::Ring& ring = c.ring[k];
    if (ring.address == 0 || (ring.address & 63) != 0 || ring.bytes == 0 || (ring.bytes & 63) != 0 || ring.bytes / 4 > kMaxRingDwords)
        [[unlikely]]
      return EngineStatus::BadConfig;
    if (ring.doorbell && ring.doorbell_index > kMaxDoorbell) [[unlikely]] return EngineStatus::BadConfig;
  }
  return EngineStatus::Ok;
}

void AmdVideoJpegCores::clock_gating(const AmdVideoJpegCoresConfig& c, bool gate) {
  const CoreRegs& r = *regs_for(c.model);
  if (c.model != JpegModel::Jpeg403) return;   // 5.0.x has no software clock gating (Sequences 5.1)
  uint32_t mask = kTimingMask, value = kTiming;
  if (c.mgcg) {   // without MGCG the driver's clearing mask is ~0: DYN_CLOCK_MODE is left as it is
    mask |= kDyn | kDecModeShifted;
    value |= kDyn | (gate ? kDecModeShifted : 0);
  }
  (void)regs_.update(r.cgc_ctrl, mask, value);
  uint32_t blocks = kGateShared;
  for (uint32_t k = 0; k < c.rings; ++k) blocks |= a::kJpegCgcGate_Jpeg0Dec.mask() << k;
  (void)regs_.update(r.cgc_gate, blocks, gate ? blocks : 0);
}

EngineStatus AmdVideoJpegCores::start(const AmdVideoJpegCoresConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const CoreRegs& r = *regs_for(c.model);
  regs_.clear_fault();
  if (c.model == JpegModel::Jpeg403) {
    regs_.write(r.pgfsm_config, kUvdj.place(1));   // 1: UVDJ on, the value alone
    const bool on = wait_soc15(regs_, time_, r.pgfsm_status, kUvdj.mask(), 0);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if (!on) [[unlikely]] return EngineStatus::PowerTimeout;
    regs_.clear_bits(r.power_status, kAntiHang);      // 2
    clock_gating(c, false);                           // 3
    regs_.write(r.gfx8, c.gb_addr_config);            // 4
    regs_.write(r.gfx10, c.gb_addr_config);
  } else {
    regs_.clear_bits(r.power_status, kAntiHang);
    regs_.clear_bits(r.power_status, kPgMode);        // static PG mode
    if (c.instance0 != nullptr) {
      c.instance0->clear_fault();
      c.instance0->write(r.gfx10, c.gb_addr_config);
      if (c.instance0->fault()) [[unlikely]] return EngineStatus::RegisterFault;
    } else {
      regs_.write(r.gfx10, c.gb_addr_config);
    }
  }
  regs_.clear_bits(r.jmi, a::kUvdJmiCntl_SoftReset.mask());   // 5
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  for (uint32_t k = 0; k < c.rings; ++k) {
    const EngineStatus ring = start_ring(c, k);
    if (ring != EngineStatus::Ok) [[unlikely]] return ring;
  }
  return EngineStatus::Ok;
}

EngineStatus AmdVideoJpegCores::start_ring(const AmdVideoJpegCoresConfig& c, uint32_t ring) {
  const CoreRegs* rp = regs_for(c.model);
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (ring >= c.rings || check(c) != EngineStatus::Ok) [[unlikely]] return EngineStatus::BadConfig;
  const CoreRegs& r = *rp;
  int32_t delta = 0;
  if (!jpeg_core_delta(c.model, ring, &delta)) [[unlikely]] return EngineStatus::BadConfig;
  reg::Reg vmid, cntl, bar_lo, bar_hi, rptr, wptr, size;
  if (!regs_.displaced(r.vmid, delta, &vmid) || !regs_.displaced(r.rb_cntl, delta, &cntl) || !regs_.displaced(r.bar_lo, delta, &bar_lo) ||
      !regs_.displaced(r.bar_hi, delta, &bar_hi) || !regs_.displaced(r.rptr, delta, &rptr) || !regs_.displaced(r.wptr, delta, &wptr) ||
      !regs_.displaced(r.size, delta, &size)) [[unlikely]]
    return EngineStatus::RegisterFault;
  const AmdVideoJpegCoresConfig::Ring& ring_config = c.ring[ring];
  regs_.clear_fault();
  regs_.set_bits(r.sys_int, ring_interrupt(c.model, ring));
  regs_.write(vmid, 0);
  regs_.write(cntl, kRbNoFetch | kRbRptrWrEn);
  regs_.write(bar_lo, static_cast<uint32_t>(ring_config.address));
  regs_.write(bar_hi, static_cast<uint32_t>(ring_config.address >> 32));
  regs_.write(rptr, 0);
  regs_.write(wptr, 0);
  regs_.write(cntl, kRbRptrWrEn);
  regs_.write(size, ring_config.bytes / 4);
  return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

EngineStatus AmdVideoJpegCores::stop(const AmdVideoJpegCoresConfig& c) {
  const CoreRegs* rp = regs_for(c.model);
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (c.rings == 0 || c.rings > rp->max_rings) [[unlikely]] return EngineStatus::BadConfig;
  regs_.clear_fault();
  regs_.set_bits(rp->jmi, a::kUvdJmiCntl_SoftReset.mask());
  clock_gating(c, true);
  regs_.set_bits(rp->power_status, kAntiHang);   // no tile gating on either version
  return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

EngineStatus AmdVideoJpegCores::program_doorbells(const AmdVideoJpegCoresConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const CoreRegs& r = *regs_for(c.model);
  regs_.clear_fault();
  for (uint32_t k = 0; k < c.rings; ++k) {
    if (!c.ring[k].doorbell) continue;
    // Ring k's VCN_JPEG_DB_CTRL: (k ? k - 0x15 : 0) dwords from ring 0's on 4.0.3, k dwords on 5.0.x (status file).
    const int32_t delta = c.model == JpegModel::Jpeg403 ? (k == 0 ? 0 : static_cast<int32_t>(k) - 0x15) : static_cast<int32_t>(k);
    reg::Reg db;
    if (!regs_.displaced(r.db_ctrl, delta, &db)) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(db, a::kVcnJpegDbCtrl_Offset.place(c.ring[k].doorbell_index) | a::kVcnJpegDbCtrl_En.mask());
  }
  return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

EngineStatus AmdVideoJpegCores::core_reset(const AmdVideoJpegCoresConfig& c, uint32_t ring) {
  const CoreRegs* rp = regs_for(c.model);
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (ring >= c.rings || check(c) != EngineStatus::Ok) [[unlikely]] return EngineStatus::BadConfig;
  const CoreRegs& r = *rp;
  int32_t delta = 0;
  if (!jpeg_core_delta(c.model, ring, &delta)) [[unlikely]] return EngineStatus::BadConfig;
  reg::Reg stall, clean, drop;
  if (!regs_.displaced(r.stall, delta, &stall) || !regs_.displaced(r.clean, delta, &clean) || !regs_.displaced(r.drop, delta, &drop))
      [[unlikely]]
    return EngineStatus::RegisterFault;
  regs_.clear_fault();
  regs_.write(stall, kClients);
  const bool drained = wait_soc15(regs_, time_, clean, kClients, kClients);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!drained) [[unlikely]] {
    regs_.write(stall, 0);   // the clients are released again; the core was not reset
    return EngineStatus::Busy;
  }
  regs_.write(drop, kClients);
  regs_.write(r.core_rst, 1u << ring);
  regs_.write(stall, 0);
  regs_.write(drop, 0);
  regs_.write(r.core_rst, 0);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return start_ring(c, ring);
}

uint32_t AmdVideoJpegCores::read_wptr(JpegModel model, uint32_t ring) {
  const CoreRegs* r = regs_for(model);
  int32_t delta = 0;
  reg::Reg wptr;
  if (r == nullptr || !jpeg_core_delta(model, ring, &delta) || !regs_.displaced(r->wptr, delta, &wptr)) [[unlikely]] return 0xFFFFFFFFu;
  return regs_.read(wptr);
}

}  // namespace hardware::amd_video
