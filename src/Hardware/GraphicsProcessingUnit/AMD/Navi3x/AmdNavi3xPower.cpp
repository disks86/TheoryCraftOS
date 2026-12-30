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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace gc = reg::gc;
constexpr uint32_t m(driver::RegisterField f) { return f.mask(); }

constexpr uint32_t kGuiIdleBits = m(gc::CpIntCntlRing0::kCntxBusyIntEnable) | m(gc::CpIntCntlRing0::kCntxEmptyIntEnable) |
                                  m(gc::CpIntCntlRing0::kCmpBusyIntEnable) | m(gc::CpIntCntlRing0::kGfxIdleIntEnable);
// 15.4 GFX soft reset step 1: the same four busy / idle enables, in CP_INT_CNTL (not the ring 0 copy that clock gating uses).
constexpr uint32_t kSoftResetIdleBits = m(gc::CpIntCntl::kCntxBusyIntEnable) | m(gc::CpIntCntl::kCntxEmptyIntEnable) |
                                        m(gc::CpIntCntl::kCmpBusyIntEnable) | m(gc::CpIntCntl::kGfxIdleIntEnable);
constexpr uint32_t kSoftResetBits = m(gc::GrbmSoftReset::kSoftResetCp) | m(gc::GrbmSoftReset::kSoftResetGfx) |
                                    m(gc::GrbmSoftReset::kSoftResetCpf) | m(gc::GrbmSoftReset::kSoftResetCpc) |
                                    m(gc::GrbmSoftReset::kSoftResetCpg);
constexpr uint32_t kDequeueReset = 2;   // CP_HQD_DEQUEUE_REQUEST.DEQUEUE_REQ: reset
constexpr uint32_t kSeBroadcastWrites = 0x80000000u;
constexpr uint32_t kAllVmidsButZero = 0xFFFFFFFEu;

bool poll_zero(AmdNavi3xGc& g, driver::ITimeSource& time, reg::Reg r, uint32_t mask) {
  return driver::IRegisterSpace::poll(time, kUsecTimeoutUs, kPollStepUs, [&] { return (g.read(r) & mask) == 0; });
}

// The value written to a register only when it changes (15.3 writes are on lines the RLC also uses).
void write_changed(AmdNavi3xGc& g, reg::Reg r, uint32_t mask, uint32_t value) {
  const uint32_t old = g.read(r);
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next != old) g.write(r, next);
}

}  // namespace

const char* power_status_name(PowerStatus status) {
  switch (status) {
    case PowerStatus::kOk: return "ok";
    case PowerStatus::kNotApplicable: return "not applicable";
    case PowerStatus::kSafeMode: return "RLC safe mode not acknowledged";
    case PowerStatus::kMutex: return "CP index mutex not taken";
    case PowerStatus::kTimeout: return "timeout";
    case PowerStatus::kBadConfig: return "bad configuration";
  }
  return "unknown";
}

