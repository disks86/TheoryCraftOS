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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxPower.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::gc;

namespace {

uint32_t gc_ip(Chip chip) { return chip_info(chip).ip.gc; }

// The MGCG override bits of 15.2 that MGCG enable clears and disable sets (CPF not on GC 9.2.1).
uint32_t mgcg_overrides(Chip chip) {
  uint32_t bits = kRlcCgttMgcgOverride_GrbmCgttSclkOverride.mask() | kRlcCgttMgcgOverride_GfxipMgcgOverride.mask() |
                  kRlcCgttMgcgOverride_GfxipMglsOverride.mask();
  if (gc_ip(chip) != ip_version(9, 2, 1)) bits |= kRlcCgttMgcgOverride_CpfCgttSclkOverride.mask();
  return bits;
}

// The run-time power-gating sequence of 15.3 applies to these GC versions.
bool runtime_pg_gc(uint32_t gc) { return gc == ip_version(9, 1, 0) || gc == ip_version(9, 2, 2) || gc == ip_version(9, 3, 0); }

constexpr uint32_t kGfxPgFeatures = kPgGfx;                                  // the features 15.3 initialisation runs for
constexpr uint32_t kJumpTableFeatures = kPgGfx | kPgCp | kPgRlcSmuHandshake;  // 7.7 step 6

}  // namespace

Optional<LbpwValues> lbpw_values(Chip chip) {
  const uint32_t gc = gc_ip(chip);
  if (gc == ip_version(9, 1, 0) || gc == ip_version(9, 2, 2)) return LbpwValues{0x0000007F, 0x0333A5A7, 0x00000077, 0x02FA4030, 0x500};
  if (gc == ip_version(9, 4, 0)) return LbpwValues{0x0000007F, 0x033388F8, 0x00000077, 0x02FA2710, 0x800};
  return {};
}

uint32_t lb_always_active_count(Chip chip) { return chip_info(chip).apu ? 4u : (chip == Chip::kVega12 ? 8u : 12u); }

uint32_t first_cus(uint32_t mask, uint32_t count) {
  uint32_t kept = 0;
  for (uint32_t taken = 0; taken < count && mask != 0; ++taken) {
    const uint32_t lowest = mask & (0u - mask);
    kept |= lowest;
    mask &= mask - 1;
  }
  return kept;
}

void AmdGfx9GfxPower::write_if_changed(reg::Reg r, uint32_t value) {
  if (gc_.read(r) != value) gc_.write(r, value);
}

void AmdGfx9GfxPower::update_if_changed(reg::Reg r, uint32_t mask, uint32_t value) {
  const uint32_t old = gc_.read(r);
  const uint32_t updated = (old & ~mask) | (value & mask);
  if (updated != old) gc_.write(r, updated);
}

void AmdGfx9GfxPower::poll_cntl_for_cgcg() {
  update_if_changed(kCpRbWptrPollCntl, kCpRbWptrPollCntl_PollFrequency.mask() | kCpRbWptrPollCntl_IdlePollCount.mask(),
                    kCpRbWptrPollCntl_PollFrequency.place(kCgPollFrequency) | kCpRbWptrPollCntl_IdlePollCount.place(kCgIdlePollCount));
}

void AmdGfx9GfxPower::medium_grain(bool enable) {
  const uint32_t flags = clock_gating_flags(gc_.chip());
  if ((flags & kCgGfxMgcg) == 0) return;
  const uint32_t overrides = mgcg_overrides(gc_.chip());
  const uint32_t rlc_override = kRlcCgttMgcgOverride_RlcCgttSclkOverride.mask();
  if (enable) {
    update_if_changed(kRlcCgttMgcgOverride, overrides | rlc_override, rlc_override);
    if ((flags & kCgGfxMgls) != 0) {
      if ((flags & kCgGfxRlcLs) != 0) update_if_changed(kRlcMemSlpCntl, kRlcMemSlpCntl_RlcMemLsEn.mask(), kRlcMemSlpCntl_RlcMemLsEn.mask());
      if ((flags & kCgGfxCpLs) != 0) update_if_changed(kCpMemSlpCntl, kCpMemSlpCntl_CpMemLsEn.mask(), kCpMemSlpCntl_CpMemLsEn.mask());
    }
    return;
  }
  update_if_changed(kRlcCgttMgcgOverride, overrides | rlc_override, overrides | rlc_override);
  update_if_changed(kRlcMemSlpCntl, kRlcMemSlpCntl_RlcMemLsEn.mask(), 0);
  update_if_changed(kCpMemSlpCntl, kCpMemSlpCntl_CpMemLsEn.mask(), 0);
}

