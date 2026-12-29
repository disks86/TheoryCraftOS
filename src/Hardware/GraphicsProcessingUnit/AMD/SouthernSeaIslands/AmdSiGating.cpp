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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlcBuffers.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// Registers at the same offset on both generations (the code uses the GFX6 name for them).
static_assert(g6::kRlcCntl == g7::kRlcCntl && g6::kCpIntCntlRing0 == g7::kCpIntCntlRing0 && g6::kCpMemSlpCntl == g7::kCpMemSlpCntl);
static_assert(g6::kHdpHostPathCntl == g7::kHdpHostPathCntl && g6::kHdpMemPowerLs == g7::kHdpMemPowerLs);
static_assert(g6::kUvdCgcCtrl == g7::kUvdCgcCtrl && g6::kUvdCgcMemCtrl == g7::kUvdCgcMemCtrl);
static_assert(g6::kUvdCgcCtrl_Dcm.mask() == g7::kUvdCgcCtrl_Dcm.mask() && g6::kUvdCgcCtrl_CgDt.mask() == g7::kUvdCgcCtrl_CgDt.mask() &&
              g6::kUvdCgcCtrl_ClkOd.mask() == g7::kUvdCgcCtrl_ClkOd.mask());
static_assert(g6::kVmL2Cg_McLsEnable.mask() == kMcLsEnable && g6::kVmL2Cg_McCgEnable.mask() == kMcCgEnable);
static_assert(kMcGatingRegisters[0] == g6::kMcHubMiscHubCg && kMcGatingRegisters[1] == g6::kMcHubMiscSipCg &&
              kMcGatingRegisters[2] == g6::kMcHubMiscVmCg && kMcGatingRegisters[3] == g6::kMcXpbClkGat &&
              kMcGatingRegisters[4] == g6::kAtcMiscCg && kMcGatingRegisters[5] == g6::kMcCitfMiscWrCg &&
              kMcGatingRegisters[6] == g6::kMcCitfMiscRdCg && kMcGatingRegisters[7] == g6::kMcCitfMiscVmCg && kMcGatingRegisters[8] == g6::kVmL2Cg);
static_assert(kMcGatingRegisters[0] == g7::kMcHubMiscHubCg && kMcGatingRegisters[8] == g7::kVmL2Cg && kMcGatingRegisters[4] == g7::kAtcMiscCg);
static_assert(g6::kDma1RegisterOffset == g7::kSdma1RegisterOffset && g6::kDma0RegisterOffset == 0 && g7::kSdma0RegisterOffset == 0);

constexpr uint32_t kContextInterrupts = g6::kCpIntCntlRing2_CntxBusyIntEnable.mask() | g6::kCpIntCntlRing2_CntxEmptyIntEnable.mask();
constexpr uint32_t kEngineOffsets[2] = {g6::kDma0RegisterOffset, g6::kDma1RegisterOffset};

// RLC_CGTT_MGCG_OVERRIDE: GFX6 enable clears the low six bits; both generations' disable sets bits 0 and 1; GFX7 enable sets bit 0 and
// clears bit 1.
constexpr uint32_t kGfx6MgcgOverrideKeep = 0xFFFFFFC0;
constexpr uint32_t kMgcgOverrideOff = 0x3;
// CGCG / CGLS enables of RLC_CGCG_CGLS_CTRL (bits 0 and 1 on both generations).
constexpr uint32_t kCgcgBits = g6::kRlcCgcgCglsCtrl_CgcgEn.mask() | g6::kRlcCgcgCglsCtrl_CglsEn.mask();
static_assert(kCgcgBits == (g7::kRlcCgcgCglsCtrl_CgcgEn.mask() | g7::kRlcCgcgCglsCtrl_CglsEn.mask()));
// GFX7 SERDES commands composed from the fields of 15.1 (BPM_ADDR 0xFF everywhere).
constexpr uint32_t kGfx7BpmAll = g7::kRlcSerdesWrCtrl_BpmAddr.mask();
constexpr uint32_t kGfx7SerdesMgcgOn = kGfx7BpmAll | g7::kRlcSerdesWrCtrl_MgcgOverride0.mask();
constexpr uint32_t kGfx7SerdesMgcgOff = kGfx7BpmAll | g7::kRlcSerdesWrCtrl_MgcgOverride1.mask();
constexpr uint32_t kGfx7SerdesCgcgOn = kGfx7BpmAll | g7::kRlcSerdesWrCtrl_CgcgOverride0.mask() | g7::kRlcSerdesWrCtrl_CglsEnable.mask();
// GFX7 CGTS_SM_CTRL_REG with MGCG on: SM_MODE 2, SM_MODE_ENABLE, ON_MONITOR_ADD 0x96 with its enable.
constexpr uint32_t kGfx7SmMode = 2;
constexpr uint32_t kGfx7OnMonitorAdd = 0x96;
// GFX6 RLC_STAT after the context interrupts went off: clock and power on, RLC busy and light sleep off.
constexpr uint32_t kGfx6IdleMask = g6::kRlcStat_RlcBusyStatus.mask() | g6::kRlcStat_GfxPowerStatus.mask() |
                                   g6::kRlcStat_GfxClockStatus.mask() | g6::kRlcStat_GfxLsStatus.mask();