PowerStatus set_gfx_clock_gating(AmdNavi3xGc& g, driver::ITimeSource& time, const ChipInfo& chip, bool enable, uint32_t sdma_instances,
                                 GfxClockGatingReport* report) {
  const uint32_t flags = chip.cg_flags & kGfxCgFlags;
  if (sdma_instances > 2) [[unlikely]] return PowerStatus::kBadConfig;
  if (flags == 0) return PowerStatus::kNotApplicable;
  RlcSafeMode safe(g, time);
  if (!safe.entered()) [[unlikely]] return PowerStatus::kSafeMode;
  using O = gc::RlcCgttMgcgOverride;
  const reg::Reg override_reg = g.at<O>();
  const bool cgcg = (flags & kCgGfxCgcg) != 0, cgls = (flags & kCgGfxCgls) != 0;
  const bool cgcg3d = (flags & kCgGfx3dCgcg) != 0, cgls3d = (flags & kCgGfx3dCgls) != 0;
  uint32_t applied = 0;
  // 1. Coarse grain and light sleep.
  if (cgcg | cgls) {
    uint32_t overrides = (cgcg ? m(O::kGfxipCgcgOverride) : 0u) | (cgls ? m(O::kGfxipCglsOverride) : 0u);
    overrides |= (cgcg3d | cgls3d) ? m(O::kGfxipGfx3dCgOverride) : 0u;
    write_changed(g, override_reg, overrides, enable ? 0u : overrides);
    using C = gc::RlcCgcgCglsCtrl;
    const uint32_t mask = m(C::kCgcgGfxIdleThreshold) | m(C::kCgcgEn) | m(C::kCglsRepCompansatDelay) | m(C::kCglsEn);
    const uint32_t on = C::kCgcgGfxIdleThreshold.place(kCgcgIdleThreshold) | C::kCgcgEn.place(cgcg) |
                        C::kCglsRepCompansatDelay.place(kCglsRepCompensationDelay) | C::kCglsEn.place(cgls);
    // Disabling clears the enables and keeps the threshold and delay.
    write_changed(g, g.at<C>(), enable ? mask : (m(C::kCgcgEn) | m(C::kCglsEn)), enable ? on : 0u);
    if (cgcg3d | cgls3d) {
      using D = gc::RlcCgcgCglsCtrl3d;
      const uint32_t on3d = D::kCgcgGfxIdleThreshold.place(kCgcgIdleThreshold) | D::kCgcgEn.place(cgcg3d) |
                            D::kCglsRepCompansatDelay.place(kCglsRepCompensationDelay) | D::kCglsEn.place(cgls3d);
      write_changed(g, g.at<D>(), enable ? mask : (m(D::kCgcgEn) | m(D::kCglsEn)), enable ? on3d : 0u);
      applied |= (cgcg3d ? kCgGfx3dCgcg : 0u) | (cgls3d ? kCgGfx3dCgls : 0u);
    }
    if (enable) {
      using P = gc::CpRbWptrPollCntl;
      write_changed(g, g.at<P>(), m(P::kPollFrequency) | m(P::kIdlePollCount),
                    P::kPollFrequency.place(kWptrPollFrequency) | P::kIdlePollCount.place(kWptrIdlePollCount));
    }
    write_changed(g, g.at<gc::CpIntCntlRing0>(), kGuiIdleBits, enable ? kGuiIdleBits : 0u);
    const reg::Reg sdma_cgcg[2] = {g.at<gc::Sdma0RlcCgcgCtrl>(), g.at<gc::Sdma1RlcCgcgCtrl>()};
    for (uint32_t i = 0; i < sdma_instances; ++i) {
      write_changed(g, sdma_cgcg[i], m(gc::Sdma0RlcCgcgCtrl::kCgcgIntEnable), enable ? m(gc::Sdma0RlcCgcgCtrl::kCgcgIntEnable) : 0u);
    }
    applied |= (cgcg ? kCgGfxCgcg : 0u) | (cgls ? kCgGfxCgls : 0u);
  }
  // 2. Medium grain.
  if (flags & kCgGfxMgcg) {
    const uint32_t bits = m(O::kGrbmCgttSclkOverride) | m(O::kRlcCgttSclkOverride) | m(O::kGfxipMgcgOverride);
    write_changed(g, override_reg, bits, enable ? 0u : bits);
    applied |= kCgGfxMgcg;
  }
  // 3. Repeater fine grain, SRAM fine grain.
  if (flags & kCgGfxRfgcg) {
    write_changed(g, override_reg, m(O::kGfxipRepeaterFgcgOverride), enable ? 0u : m(O::kGfxipRepeaterFgcgOverride));
    applied |= kCgGfxRfgcg;
  }
  if (flags & kCgGfxFgcg) {
    write_changed(g, override_reg, m(O::kGfxipFgcgOverride), enable ? 0u : m(O::kGfxipFgcgOverride));
    applied |= kCgGfxFgcg;
  }
  // 4. The performance-counter clock: RLC_PERFMON_CLK_CNTL is not indexed in the companion, so it is not touched (Open gaps).
  if (report != nullptr) {
    report->applied = applied;
    report->perf_clock_skipped = (flags & kCgGfxPerf) != 0;
  }
  return PowerStatus::kOk;   // 5. Safe mode is left by the scope.
}