void AmdGfx9GfxPower::coarse_grain_3d(bool enable) {
  const uint32_t flags = clock_gating_flags(gc_.chip());
  const bool cgcg = (flags & kCgGfx3dCgcg) != 0, cgls = (flags & kCgGfx3dCgls) != 0;
  if (!chip_info(gc_.chip()).graphics || (!cgcg && !cgls)) return;   // only with a graphics ring
  const uint32_t enables = kRlcCgcgCglsCtrl3d_CgcgEn.mask() | kRlcCgcgCglsCtrl3d_CglsEn.mask();
  if (!enable) {
    update_if_changed(kRlcCgcgCglsCtrl3d, enables, 0);
    return;
  }
  update_if_changed(kRlcCgttMgcgOverride, kRlcCgttMgcgOverride_GfxipGfx3dCgOverride.mask(), 0);
  uint32_t value = 0;
  if (cgcg) value |= kRlcCgcgCglsCtrl3d_CgcgGfxIdleThreshold.place(kCgcgIdleThreshold) | kRlcCgcgCglsCtrl3d_CgcgEn.place(1);
  if (cgls) value |= kRlcCgcgCglsCtrl3d_CglsRepCompansatDelay.place(kCglsRepCompensationDelay) | kRlcCgcgCglsCtrl3d_CglsEn.place(1);
  write_if_changed(kRlcCgcgCglsCtrl3d, value);
  poll_cntl_for_cgcg();
}

void AmdGfx9GfxPower::coarse_grain(bool enable) {
  const uint32_t flags = clock_gating_flags(gc_.chip());
  if ((flags & kCgGfxCgcg) == 0) return;
  const bool cgls = (flags & kCgGfxCgls) != 0;
  const uint32_t enables = kRlcCgcgCglsCtrl_CgcgEn.mask() | kRlcCgcgCglsCtrl_CglsEn.mask();
  if (!enable) {
    update_if_changed(kRlcCgcgCglsCtrl, enables, 0);
    return;
  }
  update_if_changed(kRlcCgttMgcgOverride, kRlcCgttMgcgOverride_GfxipCgcgOverride.mask() | kRlcCgttMgcgOverride_GfxipCglsOverride.mask(),
                    kRlcCgttMgcgOverride_GfxipCglsOverride.place(cgls ? 0 : 1));
  const uint32_t threshold = gc_ip(gc_.chip()) == ip_version(9, 4, 1) ? kCgcgIdleThreshold941 : kCgcgIdleThreshold;
  uint32_t value = kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold.place(threshold) | kRlcCgcgCglsCtrl_CgcgEn.place(1);
  if (cgls) value |= kRlcCgcgCglsCtrl_CglsRepCompansatDelay.place(kCglsRepCompensationDelay) | kRlcCgcgCglsCtrl_CglsEn.place(1);
  write_if_changed(kRlcCgcgCglsCtrl, value);
  poll_cntl_for_cgcg();
}

GcStatus AmdGfx9GfxPower::set_medium_grain(bool enable) {
  if (gc_.virtual_function()) return GcStatus::kOk;
  const GcStatus status = gc_.enter_safe_mode();
  if (status != GcStatus::kOk) [[unlikely]] return status;
  medium_grain(enable);
  gc_.exit_safe_mode();
  return GcStatus::kOk;
}

GcStatus AmdGfx9GfxPower::set_3d_coarse_grain(bool enable) {
  if (gc_.virtual_function()) return GcStatus::kOk;
  const GcStatus status = gc_.enter_safe_mode();
  if (status != GcStatus::kOk) [[unlikely]] return status;
  coarse_grain_3d(enable);
  gc_.exit_safe_mode();
  return GcStatus::kOk;
}

GcStatus AmdGfx9GfxPower::set_coarse_grain(bool enable) {
  if (gc_.virtual_function()) return GcStatus::kOk;
  const GcStatus status = gc_.enter_safe_mode();
  if (status != GcStatus::kOk) [[unlikely]] return status;
  coarse_grain(enable);
  gc_.exit_safe_mode();
  return GcStatus::kOk;
}

