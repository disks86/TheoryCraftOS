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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGating.hpp"

namespace hardware::amd_navi1x {
namespace {

namespace g = reg::gc;

constexpr uint32_t kMgcgOverrides = g::kRlcCgttMgcgOverride_GrbmCgttSclkOverride.mask() | g::kRlcCgttMgcgOverride_RlcCgttSclkOverride.mask() |
                                    g::kRlcCgttMgcgOverride_GfxipMgcgOverride.mask() | g::kRlcCgttMgcgOverride_GfxipMglsOverride.mask() |
                                    g::kRlcCgttMgcgOverride_GfxipFgcgOverride.mask() | g::kRlcCgttMgcgOverride_EnableCgtsLegacy.mask();
constexpr uint32_t kIdleInterrupts = g::kCpIntCntlRing0_CntxBusyIntEnable.mask() | g::kCpIntCntlRing0_CntxEmptyIntEnable.mask() |
                                     g::kCpIntCntlRing0_CmpBusyIntEnable.mask() | g::kCpIntCntlRing0_GfxIdleIntEnable.mask();
constexpr uint32_t kHdpMgcgOverrides = reg::hdp::kHdpClkCntl_IphMemClkSoftOverride.mask() | reg::hdp::kHdpClkCntl_RcMemClkSoftOverride.mask() |
                                       reg::hdp::kHdpClkCntl_DbusClkSoftOverride.mask() | reg::hdp::kHdpClkCntl_DynClkSoftOverride.mask() |
                                       reg::hdp::kHdpClkCntl_XdpRegClkSoftOverride.mask() | reg::hdp::kHdpClkCntl_HdpRegClkSoftOverride.mask();
constexpr uint32_t kHdpMemClkOverrides = reg::hdp::kHdpClkCntl_IphMemClkSoftOverride.mask() | reg::hdp::kHdpClkCntl_RcMemClkSoftOverride.mask();
constexpr uint32_t kHdpPowerBits = 0x000F000Fu;   // IPH and RC: CTRL_EN, LS_EN, DS_EN, SD_EN (bits 0-3 and 16-19)
constexpr uint32_t kHdpLightSleep = reg::hdp::kHdpMemPowerCtrl_IphMemPowerCtrlEn.mask() | reg::hdp::kHdpMemPowerCtrl_IphMemPowerLsEn.mask() |
                                    reg::hdp::kHdpMemPowerCtrl_RcMemPowerCtrlEn.mask() | reg::hdp::kHdpMemPowerCtrl_RcMemPowerLsEn.mask();
constexpr uint32_t kDagbDisables = 0xFCu;   // DAGB0_CNTL_MISC2 DISABLE_WRREQ/WRRET/RDREQ/RDRET/TLBWR/TLBRD_CG (bits 2-7)
constexpr uint32_t kSdmaSoftOverrides = 0xFF000000u;   // SDMA0_CLK_CTRL SOFT_OVERRIDE7..0 (bits 24-31)

uint32_t cgcg_value(bool light_sleep) {
  uint32_t value = g::kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold.place(kCgcgIdleThreshold) | g::kRlcCgcgCglsCtrl_CgcgEn.mask();
  if (light_sleep) value |= g::kRlcCgcgCglsCtrl_CglsRepCompansatDelay.place(kCglsDelay) | g::kRlcCgcgCglsCtrl_CglsEn.mask();
  return value;
}

void medium_grain(AmdNavi1xGc& gc, uint32_t flags, bool enable) {
  if (enable) {
    if ((flags & cg::kGfxMgcg) == 0) return;
    // Step 1.
    gc.write(g::kGrbmGfxIndex, kGfxIndexBroadcast);
    gc.write(g::kCgttWdClkCtrl, kCgttKeepOff);
    gc.write(g::kCgttVgtClkCtrl, kCgttKeepOff);
    gc.write(g::kCgttIaClkCtrl, kCgttKeepOff);
    // Step 2.
    (void)gc.update_if_changed(g::kRlcCgttMgcgOverride, kMgcgOverrides, 0);
    // Step 3.
    if ((flags & cg::kGfxMgls) != 0) {
      if ((flags & cg::kRlcLs) != 0) (void)gc.update_if_changed(g::kRlcMemSlpCntl, g::kRlcMemSlpCntl_RlcMemLsEn.mask(), g::kRlcMemSlpCntl_RlcMemLsEn.mask());
      if ((flags & cg::kCpLs) != 0) (void)gc.update_if_changed(g::kCpMemSlpCntl, g::kCpMemSlpCntl_CpMemLsEn.mask(), g::kCpMemSlpCntl_CpMemLsEn.mask());
    }
    return;
  }
  (void)gc.update_if_changed(g::kRlcCgttMgcgOverride, kMgcgOverrides, kMgcgOverrides);
  (void)gc.update_if_changed(g::kCpMemSlpCntl, g::kCpMemSlpCntl_CpMemLsEn.mask(), 0);
  (void)gc.update_if_changed(g::kRlcMemSlpCntl, g::kRlcMemSlpCntl_RlcMemLsEn.mask(), 0);
}

// Coarse-grain (3D when `three_d`): the override bit, then the control register.
void coarse_grain(AmdNavi1xGc& gc, uint32_t flags, bool enable, bool three_d) {
  const uint32_t ctrl = three_d ? g::kRlcCgcgCglsCtrl3d : g::kRlcCgcgCglsCtrl;
  const uint32_t en_bits = g::kRlcCgcgCglsCtrl_CgcgEn.mask() | g::kRlcCgcgCglsCtrl_CglsEn.mask();
  if (!enable) {
    (void)gc.update_if_changed(ctrl, en_bits, 0);
    return;
  }
  if ((flags & (three_d ? cg::kGfx3dCgcg : cg::kGfxCgcg)) == 0) return;
  const bool ls = (flags & cg::kGfxCgls) != 0;
  uint32_t override_bits = three_d ? g::kRlcCgttMgcgOverride_GfxipGfx3dCgOverride.mask() : g::kRlcCgttMgcgOverride_GfxipCgcgOverride.mask();
  if (ls && !three_d) override_bits |= g::kRlcCgttMgcgOverride_GfxipCglsOverride.mask();
  (void)gc.update_if_changed(g::kRlcCgttMgcgOverride, override_bits, 0);
  (void)gc.update_if_changed(ctrl, 0xFFFFFFFFu, cgcg_value(ls));
  if (!three_d) {
    (void)gc.update_if_changed(g::kCpRbWptrPollCntl, 0xFFFFFFFFu,
                               g::kCpRbWptrPollCntl_PollFrequency.place(kWptrPollFrequency) |
                                   g::kCpRbWptrPollCntl_IdlePollCount.place(kWptrIdlePollCount));
  }
}

void fine_grain(AmdNavi1xGc& gc, uint32_t flags, bool enable) {
  if ((flags & cg::kGfxFgcg) == 0) return;   // no Navi1x chip advertises it (15.4)
  const uint32_t fgcg = g::kRlcCgttMgcgOverride_GfxipFgcgOverride.mask(), sram = g::kRlcClkCntl_RlcSramClkGaterOverride.mask();
  (void)gc.update_if_changed(g::kRlcCgttMgcgOverride, fgcg, enable ? 0 : fgcg);
  (void)gc.update_if_changed(g::kRlcClkCntl, sram, enable ? 0 : sram);
}

void cgts_fixup(AmdNavi1xGc& gc, Chip chip) {
  const CgtsWorkaround w = cgts_workaround(chip);
  const uint32_t ls = g::kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpiLsOverride.mask();
  for (uint32_t i = 0; i < w.tcp_count; ++i) (void)gc.update_if_changed(w.tcp[i], ls, ls);
  for (uint32_t sm : w.sm) {
    (void)gc.update_if_changed(sm, g::kCgtsSa0Quad0SmCtrlReg_SmMode.mask(), g::kCgtsSa0Quad0SmCtrlReg_SmMode.place(2));
  }
}

}  // namespace

CgtsWorkaround cgts_workaround(Chip chip) {
  CgtsWorkaround w{};
  const uint32_t all[24] = {
      g::kCgtsSa0Wgp00Cu0TcpCtrlReg, g::kCgtsSa0Wgp00Cu1TcpCtrlReg, g::kCgtsSa0Wgp01Cu0TcpCtrlReg, g::kCgtsSa0Wgp01Cu1TcpCtrlReg,
      g::kCgtsSa0Wgp02Cu0TcpCtrlReg, g::kCgtsSa0Wgp02Cu1TcpCtrlReg, g::kCgtsSa0Wgp10Cu0TcpCtrlReg, g::kCgtsSa0Wgp10Cu1TcpCtrlReg,
      g::kCgtsSa0Wgp11Cu0TcpCtrlReg, g::kCgtsSa0Wgp11Cu1TcpCtrlReg, g::kCgtsSa1Wgp00Cu0TcpCtrlReg, g::kCgtsSa1Wgp00Cu1TcpCtrlReg,
      g::kCgtsSa1Wgp01Cu0TcpCtrlReg, g::kCgtsSa1Wgp01Cu1TcpCtrlReg, g::kCgtsSa1Wgp02Cu0TcpCtrlReg, g::kCgtsSa1Wgp02Cu1TcpCtrlReg,
      g::kCgtsSa1Wgp10Cu0TcpCtrlReg, g::kCgtsSa1Wgp10Cu1TcpCtrlReg, g::kCgtsSa1Wgp11Cu0TcpCtrlReg, g::kCgtsSa1Wgp11Cu1TcpCtrlReg,
      // WGP 12, left out on Navi 12.
      g::kCgtsSa0Wgp12Cu0TcpCtrlReg, g::kCgtsSa0Wgp12Cu1TcpCtrlReg, g::kCgtsSa1Wgp12Cu0TcpCtrlReg, g::kCgtsSa1Wgp12Cu1TcpCtrlReg,
  };
  w.tcp_count = chip == Chip::kCyanSkillfish ? 0 : chip == Chip::kNavi12 ? 20 : 24;
  for (uint32_t i = 0; i < w.tcp_count; ++i) w.tcp[i] = all[i];
  w.sm[0] = g::kCgtsSa0Quad0SmCtrlReg, w.sm[1] = g::kCgtsSa0Quad1SmCtrlReg, w.sm[2] = g::kCgtsSa1Quad0SmCtrlReg, w.sm[3] = g::kCgtsSa1Quad1SmCtrlReg;
  return w;
}

SafeModeStatus gfx_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable) {
  const uint32_t flags = chip.cg_flags;
  gc.set_gating_enabled(flags != 0);
  return gc.in_safe_mode([&] {
    if (enable) {
      fine_grain(gc, flags, true);
      medium_grain(gc, flags, true);
      coarse_grain(gc, flags, true, true);
      coarse_grain(gc, flags, true, false);
      if (chip.chip != Chip::kCyanSkillfish && (flags & cg::kGfxMgcg) != 0) cgts_fixup(gc, chip.chip);
    } else {
      coarse_grain(gc, flags, false, false);
      coarse_grain(gc, flags, false, true);
      medium_grain(gc, flags, false);
      fine_grain(gc, flags, false);
    }
    // The idle interrupts belong to graphics clock gating: a chip without any graphics gating feature leaves them alone.
    constexpr uint32_t kGfxGating = cg::kGfxMgcg | cg::kGfxCgcg | cg::kGfxCgls | cg::kGfx3dCgcg | cg::kGfxFgcg;
    if ((flags & kGfxGating) != 0) (void)gc.update_if_changed(g::kCpIntCntlRing0, kIdleInterrupts, enable ? kIdleInterrupts : 0);
  });
}