constexpr uint32_t kGfx6IdleWanted = g6::kRlcStat_GfxPowerStatus.mask() | g6::kRlcStat_GfxClockStatus.mask();
// GFX7 safe mode (RLC_GPR_REG2 request with the message; RLC_GPM_STAT power and clock status).
constexpr uint32_t kSafeModeAnswer = g7::kRlcGpmStat_GfxPowerStatus.mask() | g7::kRlcGpmStat_GfxClockStatus.mask();
// GFX7 SERDES idle (as AmdSiRlc::stop): the SE masters, GC, TC0 and TC1.
constexpr uint32_t kNonCuBusy = g7::kRlcSerdesNoncuMasterBusy_SeMasterBusyMask | g7::kRlcSerdesNoncuMasterBusy_GcMasterBusy.mask() |
                                g7::kRlcSerdesNoncuMasterBusy_Tc0MasterBusy.mask() | g7::kRlcSerdesNoncuMasterBusy_Tc1MasterBusy.mask();
// UVD dynamic clock mode (radeon si_set_uvd_dcm): CG_DT 1, CLK_OD 4, the software-gating bits 30:11.
constexpr uint32_t kUvdGateDelay = 1;
constexpr uint32_t kUvdOffDelay = 4;
constexpr uint32_t kUvdSoftwareGates = 0x7FFFF800;
constexpr uint32_t kUvdDividerId = 7;
// VCE 2.0 (15.1).
constexpr uint32_t kVceOffDelay = 4;
constexpr uint32_t kVceBInitSet = 0x10, kVceBInitClear = 0x100000;
constexpr uint32_t kVceBSoftwareGate = 0xE70000, kVceBSoftwareUngate = 0xE7;
constexpr uint32_t kVceBDynamicClear = 0x00060006, kVceBDynamicGate = 0xE10000, kVceBDynamicUngate = 0xE1;
constexpr uint32_t kVceUencGate = 0xFF000000, kVceUencUngate = 0x1FE000;
constexpr uint32_t kVceUencRegBits = 0x3FC;
constexpr uint32_t kVceOverrideAll = 7;

// The 15.2 clock-gating table.
constexpr uint32_t kTahiti = kCgGfxMgcg | kCgGfxMgls | kCgGfxCgls | kCgGfxCgts | kCgGfxCpLs | kCgMcMgcg | kCgSdmaMgcg | kCgBifLs |
                             kCgVceMgcg | kCgUvdMgcg | kCgHdpLs | kCgHdpMgcg;
constexpr uint32_t kPitcairn = kTahiti | kCgGfxRlcLs | kCgMcLs;
constexpr uint32_t kCapeVerdeAmdgpu = kTahiti | kCgMcLs | kCgGfxCgtsLs | kCgSdmaLs;
constexpr uint32_t kOland = kPitcairn & ~kCgVceMgcg;
constexpr uint32_t kHainan = kPitcairn & ~(kCgVceMgcg | kCgUvdMgcg);
constexpr uint32_t kHawaii = kCgGfxMgcg | kCgGfxMgls | kCgGfxCgls | kCgGfxCgts | kCgGfxCpLs | kCgMcLs | kCgMcMgcg | kCgSdmaMgcg |
                             kCgSdmaLs | kCgBifLs | kCgVceMgcg | kCgUvdMgcg | kCgHdpLs | kCgHdpMgcg;
constexpr uint32_t kBonaire = kHawaii | kCgGfxCgtsLs;
constexpr uint32_t kGfx7Apu = kBonaire & ~(kCgMcLs | kCgMcMgcg);

}  // namespace

GatingFeatures gating_features(Chip chip, GatingDriver driver) {
  const bool amdgpu = driver == GatingDriver::Amdgpu;
  switch (chip) {
    case Chip::Tahiti: return {kTahiti, 0};
    case Chip::Pitcairn: return {kPitcairn, 0};
    case Chip::CapeVerde: return amdgpu ? GatingFeatures{kCapeVerdeAmdgpu, 0} : GatingFeatures{kPitcairn, kPgSdma};
    case Chip::Oland: return {kOland, 0};
    case Chip::Hainan: return {kHainan, 0};
    case Chip::Bonaire: return {kBonaire, 0};
    case Chip::Hawaii: return {kHawaii, 0};
    case Chip::Kaveri: return {kGfx7Apu, amdgpu ? kPgUvd | kPgVce : 0u};
    case Chip::Kabini:
    case Chip::Mullins: return {kGfx7Apu, amdgpu ? uint32_t{kPgUvd} : 0u};
    case Chip::Count: break;
  }
  return {};
}