GcStatus AmdGfx9GfxPower::set_clock_gating(bool enable) {
  if (gc_.virtual_function()) return GcStatus::kOk;   // 15.2: skipped on a VF
  const GcStatus status = gc_.enter_safe_mode();
  if (status != GcStatus::kOk) [[unlikely]] return status;
  if (enable) {
    medium_grain(true);
    coarse_grain_3d(true);
    coarse_grain(true);
  } else {
    coarse_grain(false);
    coarse_grain_3d(false);
    medium_grain(false);
  }
  gc_.exit_safe_mode();
  return GcStatus::kOk;
}

GcStatus AmdGfx9GfxPower::init_power_gating(uint32_t pg_flags, uint64_t cp_table_address) {
  if (gc_.virtual_function() || (pg_flags & kJumpTableFeatures) == 0) return GcStatus::kOk;   // 7.7 step 1: a VF stops at the CSB
  if ((cp_table_address & 0xFF) != 0 || (cp_table_address >> 40) != 0) [[unlikely]] return GcStatus::kBadArgument;
  uint32_t pwr = 0;
  const bool rlc_cgpg = gc_ip(gc_.chip()) != ip_version(9, 3, 0);
  if ((pg_flags & kGfxPgFeatures) != 0 && rlc_cgpg && !gc_.pwr_word(reg::pwr::kPwrMiscCntlStatus, &pwr)) [[unlikely]] {
    return GcStatus::kBadRegister;
  }
  gc_.write(kRlcJumpTableRestore, static_cast<uint32_t>(cp_table_address >> 8));
  if ((pg_flags & kGfxPgFeatures) == 0) return GcStatus::kOk;
  // 15.3 initialisation, steps 1-6.
  gc_.update(kCpRbWptrPollCntl, kCpRbWptrPollCntl_IdlePollCount.mask(), kCpRbWptrPollCntl_IdlePollCount.place(kPgIdlePollCount));
  gc_.write(kRlcPgDelay, kPgDelayValue);
  gc_.update(kRlcPgDelay2, kRlcPgDelay2_SerdesCmdDelay.mask(), kRlcPgDelay2_SerdesCmdDelay.place(kPgSerdesCmdDelay));
  gc_.update(kRlcPgDelay3, kRlcPgDelay3_CgcgActiveBeforeCgpg.mask(), kRlcPgDelay3_CgcgActiveBeforeCgpg.place(kPgCgcgActiveBeforeCgpg));
  gc_.update(kRlcAutoPgCtrl, kRlcAutoPgCtrl_GrbmRegSaveGfxIdleThreshold.mask(),
             kRlcAutoPgCtrl_GrbmRegSaveGfxIdleThreshold.place(kPgGrbmRegSaveIdleThreshold));
  if (rlc_cgpg) {
    amd_core::AmdCoreMmio& mmio = gc_.mmio();
    using reg::pwr::kPwrMiscCntlStatus_PwrGfxRlcCgpgEn;
    using reg::pwr::kPwrMiscCntlStatus_PwrGfxoffStatus;
    mmio.write(pwr, (mmio.read(pwr) & ~kPwrMiscCntlStatus_PwrGfxRlcCgpgEn.mask()) | kPwrMiscCntlStatus_PwrGfxRlcCgpgEn.place(1));
    mmio.write(pwr, (mmio.read(pwr) & ~kPwrMiscCntlStatus_PwrGfxoffStatus.mask()) | kPwrMiscCntlStatus_PwrGfxoffStatus.place(kPwrGfxoffStatusRlc));
  }
  return GcStatus::kOk;
}