void gfx_power_gating(AmdNavi1xGc& gc, bool allow) {
  constexpr uint32_t kHandshakeDisable = 1u << 23;
  const uint32_t enable = g::kRlcPgCntl_GfxPowerGatingEnable.mask();
  if (allow) {
    (void)gc.update_if_changed(g::kRlcPgCntl, kHandshakeDisable | enable, enable);
  } else {
    (void)gc.update_if_changed(g::kRlcPgCntl, enable, 0);
  }
}

void perfmon_clock(AmdNavi1xGc& gc, bool keep_running) {
  const uint32_t bit = g::kRlcPerfmonClkCntl_PerfmonClockState.mask();
  (void)gc.update_if_changed(g::kRlcPerfmonClkCntl, bit, keep_running ? bit : 0);
}

void sdma_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable) {
  const uint32_t flags = chip.cg_flags;
  // Light sleep is defined for SDMA 5.0.0, 5.0.2 and 5.0.5 (not 5.0.1, Cyan Skillfish).
  const bool ls_version = chip.sdma.major == 5 && chip.sdma.minor == 0 && (chip.sdma.revision == 0 || chip.sdma.revision == 2 || chip.sdma.revision == 5);
  for (uint32_t i = 0; i < kSdmaInstances; ++i) {
    const uint32_t offset = i * kSdmaInstanceStride;
    if ((flags & cg::kSdmaMgcg) != 0) (void)gc.update_if_changed(g::kSdma0ClkCtrl + offset, kSdmaSoftOverrides, enable ? 0 : kSdmaSoftOverrides);
    if ((flags & cg::kSdmaLs) != 0 && ls_version) {
      const uint32_t bit = g::kSdma0PowerCntl_MemPowerOverride.mask();
      (void)gc.update_if_changed(g::kSdma0PowerCntl + offset, bit, enable ? bit : 0);
    }
  }
}