AmdSiGating::AmdSiGating(AmdSiRegisterAccess& access, Chip chip, GatingFeatures features)
    : access_(access), info_(chip_info(chip)), features_(features) {}

// --- RLC helpers

void AmdSiGating::set_gui_idle_interrupt(bool enable) {
  (void)access_.update(g6::kCpIntCntlRing0, kContextInterrupts, enable ? kContextInterrupts : 0);
  if (enable || !gfx6()) return;
  // A graphics register read, then the RLC's view of the graphics clock and power (radeon si_enable_gui_idle_interrupt).
  (void)access_.read(g6::kDbDepthInfo);
  if (!access_.wait(g6::kRlcStat, kGfx6IdleMask, kGfx6IdleWanted)) [[unlikely]] ++report_.gui_idle_timeouts;
}

uint32_t AmdSiGating::halt_rlc() {
  const uint32_t old = access_.read(g6::kRlcCntl);
  const uint32_t enable = g6::kRlcCntl_RlcEnable.mask();
  if ((old & enable) == 0) return old;
  access_.write(g6::kRlcCntl, old & ~enable);
  bool idle = true;
  if (gfx6()) {
    idle &= access_.wait(g6::kRlcSerdesMasterBusy0, 0xFFFFFFFFu, 0);
    idle &= access_.wait(g6::kRlcSerdesMasterBusy1, 0xFFFFFFFFu, 0);
  } else {
    idle &= access_.wait(g7::kRlcGpmStat, g7::kRlcGpmStat_RlcGpmBusy.mask(), 0);
    {
      AmdSiRegisterAccess::GrbmSelection selection(access_, 0, 0);
      for (uint32_t se = 0; se < info_.geometry.shader_engines; ++se) {
        for (uint32_t sh = 0; sh < info_.geometry.shs_per_se; ++sh) {
          selection.select(se, sh);
          idle &= access_.wait(g7::kRlcSerdesCuMasterBusy, 0xFFFFFFFFu, 0);
        }
      }
    }
    idle &= access_.wait(g7::kRlcSerdesNoncuMasterBusy, kNonCuBusy, 0);
  }
  if (!idle) [[unlikely]] ++report_.serdes_timeouts;
  return old;
}

void AmdSiGating::restore_rlc(uint32_t rlc_cntl) {
  if (access_.read(g6::kRlcCntl) != rlc_cntl) access_.write(g6::kRlcCntl, rlc_cntl);
}

bool AmdSiGating::enter_safe_mode() {
  if (gfx6() || (access_.read(g7::kRlcCntl) & g7::kRlcCntl_RlcEnable.mask()) == 0) return true;
  access_.write(g7::kRlcGprReg2, g7::kRlcGprReg2_Req | (g7::kRlcGprReg2_MsgEnterRlcSafeMode << g7::kRlcGprReg2_MessageShift));
  bool answered = access_.wait(g7::kRlcGpmStat, kSafeModeAnswer, kSafeModeAnswer);
  answered &= access_.wait(g7::kRlcGprReg2, g7::kRlcGprReg2_Req, 0);
  if (!answered) [[unlikely]] {
    ++report_.safe_mode_timeouts;
    return false;
  }
  return true;
}

void AmdSiGating::exit_safe_mode() {
  if (gfx6() || (access_.read(g7::kRlcCntl) & g7::kRlcCntl_RlcEnable.mask()) == 0) return;
  access_.write(g7::kRlcGprReg2, g7::kRlcGprReg2_Req | (g7::kRlcGprReg2_MsgExitRlcSafeMode << g7::kRlcGprReg2_MessageShift));
}

void AmdSiGating::serdes_command(uint32_t command) {
  const uint32_t old = halt_rlc();
  if (gfx6()) {
    access_.write(g6::kRlcSerdesWrMasterMask0, 0xFFFFFFFFu);
    access_.write(g6::kRlcSerdesWrMasterMask1, 0xFFFFFFFFu);
    access_.write(g6::kRlcSerdesWrCtrl, command);
  } else {
    AmdSiRegisterAccess::GrbmSelection all(access_, AmdSiRegisterAccess::kAll, AmdSiRegisterAccess::kAll);
    access_.write(g7::kRlcSerdesWrCuMasterMask, 0xFFFFFFFFu);
    access_.write(g7::kRlcSerdesWrNoncuMasterMask, 0xFFFFFFFFu);
    access_.write(g7::kRlcSerdesWrCtrl, command);
  }
  restore_rlc(old);
}