PowerStatus set_gfx_power_gating(AmdNavi3xGc& g, driver::ITimeSource& time, const ChipInfo& chip, bool enable) {
  if ((chip.pg_flags & kPgGfx) == 0) return PowerStatus::kNotApplicable;
  RlcSafeMode safe(g, time);
  if (!safe.entered()) [[unlikely]] return PowerStatus::kSafeMode;
  if (enable && chip.apu) g.write<gc::RlcPgDelay3>(kRlcPgDelay3Apu);
  g.set_field<gc::RlcPgCntl>(gc::RlcPgCntl::kGfxPowerGatingEnable, enable ? 1u : 0u);
  return PowerStatus::kOk;
}

bool cp_index_mutex_acquire(AmdNavi3xGc& g, driver::ITimeSource& time) {
  const reg::Reg r = g.at<gc::CpGfxIndexMutex>();
  return driver::IRegisterSpace::poll(time, kUsecTimeoutUs, kPollStepUs, [&] {
    g.write(r, kCpMutexLocked);
    return g.read(r) == kCpMutexLocked;
  });
}

bool cp_index_mutex_release(AmdNavi3xGc& g, driver::ITimeSource& time) {
  const reg::Reg r = g.at<gc::CpGfxIndexMutex>();
  return driver::IRegisterSpace::poll(time, kUsecTimeoutUs, kPollStepUs, [&] {
    g.write(r, kCpMutexRelease);
    return g.read(r) != kCpMutexLocked;
  });
}

PowerStatus reset_gfx_queue(AmdNavi3xGc& g, driver::ITimeSource& time, uint32_t pipe, uint32_t queue, bool user_queue) {
  if (pipe > 1 || queue > 7) [[unlikely]] return PowerStatus::kBadConfig;
  RlcSafeMode safe(g, time);
  if (!safe.entered()) [[unlikely]] return PowerStatus::kSafeMode;
  if (!cp_index_mutex_acquire(g, time)) [[unlikely]] return PowerStatus::kMutex;
  g.select_queue(0, pipe, queue, 0);
  const uint32_t vmid = user_queue ? gc::CpGfxHqdVmid::kVmid.take(g.read<gc::CpGfxHqdVmid>()) : 0u;
  g.write<gc::GrbmGfxIndex>(kSeBroadcastWrites);
  using V = gc::CpVmidReset;
  const driver::RegisterField queues = pipe == 0 ? V::kPipe0Queues : V::kPipe1Queues;
  g.write<V>(V::kResetRequest.place(1u << vmid) | queues.place(1u << queue));
  const bool idle = poll_zero(g, time, g.at<gc::CpGfxHqdActive>(), m(gc::CpGfxHqdActive::kActive));
  const bool released = cp_index_mutex_release(g, time);
  g.select_none();
  g.select_broadcast();
  if (!idle) [[unlikely]] return PowerStatus::kTimeout;
  if (!released) [[unlikely]] return PowerStatus::kMutex;
  return PowerStatus::kOk;
}

PowerStatus reset_compute_queue(AmdNavi3xGc& g, driver::ITimeSource& time, const ChipInfo& chip, uint32_t pipe, uint32_t queue) {
  if (pipe >= chip.compute_pipes || queue >= chip.compute_queues_per_pipe) [[unlikely]] return PowerStatus::kBadConfig;
  g.select_queue(1, pipe, queue, 0);
  g.write<gc::CpHqdDequeueRequest>(kDequeueReset);
  g.write<gc::SpiComputeQueueReset>(m(gc::SpiComputeQueueReset::kReset));
  const bool idle = poll_zero(g, time, g.at<gc::CpHqdActive>(), m(gc::CpHqdActive::kActive));
  g.select_none();
  return idle ? PowerStatus::kOk : PowerStatus::kTimeout;
}

PowerStatus reset_gfx_pipe(AmdNavi3xGc& g, driver::ITimeSource& time, uint32_t pipe, uint32_t queue) {
  if (pipe > 1 || queue > 7) [[unlikely]] return PowerStatus::kBadConfig;
  using C = gc::CpMeCntl;
  const uint32_t bits = pipe == 0 ? m(C::kPfpPipe0Reset) | m(C::kMePipe0Reset) : m(C::kPfpPipe1Reset) | m(C::kMePipe1Reset);
  (void)g.update<C>(bits, bits);
  (void)g.update<C>(bits, 0);
  const bool vmid_clear = poll_zero(g, time, g.at<gc::CpVmidReset>(), 1u << (16 + 8 * pipe + queue));
  g.select_queue(0, pipe, queue, 0);
  const bool idle = poll_zero(g, time, g.at<gc::CpGfxHqdActive>(), m(gc::CpGfxHqdActive::kActive));
  g.select_none();
  return vmid_clear && idle ? PowerStatus::kOk : PowerStatus::kTimeout;
}