GcStatus AmdGfx9GfxPower::set_power_gating(bool gate, uint32_t pg_flags, IGfxoffControl* gfxoff) {
  if (gc_.virtual_function()) return GcStatus::kOk;
  const uint32_t gc = gc_ip(gc_.chip());
  if (gc == ip_version(9, 2, 1)) {
    // 15.3: GC 9.2.1 only toggles GFXOFF through the SMU.
    if (gfxoff == nullptr) [[unlikely]] return GcStatus::kBadArgument;
    if (gate) {
      gfxoff->allow_gfxoff();
    } else {
      gfxoff->disallow_gfxoff();
    }
    return GcStatus::kOk;
  }
  if (!runtime_pg_gc(gc)) return GcStatus::kOk;   // no run-time graphics power gating on the other GC versions
  if (gfxoff == nullptr) [[unlikely]] return GcStatus::kBadArgument;
  if (!gate) gfxoff->disallow_gfxoff();   // step 1 (synchronous: the control returns with GFXOFF left)
  const uint32_t on = gate ? 1u : 0u;
  if ((pg_flags & kPgRlcSmuHandshake) != 0) {
    gc_.update(kRlcPgCntl, kRlcPgCntl_SmuClkSlowdownOnPuEnable.mask() | kRlcPgCntl_SmuClkSlowdownOnPdEnable.mask(),
               kRlcPgCntl_SmuClkSlowdownOnPuEnable.place(on) | kRlcPgCntl_SmuClkSlowdownOnPdEnable.place(on));
  }
  if ((pg_flags & kPgCp) != 0) gc_.update(kRlcPgCntl, kRlcPgCntl_CpPgDisable.mask(), kRlcPgCntl_CpPgDisable.place(on ^ 1u));
  if ((pg_flags & kPgGfx) != 0) {
    // Step 4. GFX pipeline PG and static / dynamic per-CU PG (step 5) are in no chip's power-gating set (15.2), so they are not
    // written (decision D29).
    const GcStatus result = gc_.enter_safe_mode();
    if (result != GcStatus::kOk) [[unlikely]] {
      if (gate) gfxoff->allow_gfxoff();   // keep the disallow / allow pairs balanced
      return result;
    }
    gc_.update(kRlcPgCntl, kRlcPgCntl_GfxPowerGatingEnable.mask(), kRlcPgCntl_GfxPowerGatingEnable.place(on));
    gc_.exit_safe_mode();
  }
  if (gate) gfxoff->allow_gfxoff();   // step 6
  return GcStatus::kOk;
}

GcStatus AmdGfx9GfxPower::init_lbpw(const GcConfig& config, const CuInfo& cus) {
  const Optional<LbpwValues> values = lbpw_values(gc_.chip());
  if (gc_.virtual_function() || !values) return GcStatus::kOk;
  if (config.shader_engines == 0 || config.sh_per_se == 0 || config.cu_per_sh == 0 || config.cu_per_sh > 16) [[unlikely]] {
    return GcStatus::kBadArgument;
  }
  const LbpwValues& v = values.value();
  gc_.write(kRlcLbThrConfig1, v.thr_config_1);
  gc_.write(kRlcLbThrConfig2, v.thr_config_2);
  gc_.write(kRlcLbThrConfig3, v.thr_config_3);
  gc_.write(kRlcLbThrConfig4, v.thr_config_4);
  gc_.write(kRlcLbCntrInit, 0);
  gc_.write(kRlcLbCntrMax, v.counter_max);
  {
    AmdGfx9Gc::IndexSelection broadcast(gc_, kBroadcast, kBroadcast, kBroadcast);
    gc_.write(kRlcLbInitCuMask, 0xFFFFFFFFu);
  }
  gc_.write(kRlcLbParams, kRlcLbParams_FifoSamples.place(3) | kRlcLbParams_PgIdleSamples.place(0x10) |
                              kRlcLbParams_PgIdleSampleInterval.place(0x33F));
  gc_.update(kRlcGpmGeneral7, 0xFFFF0000u, 0x00C0u << 16);
  gc_.write(kRlcLbCntl, kRlcLbCntl_LbCntSpimActive.place(1) | kRlcLbCntl_CuMaskUsedOffHyst.place(0x09) |
                            kRlcLbCntl_Reserved.place(0x80000));
  // 11.8: the first two active CUs of every SH stay powered; the load balancer's always-active set is SE 0 / SH 0's candidates.
  {
    AmdGfx9Gc::IndexSelection selection(gc_, 0, 0, kBroadcast);
    uint32_t combos = 0;
    for (uint32_t se = 0; se < config.shader_engines; ++se) {
      for (uint32_t sh = 0; sh < config.sh_per_se; ++sh) {
        if (combos >= 16) break;
        ++combos;
        const uint32_t column = sh + se / 4;
        const uint32_t active = column < 4 ? cus.bitmap[se % 4][column] : 0;
        selection.select(se, sh, kBroadcast);
        gc_.write(kRlcPgAlwaysOnCuMask, first_cus(active, kPgAlwaysOnCusPerSh));
      }
    }
  }
  gc_.write(kRlcLbAlwaysActiveCuMask, cus.always_on_lb_mask);
  return GcStatus::kOk;
}

void AmdGfx9GfxPower::enable_lbpw(bool enable) {
  if (gc_.virtual_function()) return;
  gc_.update(kRlcLbCntl, kRlcLbCntl_LoadBalanceEnable.mask(), kRlcLbCntl_LoadBalanceEnable.place(enable ? 1 : 0));
}

}  // namespace hardware::amd_gfx9