// --- graphics

void AmdSiGating::set_mgcg(bool enable) {
  const uint32_t ls = g6::kCpMemSlpCntl_CpMemLsEn.mask();
  if (gfx6()) {
    if (enable && has(kCgGfxMgcg)) {
      access_.write_if_changed(g6::kCgtsSmCtrlReg, kGfx6CgtsDefault);
      if (has(kCgGfxCpLs)) access_.write_if_changed(g6::kCpMemSlpCntl, access_.read(g6::kCpMemSlpCntl) | ls);
      access_.write_if_changed(g6::kRlcCgttMgcgOverride, access_.read(g6::kRlcCgttMgcgOverride) & kGfx6MgcgOverrideKeep);
      serdes_command(kGfx6SerdesMgcgOn);
      return;
    }
    access_.write_if_changed(g6::kRlcCgttMgcgOverride, access_.read(g6::kRlcCgttMgcgOverride) | kMgcgOverrideOff);
    const uint32_t cp = access_.read(g6::kCpMemSlpCntl);
    if (cp & ls) access_.write(g6::kCpMemSlpCntl, cp & ~ls);
    access_.write_if_changed(g6::kCgtsSmCtrlReg,
                             access_.read(g6::kCgtsSmCtrlReg) | g6::kCgtsSmCtrlReg_LsOverride.mask() | g6::kCgtsSmCtrlReg_Override.mask());
    serdes_command(kGfx6SerdesMgcgOff);
    return;
  }
  if (enable && has(kCgGfxMgcg)) {
    if (has(kCgGfxMgls) && has(kCgGfxCpLs)) access_.write_if_changed(g7::kCpMemSlpCntl, access_.read(g7::kCpMemSlpCntl) | ls);
    access_.write_if_changed(g7::kRlcCgttMgcgOverride, (access_.read(g7::kRlcCgttMgcgOverride) | 0x1u) & ~0x2u);
    serdes_command(kGfx7SerdesMgcgOn);
    if (has(kCgGfxCgts)) {
      uint32_t cgts = access_.read(g7::kCgtsSmCtrlReg);
      cgts &= ~(g7::kCgtsSmCtrlReg_SmMode.mask() | g7::kCgtsSmCtrlReg_CgtsOverride.mask() | g7::kCgtsSmCtrlReg_OnMonitorAdd.mask());
      cgts |= g7::kCgtsSmCtrlReg_SmMode.place(kGfx7SmMode) | g7::kCgtsSmCtrlReg_SmModeEnable.mask();
      if (has(kCgGfxMgls) && has(kCgGfxCgtsLs)) cgts &= ~g7::kCgtsSmCtrlReg_CgtsLsOverride.mask();
      cgts |= g7::kCgtsSmCtrlReg_OnMonitorAddEn.mask() | g7::kCgtsSmCtrlReg_OnMonitorAdd.place(kGfx7OnMonitorAdd);
      access_.write_if_changed(g7::kCgtsSmCtrlReg, cgts);
    }
    return;
  }
  access_.write_if_changed(g7::kRlcCgttMgcgOverride, access_.read(g7::kRlcCgttMgcgOverride) | kMgcgOverrideOff);
  const uint32_t rlc_ls = g7::kRlcMemSlpCntl_RlcMemLsEn.mask();
  const uint32_t rlc = access_.read(g7::kRlcMemSlpCntl);
  if (rlc & rlc_ls) access_.write(g7::kRlcMemSlpCntl, rlc & ~rlc_ls);
  const uint32_t cp = access_.read(g7::kCpMemSlpCntl);
  if (cp & ls) access_.write(g7::kCpMemSlpCntl, cp & ~ls);
  access_.write_if_changed(g7::kCgtsSmCtrlReg, access_.read(g7::kCgtsSmCtrlReg) | g7::kCgtsSmCtrlReg_CgtsOverride.mask() |
                                                   g7::kCgtsSmCtrlReg_CgtsLsOverride.mask());
  serdes_command(kGfx7SerdesMgcgOff);
}