void athub_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable) {
  const bool version = chip.athub.major == 2 && chip.athub.minor == 0 && (chip.athub.revision == 0 || chip.athub.revision == 2);
  if (!version) return;
  uint32_t mask = 0, value = 0;
  if ((chip.cg_flags & cg::kAthubMgcg) != 0) mask |= reg::athub::kAthubMiscCntl_CgEnable.mask();
  if ((chip.cg_flags & cg::kAthubLs) != 0) mask |= reg::athub::kAthubMiscCntl_CgMemLsEnable.mask();
  value = enable ? mask : 0;
  if (mask != 0) (void)gc.update_if_changed(reg::athub::kAthubMiscCntl, mask, value);
}

void mmhub_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable) {
  const bool version = chip.mmhub.major == 2 && chip.mmhub.minor == 0 && (chip.mmhub.revision == 0 || chip.mmhub.revision == 2);
  if (!version || gc.virtual_function()) return;
  if ((chip.cg_flags & cg::kMcMgcg) != 0) {
    const uint32_t en = reg::mmhub::kMmAtcL2MiscCg_Enable.mask();
    (void)gc.update_if_changed(reg::mmhub::kMmAtcL2MiscCg, en, enable ? en : 0);
    (void)gc.update_if_changed(reg::mmhub::kDagb0CntlMisc2, kDagbDisables, enable ? 0 : kDagbDisables);
  }
  if ((chip.cg_flags & cg::kMcLs) != 0) {
    const uint32_t ls = reg::mmhub::kMmAtcL2MiscCg_MemLsEnable.mask();
    (void)gc.update_if_changed(reg::mmhub::kMmAtcL2MiscCg, ls, enable ? ls : 0);
  }
}