PowerStatus reset_compute_pipe(AmdNavi3xGc& g, const ChipInfo& chip, uint32_t pipe, bool rs64) {
  if (pipe >= chip.compute_pipes || pipe > 3) [[unlikely]] return PowerStatus::kBadConfig;
  if (rs64) {
    using R = gc::CpMecRs64Cntl;
    const uint32_t bit = m(R::kMecPipe0Reset) << pipe;
    (void)g.update<R>(bit, bit);
    for (uint32_t q = 0; q < chip.compute_queues_per_pipe; ++q) {
      g.select_queue(1, pipe, q, 0);
      g.write<gc::CpHqdActive>(0);
      g.write<gc::CpHqdDequeueRequest>(0);
    }
    g.select_none();
    (void)g.update<R>(bit, 0);
    return PowerStatus::kOk;
  }
  using F = gc::CpMecCntl;
  const uint32_t bit = m(F::kMecMe1Pipe0Reset) << pipe;
  (void)g.update<F>(bit, bit);
  (void)g.update<F>(bit, 0);
  return PowerStatus::kOk;
}

PowerStatus gfx_soft_reset(AmdNavi3xGc& g, driver::ITimeSource& time, const ChipInfo& chip, uint32_t gfx_pipes) {
  if (gfx_pipes < 1 || gfx_pipes > chip.gfx_pipes) [[unlikely]] return PowerStatus::kBadConfig;
  // 1. Safe mode; the busy / idle interrupts of CP_INT_CNTL off (their state is restored in step 9).
  RlcSafeMode safe(g, time);
  if (!safe.entered()) [[unlikely]] return PowerStatus::kSafeMode;
  const uint32_t idle_irqs = g.update<gc::CpIntCntl>(kSoftResetIdleBits, 0) & kSoftResetIdleBits;
  bool ok = true;
  // 2. Dequeue every queue.
  for (uint32_t p = 0; p < chip.compute_pipes; ++p) {
    for (uint32_t q = 0; q < chip.compute_queues_per_pipe; ++q) {
      g.select_queue(1, p, q, 0);
      g.write<gc::CpHqdDequeueRequest>(kDequeueReset);
      g.write<gc::SpiComputeQueueReset>(m(gc::SpiComputeQueueReset::kReset));
    }
  }
  for (uint32_t p = 0; p < gfx_pipes; ++p) {
    for (uint32_t q = 0; q < chip.gfx_queues_per_pipe; ++q) {
      g.select_queue(0, p, q, 0);
      g.write<gc::CpGfxHqdDequeueRequest>(m(gc::CpGfxHqdDequeueRequest::kDequeueReq));
    }
  }
  g.select_none();
  // 3 to 5. Every VMID but 0 reset under the CP index mutex.
  const bool locked = cp_index_mutex_acquire(g, time);
  if (locked) {
    g.write<gc::CpVmidReset>(kAllVmidsButZero);
    for (uint32_t i = 0; i < 3; ++i) (void)g.read<gc::CpVmidReset>();
    ok &= cp_index_mutex_release(g, time);
  }
  // 6. Every HQD inactive.
  for (uint32_t p = 0; p < chip.compute_pipes; ++p) {
    for (uint32_t q = 0; q < chip.compute_queues_per_pipe; ++q) {
      g.select_queue(1, p, q, 0);
      ok &= poll_zero(g, time, g.at<gc::CpHqdActive>(), m(gc::CpHqdActive::kActive));
    }
  }
  for (uint32_t p = 0; p < gfx_pipes; ++p) {
    for (uint32_t q = 0; q < chip.gfx_queues_per_pipe; ++q) {
      g.select_queue(0, p, q, 0);
      ok &= poll_zero(g, time, g.at<gc::CpGfxHqdActive>(), m(gc::CpGfxHqdActive::kActive));
    }
  }
  g.select_none();
  // 7. The soft reset pulse (no delay between the writes, as the reference driver).
  (void)g.update<gc::GrbmSoftReset>(kSoftResetBits, kSoftResetBits);
  (void)g.update<gc::GrbmSoftReset>(kSoftResetBits, 0);
  // 8. HQD registers reset; every CP firmware halted.
  g.set_field<gc::CpSoftResetCntl>(gc::CpSoftResetCntl::kCmpHqdRegReset, 1);
  g.write<gc::CpMeCntl>(0);
  g.write<gc::CpMecRs64Cntl>(0);
  // 9. The VMID reset finished; interrupts back; safe mode is left by the scope.
  ok &= poll_zero(g, time, g.at<gc::CpVmidReset>(), ~0u);
  (void)g.update<gc::CpIntCntl>(kSoftResetIdleBits, idle_irqs);
  if (!locked) [[unlikely]] return PowerStatus::kMutex;
  return ok ? PowerStatus::kOk : PowerStatus::kTimeout;
}