void AmdSiGating::set_cgcg(bool enable) {
  const uint32_t reg = gfx6() ? g6::kRlcCgcgCglsCtrl : g7::kRlcCgcgCglsCtrl;
  const uint32_t old = access_.read(reg);
  uint32_t value = old;
  if (enable && has(kCgGfxCgcg)) {
    set_gui_idle_interrupt(true);
    if (gfx6()) {
      access_.write(g6::kRlcGcpmGeneral3, kGfx6GcpmGeneral3);
      const uint32_t rlc = halt_rlc();
      access_.write(g6::kRlcSerdesWrMasterMask0, 0xFFFFFFFFu);
      access_.write(g6::kRlcSerdesWrMasterMask1, 0xFFFFFFFFu);
      access_.write(g6::kRlcSerdesWrCtrl, kGfx6SerdesCgcgOn);
      bool idle = access_.wait(g6::kRlcSerdesMasterBusy0, 0xFFFFFFFFu, 0);
      idle &= access_.wait(g6::kRlcSerdesMasterBusy1, 0xFFFFFFFFu, 0);
      if (!idle) [[unlikely]] ++report_.serdes_timeouts;
      restore_rlc(rlc);
      access_.write(g6::kRlcSerdesWrCtrl, kGfx6SerdesCgcgOnAfter);
    } else {
      serdes_command(kGfx7SerdesCgcgOn);
    }
    value |= kCgcgBits;
  } else {
    set_gui_idle_interrupt(false);
    // Four reads of CB_CGTT_SCLK_CTRL: a delay before the bits go.
    const uint32_t cb = gfx6() ? g6::kCbCgttSclkCtrl : g7::kCbCgttSclkCtrl;
    for (uint32_t i = 0; i < 4; ++i) (void)access_.read(cb);
    value &= ~kCgcgBits;
  }
  if (value != old) access_.write(reg, value);
}

// --- the other blocks

void AmdSiGating::set_mc_ls(bool enable) {
  const bool on = enable && has(kCgMcLs);
  for (const uint32_t reg : kMcGatingRegisters) {
    const uint32_t value = access_.read(reg);
    access_.write_if_changed(reg, on ? value | kMcLsEnable : value & ~kMcLsEnable);
  }
}

void AmdSiGating::set_mc_mgcg(bool enable) {
  const bool on = enable && has(kCgMcMgcg);
  for (const uint32_t reg : kMcGatingRegisters) {
    const uint32_t value = access_.read(reg);
    access_.write_if_changed(reg, on ? value | kMcCgEnable : value & ~kMcCgEnable);
  }
}

void AmdSiGating::set_dma_mgcg(bool enable) {
  const bool on = enable && has(kCgSdmaMgcg);
  for (const uint32_t offset : kEngineOffsets) {
    if (gfx6()) {
      const uint32_t override_bit = g6::kDmaPowerCntl_MemPowerOverride.mask();
      const uint32_t power = access_.read(g6::kDmaPowerCntl + offset);
      access_.write_if_changed(g6::kDmaPowerCntl + offset, on ? power & ~override_bit : power | override_bit);
      // On: written unconditionally; off: only when it differs (si_enable_dma_mgcg).
      if (on) {
        access_.write(g6::kDmaClkCtrl + offset, kDmaClockOn);
      } else {
        access_.write_if_changed(g6::kDmaClkCtrl + offset, kDmaClockOff);
      }
      continue;
    }
    if (on) {
      access_.write(g7::kSdma0ClkCtrl + offset, kDmaClockOn);
    } else {
      access_.write_if_changed(g7::kSdma0ClkCtrl + offset, access_.read(g7::kSdma0ClkCtrl + offset) | kDmaClockOff);
    }
  }
}

void AmdSiGating::set_sdma_ls(bool enable) {
  if (gfx6()) return;
  const bool on = enable && has(kCgSdmaLs);
  for (const uint32_t offset : kEngineOffsets) {
    const uint32_t value = access_.read(g7::kSdma0PowerCntl + offset);
    access_.write_if_changed(g7::kSdma0PowerCntl + offset, on ? value | kSdmaLightSleep : value & ~kSdmaLightSleep);
  }
}

void AmdSiGating::set_bif_ls(bool enable) {
  // GFX6: the PCIE space (0x30 / 0x34); GFX7: the same register in the one PCIE space of that generation. Both drivers set and clear the
  // four light-sleep bits together.
  const uint32_t index = gfx6() ? g6::kPcieCntl2 : g7::kPcieCntl2;
  const uint32_t bits = g6::kPcieCntl2_SlvMemLsEn.mask() | g6::kPcieCntl2_SlvMemAggressiveLsEn.mask() | g6::kPcieCntl2_MstMemLsEn.mask() |
                        g6::kPcieCntl2_ReplayMemLsEn.mask();
  static_assert(g7::kPcieCntl2_SlvMemLsEn.mask() == g6::kPcieCntl2_SlvMemLsEn.mask() &&
                g7::kPcieCntl2_ReplayMemLsEn.mask() == g6::kPcieCntl2_ReplayMemLsEn.mask());
  uint32_t value = 0;
  if (!access_.indirect_read(IndirectSpace::Pcie, index, &value)) [[unlikely]] return;
  const uint32_t wanted = enable && has(kCgBifLs) ? value | bits : value & ~bits;
  if (wanted != value) (void)access_.indirect_write(IndirectSpace::Pcie, index, wanted);
}