void hdp_clock_gating(AmdNavi1xGc& gc, const ChipInfo& chip, bool enable) {
  const uint32_t flags = chip.cg_flags;
  if ((flags & cg::kHdpLs) != 0) {
    // Steps 1 to 4: force the memory clocks on, clear the power modes, set light sleep when gating, release the clocks.
    (void)gc.update(reg::hdp::kHdpClkCntl, kHdpMemClkOverrides, kHdpMemClkOverrides);
    uint32_t power = gc.read(reg::hdp::kHdpMemPowerCtrl) & ~kHdpPowerBits;
    gc.write(reg::hdp::kHdpMemPowerCtrl, power);
    if (enable) {
      power |= kHdpLightSleep;
      gc.write(reg::hdp::kHdpMemPowerCtrl, power);
    }
    (void)gc.update(reg::hdp::kHdpClkCntl, kHdpMemClkOverrides, 0);
  }
  // Step 5.
  if ((flags & cg::kHdpMgcg) != 0) (void)gc.update_if_changed(reg::hdp::kHdpClkCntl, kHdpMgcgOverrides, enable ? 0 : kHdpMgcgOverrides);
}

void hdp_init(AmdNavi1xGc& gc) {
  const uint32_t bit = reg::hdp::kHdpMiscCntl_FlushInvalidateCache.mask();
  (void)gc.update(reg::hdp::kHdpMiscCntl, bit, bit);
}

}  // namespace hardware::amd_navi1x