bool gfx_idle(AmdNavi3xGc& g) { return (g.read<gc::GrbmStatus>() & m(gc::GrbmStatus::kGuiActive)) == 0; }

// --- 15.1 HDP, ATHUB and MMHUB clock gating ---------------------------------------------------------------------------------------------
namespace {

// The byte offset of `r` in the block, false for a segment without a base or an offset past 32 bits of dwords.
bool block_byte(const GatingBlock& block, reg::Reg r, uint64_t* out) {
  if (r.segment >= block.bases.size()) [[unlikely]] return false;
  const uint64_t dword = uint64_t{block.bases[r.segment]} + r.index;
  if (dword > 0xFFFFFFFFu) [[unlikely]] return false;
  *out = dword * 4;
  return true;
}

void block_update(const GatingBlock& block, uint64_t byte, uint32_t mask, uint32_t value) {
  const uint32_t old = block.mmio.read32(byte);
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next != old) block.mmio.write32(byte, next);
}

namespace hdp = reg::hdp_6_0_0;
constexpr reg::Reg kHdpClkCntl610{0, 0x00D5};   // HDP_CLK_CNTL on HDP 6.1.0 (15.1); the companion lists the 6.0.0 index only
constexpr uint32_t kHdpPowerBits =
    m(hdp::HdpMemPowerCtrl::kAtomicMemPowerCtrlEn) | m(hdp::HdpMemPowerCtrl::kAtomicMemPowerLsEn) |
    m(hdp::HdpMemPowerCtrl::kAtomicMemPowerDsEn) | m(hdp::HdpMemPowerCtrl::kAtomicMemPowerSdEn) |
    m(hdp::HdpMemPowerCtrl::kRcMemPowerCtrlEn) | m(hdp::HdpMemPowerCtrl::kRcMemPowerLsEn) | m(hdp::HdpMemPowerCtrl::kRcMemPowerDsEn) |
    m(hdp::HdpMemPowerCtrl::kRcMemPowerSdEn);

}  // namespace

PowerStatus set_hdp_clock_gating(const GatingBlock& block, const ChipInfo& chip, bool enable) {
  const uint32_t modes = chip.cg_flags & (kCgHdpLs | kCgHdpDs | kCgHdpSd);
  if (modes == 0) return PowerStatus::kNotApplicable;
  const IpVersion v = block.version;
  if (v.major != 6 || !(v.minor == 0 || v.minor == 1 || v.minor == 4)) [[unlikely]] return PowerStatus::kBadConfig;
  const reg::Reg clk_reg = v.base() == ip_version(6, 1, 0) ? kHdpClkCntl610 : hdp::HdpClkCntl::kRegister;
  uint64_t clk = 0, power = 0;
  if (!block_byte(block, clk_reg, &clk) || !block_byte(block, hdp::HdpMemPowerCtrl::kRegister, &power)) [[unlikely]] {
    return PowerStatus::kBadConfig;
  }
  const uint32_t override_bit = m(hdp::HdpClkCntl::kRcMemClkSoftOverride);
  block_update(block, clk, override_bit, override_bit);
  block_update(block, power, kHdpPowerBits, 0);
  if (enable) {
    using P = hdp::HdpMemPowerCtrl;
    uint32_t mode = 0;
    if (modes & kCgHdpSd) {
      mode = m(P::kAtomicMemPowerSdEn) | m(P::kRcMemPowerSdEn);
    } else if (modes & kCgHdpLs) {
      mode = m(P::kAtomicMemPowerLsEn) | m(P::kRcMemPowerLsEn);
    } else {
      mode = m(P::kAtomicMemPowerDsEn) | m(P::kRcMemPowerDsEn);
    }
    block_update(block, power, kHdpPowerBits, mode | m(P::kAtomicMemPowerCtrlEn) | m(P::kRcMemPowerCtrlEn));
  }
  block_update(block, clk, override_bit, 0);
  return PowerStatus::kOk;
}