void AmdSiGating::set_uvd_mgcg(bool enable) {
  if (!has_uvd(info_)) return;
  const bool on = enable && has(kCgUvdMgcg);
  const uint32_t mem = gfx6() ? kGfx6UvdMemGating : kGfx7UvdMemGating;
  uint32_t value = 0;
  if (!access_.indirect_read(IndirectSpace::UvdContext, g6::kUvdCgcMemCtrl, &value)) [[unlikely]] return;
  // GFX6 ORs the bits in; GFX7 (radeon cik_enable_uvd_mgcg) writes the value plainly. Off clears them on both.
  const uint32_t mem_value = on ? (gfx6() ? value | mem : mem) : value & ~mem;
  (void)access_.indirect_write(IndirectSpace::UvdContext, g6::kUvdCgcMemCtrl, mem_value);
  const uint32_t dcm = g6::kUvdCgcCtrl_Dcm.mask();
  const uint32_t ctrl = access_.read(g6::kUvdCgcCtrl);
  access_.write_if_changed(g6::kUvdCgcCtrl, on ? ctrl | dcm : ctrl & ~dcm);
  // GFX6 only: the clock-gate overrides of the UVD block in the CG part of the SMC space.
  if (gfx6()) {
    const uint32_t local = on ? 0u : 0xFFFFFFFFu;
    access_.smc_write(g6::kSmcCgIndStart + g6::kCgCgttLocal0, local);
    access_.smc_write(g6::kSmcCgIndStart + g6::kCgCgttLocal1, local);
  }
}

void AmdSiGating::set_uvd_dcm(bool software) {
  if (!has_uvd(info_)) return;
  uint32_t ctrl = access_.read(g6::kUvdCgcCtrl);
  ctrl &= ~(g6::kUvdCgcCtrl_ClkOd.mask() | g6::kUvdCgcCtrl_CgDt.mask());
  ctrl |= g6::kUvdCgcCtrl_Dcm.mask() | g6::kUvdCgcCtrl_CgDt.place(kUvdGateDelay) | g6::kUvdCgcCtrl_ClkOd.place(kUvdOffDelay);
  uint32_t ctrl2 = 0;
  if (software) {
    ctrl &= ~kUvdSoftwareGates;
    ctrl2 = g6::kUvdCgcCtrl2_DynOrEn.mask() | g6::kUvdCgcCtrl2_DynRrEn.mask() | g6::kUvdCgcCtrl2_GDivId.place(kUvdDividerId);
  } else {
    ctrl |= kUvdSoftwareGates;
  }
  access_.write(g6::kUvdCgcCtrl, ctrl);
  (void)access_.indirect_write(IndirectSpace::UvdContext, g6::kUvdCgcCtrl2, ctrl2);
}

void AmdSiGating::set_hdp_mgcg(bool enable) {
  const uint32_t bit = g6::kHdpHostPathCntl_ClockGatingDis.mask();
  const uint32_t value = access_.read(g6::kHdpHostPathCntl);
  access_.write_if_changed(g6::kHdpHostPathCntl, enable && has(kCgHdpMgcg) ? value & ~bit : value | bit);
}

void AmdSiGating::set_hdp_ls(bool enable) {
  const uint32_t bit = g6::kHdpMemPowerLs_HdpLsEnable.mask();
  const uint32_t value = access_.read(g6::kHdpMemPowerLs);
  access_.write_if_changed(g6::kHdpMemPowerLs, enable && has(kCgHdpLs) ? value | bit : value & ~bit);
}

// --- VCE 2.0

void AmdSiGating::vce_init_clock_gating() {
  if (!is_gfx7(info_) || !has_vce(info_)) return;
  uint32_t a = access_.read(g7::kVceClockGatingA);
  a &= ~(g7::kVceClockGatingA_CgcClkGateDlyTimer.mask() | g7::kVceClockGatingA_CgcClkGaterOffDlyTimer.mask());
  a |= g7::kVceClockGatingA_CgcClkGaterOffDlyTimer.place(kVceOffDelay) | g7::kVceClockGatingA_CgcUencWaitAwake.mask();
  access_.write(g7::kVceClockGatingA, a);
  uint32_t uenc = access_.read(g7::kVceUencClockGating);
  uenc &= ~(g7::kVceUencClockGating_ClockOnDelay.mask() | g7::kVceUencClockGating_ClockOffDelay.mask());
  uenc |= g7::kVceUencClockGating_ClockOffDelay.place(kVceOffDelay);
  access_.write(g7::kVceUencClockGating, uenc);
  access_.write(g7::kVceClockGatingB, (access_.read(g7::kVceClockGatingB) | kVceBInitSet) & ~kVceBInitClear);
}

void AmdSiGating::vce_set_mgcg(bool enable, bool software) {
  if (!is_gfx7(info_) || !has_vce(info_)) return;
  const bool gate = enable && has(kCgVceMgcg);
  if (!gate) access_.write(g7::kVceCgttClkOverride, kVceOverrideAll);
  if (software) {
    uint32_t b = access_.read(g7::kVceClockGatingB);
    uint32_t uenc = access_.read(g7::kVceUencClockGating);
    if (gate) {
      access_.write(g7::kVceClockGatingB, b | kVceBSoftwareGate);
      access_.write(g7::kVceUencClockGating, uenc | kVceUencGate);
      access_.write(g7::kVceUencRegClockGating, access_.read(g7::kVceUencRegClockGating) & ~kVceUencRegBits);
      access_.write(g7::kVceCgttClkOverride, 0);
    } else {
      b = (b | kVceBSoftwareUngate) & ~kVceBSoftwareGate;
      access_.write(g7::kVceClockGatingB, b);
      uenc = (uenc | kVceUencUngate) & ~kVceUencGate;
      access_.write(g7::kVceUencClockGating, uenc);
      access_.write(g7::kVceUencRegClockGating, access_.read(g7::kVceUencRegClockGating) | kVceUencRegBits);
    }
    return;
  }
  uint32_t b = access_.read(g7::kVceClockGatingB) & ~kVceBDynamicClear;
  b = gate ? b | kVceBDynamicGate : (b | kVceBDynamicUngate) & ~kVceBDynamicGate;
  access_.write(g7::kVceClockGatingB, b);
  access_.write_if_changed(g7::kVceUencClockGating, access_.read(g7::kVceUencClockGating) & ~(kVceUencUngate | kVceUencGate));
  access_.write_if_changed(g7::kVceUencRegClockGating, access_.read(g7::kVceUencRegClockGating) & ~kVceUencRegBits);
  if (gate) access_.write(g7::kVceCgttClkOverride, 0);
}

// --- GFX6 power gating

void AmdSiGating::init_dma_pg() {
  if (!gfx6()) return;
  access_.write(g6::kDmaPgfsmWrite, kDmaPgfsmStart);
  access_.write(g6::kDmaPgfsmConfig, kDmaPgfsmConfig);
  for (uint32_t i = 0; i < kDmaPgfsmZeroWrites; ++i) access_.write(g6::kDmaPgfsmWrite, 0);
}

void AmdSiGating::set_dma_pg(bool enable) {
  if (!gfx6()) return;
  const uint32_t bit = g6::kDmaPg_PgCntlEnable.mask();
  const uint32_t value = access_.read(g6::kDmaPg);
  access_.write_if_changed(g6::kDmaPg, enable && (features_.power & kPgSdma) ? value | bit : value & ~bit);
}

void AmdSiGating::init_gfx_cgpg(uint64_t save_restore_gpu, uint64_t clear_state_gpu) {
  if (!gfx6()) return;
  access_.write(g6::kRlcSaveAndRestoreBase, static_cast<uint32_t>(save_restore_gpu >> 8));
  (void)access_.update(g6::kRlcPgCntl, g6::kRlcPgCntl_GfxPgSrc.mask(), g6::kRlcPgCntl_GfxPgSrc.mask());
  access_.write(g6::kRlcClearStateRestoreBase, static_cast<uint32_t>(clear_state_gpu >> 8));
  uint32_t auto_pg = access_.read(g6::kRlcAutoPgCtrl);
  auto_pg &= ~(g6::kRlcAutoPgCtrl_GrbmRegSgit.mask() | g6::kRlcAutoPgCtrl_PgAfterGrbmRegSt.mask());
  auto_pg |= g6::kRlcAutoPgCtrl_GrbmRegSgit.place(kRlcAutoPgIdleThreshold);
  access_.write(g6::kRlcAutoPgCtrl, auto_pg);
}