PowerStatus set_athub_clock_gating(const GatingBlock& block, const ChipInfo& chip, bool enable) {
  const bool mgcg = (chip.cg_flags & kCgAthubMgcg) != 0, ls = (chip.cg_flags & kCgAthubLs) != 0;
  if (!mgcg && !ls) return PowerStatus::kNotApplicable;
  using A = reg::athub_3_0_0::AthubMiscCntl;
  const uint32_t base = block.version.base();
  reg::Reg r = A::kRegister;
  if (base == ip_version(3, 0, 1)) {
    r = reg::Reg{0, 0x00D7};   // 15.1: ATHUB 3.0.1
  } else if (base == ip_version(3, 3, 0) || base == ip_version(3, 4, 2)) {
    r = reg::Reg{0, 0x00D8};   // 15.1: ATHUB 3.3.0 and 3.4.2
  } else if (block.version.major != 3 || block.version.minor != 0) [[unlikely]] {
    return PowerStatus::kBadConfig;
  }
  uint64_t byte = 0;
  if (!block_byte(block, r, &byte)) [[unlikely]] return PowerStatus::kBadConfig;
  const uint32_t mask = (mgcg ? m(A::kCgEnable) : 0u) | (ls ? m(A::kCgMemLsEnable) : 0u);
  block_update(block, byte, mask, enable ? mask : 0u);
  return PowerStatus::kOk;
}

PowerStatus set_mmhub_clock_gating(const GatingBlock& block, const ChipInfo& chip, bool enable) {
  const bool mgcg = (chip.cg_flags & kCgMcMgcg) != 0, ls = (chip.cg_flags & kCgMcLs) != 0;
  if (!mgcg && !ls) return PowerStatus::kNotApplicable;
  const IpVersion v = block.version;
  reg::Reg r{};
  if (v.base() == ip_version(3, 0, 0)) {
    r = reg::mmhub_3_0_0::MmAtcL2MiscCg::kRegister;
  } else if (v.base() == ip_version(3, 0, 1)) {
    r = reg::mmhub_3_0_1::MmAtcL2MiscCg::kRegister;
  } else if (v.major == 3 && v.minor == 3) {
    r = reg::mmhub_3_3_0::MmAtcL2MiscCg::kRegister;
  } else [[unlikely]] {
    return PowerStatus::kBadConfig;   // 3.0.2 and 3.4.x: no index in the companion (Open gaps)
  }
  // ENABLE [18] and MEM_LS_ENABLE [19] sit at the same place in every MMHUB 3 header.
  static_assert(reg::mmhub_3_0_0::MmAtcL2MiscCg::kEnable.shift == reg::mmhub_3_3_0::MmAtcL2MiscCg::kEnable.shift &&
                reg::mmhub_3_0_1::MmAtcL2MiscCg::kMemLsEnable.shift == reg::mmhub_3_3_0::MmAtcL2MiscCg::kMemLsEnable.shift);
  using C = reg::mmhub_3_0_0::MmAtcL2MiscCg;
  uint64_t byte = 0;
  if (!block_byte(block, r, &byte)) [[unlikely]] return PowerStatus::kBadConfig;
  const uint32_t mask = (mgcg ? m(C::kEnable) : 0u) | (ls ? m(C::kMemLsEnable) : 0u);
  block_update(block, byte, mask, enable ? mask : 0u);
  return PowerStatus::kOk;
}

}  // namespace hardware::amd_navi3x