void AmdSiGating::set_gfx_cgpg(bool enable) {
  if (!gfx6()) return;
  const uint32_t auto_en = g6::kRlcAutoPgCtrl_AutoPgEn.mask();
  if (enable && (features_.power & kPgGfx)) {
    access_.write(g6::kRlcTtopD, g6::kRlcTtopD_RlcPud.place(kRlcTtopDelay) | g6::kRlcTtopD_RlcPdd.place(kRlcTtopDelay) |
                                     g6::kRlcTtopD_RlcTtpd.place(kRlcTtopDelay) | g6::kRlcTtopD_RlcMsd.place(kRlcTtopDelay));
    access_.write(g6::kRlcPgCntl, access_.read(g6::kRlcPgCntl) | g6::kRlcPgCntl_GfxPgEnable.mask());
    access_.write(g6::kRlcAutoPgCtrl, access_.read(g6::kRlcAutoPgCtrl) | auto_en);
    return;
  }
  access_.write(g6::kRlcAutoPgCtrl, access_.read(g6::kRlcAutoPgCtrl) & ~auto_en);
  (void)access_.read(g6::kDbRenderControl);   // a graphics register read after the change (radeon si_enable_gfx_cgpg)
}

void AmdSiGating::init_always_on_cus(const GfxConfig& config) {
  if (!gfx6()) return;
  access_.write(g6::kRlcPgAoCuMask, rlc_always_on_cu_mask(config, info_));
  (void)access_.update(g6::kRlcMaxPgCu, g6::kRlcMaxPgCu_MaxPuCu.mask(), g6::kRlcMaxPgCu_MaxPuCu.place(config.active_cu_count));
}

// --- the sequences

void AmdSiGating::update(uint32_t blocks, bool enable) {
  if (blocks & kGateGfx) {
    // amdgpu brackets graphics gating with the RLC safe mode on GFX7 (nothing when the RLC is stopped, as during bring-up). The exit is
    // sent after a time-out as well: the request bit is the driver's to release.
    (void)enter_safe_mode();
    set_gui_idle_interrupt(false);
    // Order matters (both drivers): MGCG before CGCG to gate, CGCG before MGCG to ungate.
    if (enable) {
      set_mgcg(true);
      set_cgcg(true);
    } else {
      set_cgcg(false);
      set_mgcg(false);
    }
    set_gui_idle_interrupt(true);
    exit_safe_mode();
  }
  if ((blocks & kGateMc) && !info_.apu) {
    set_mc_mgcg(enable);
    set_mc_ls(enable);
  }
  if (blocks & kGateSdma) {
    set_dma_mgcg(enable);
    set_sdma_ls(enable);
  }
  if (blocks & kGateBif) set_bif_ls(enable);
  if (blocks & kGateUvd) set_uvd_mgcg(enable);
  if (blocks & kGateHdp) {
    set_hdp_mgcg(enable);
    set_hdp_ls(enable);
  }
  if (blocks & kGateVce) vce_set_mgcg(enable, false);
}

void AmdSiGating::init_clock_gating() {
  constexpr uint32_t kOthers = kGateMc | kGateSdma | kGateBif | kGateHdp;
  if (gfx6()) {
    update(kGateGfx | kOthers, true);
    if (has_uvd(info_)) {
      update(kGateUvd, true);
      set_uvd_dcm(false);
    }
  } else {
    update(kGateGfx, true);
    set_uvd_dcm(false);
    update(kOthers | kGateUvd, true);
  }
  report_.clock_gating_on = true;
}

void AmdSiGating::fini_clock_gating() {
  constexpr uint32_t kOthers = kGateMc | kGateSdma | kGateBif | kGateHdp;
  if (gfx6()) {
    update(kGateUvd, false);
    update(kGateGfx | kOthers, false);
  } else {
    update(kOthers | kGateUvd, false);
    update(kGateGfx, false);
  }
  report_.clock_gating_on = false;
}

void AmdSiGating::init_power_gating(const GfxConfig& config, uint64_t save_restore_gpu, uint64_t clear_state_gpu) {
  // GFX7: no chip has an RLC power-gating flag in either driver (15.2); the UVD / VCE flags are SMU messages (power management).
  if (!gfx6() || (features_.power & (kPgSdma | kPgGfx)) == 0) return;
  if (features_.power & kPgSdma) init_dma_pg();
  init_always_on_cus(config);
  // Without graphics gating the two RLC bases are AmdSiRlcBuffers::program()'s, written just before this step.
  if (features_.power & kPgGfx) init_gfx_cgpg(save_restore_gpu, clear_state_gpu);
  set_dma_pg(true);
  set_gfx_cgpg(true);
  report_.power_gating_on = true;
}

void AmdSiGating::fini_power_gating() {
  if (!gfx6() || (features_.power & (kPgSdma | kPgGfx)) == 0) return;
  set_dma_pg(false);
  set_gfx_cgpg(false);
  report_.power_gating_on = false;
}

void AmdSiGating::disable_gating() {
  fini_power_gating();
  fini_clock_gating();
}

}  // namespace hardware::amd_si
