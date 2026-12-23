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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"

namespace hardware::amd_polaris {
namespace {

namespace smu7 = amd_fw::ppsmc::smu7_ppsmc;

constexpr uint32_t kMgcgDelayUs = 50;
constexpr uint32_t kCgtsSmMode = 2, kCgtsOnMonitorAdd = 0x96;
constexpr uint32_t kCbCgttSclkReads = 4;

// The SMU 7 clock-gating feature masks (FirmwarePspSmu TablesSmu7 companion; 3D, RLC LS, CP LS and BIF MGCG: status file).
constexpr uint32_t kMaskGfxCgcg = 0x10000, kMaskGfxCgls = 0x20000, kMaskCpfMgcg = 0x40000, kMaskRlcMgcg = 0x80000,
                   kMaskGfxOthersMgcg = 0x100000, kMaskGfx3dCg = 0x200000, kMaskGfx3dLs = 0x400000, kMaskGfxRlcLs = 0x800000,
                   kMaskGfxCpLs = 0x1000000;
constexpr uint32_t kMaskSysBifMgls = 0x1, kMaskSysRom = 0x2, kMaskSysMcMgcg = 0x4, kMaskSysMcMgls = 0x8, kMaskSysSdmaMgcg = 0x10,
                   kMaskSysSdmaMgls = 0x20, kMaskSysDrmMgcg = 0x40, kMaskSysHdpMgcg = 0x80, kMaskSysHdpMgls = 0x100,
                   kMaskSysDrmMgls = 0x200, kMaskSysBifMgcg = 0x400;

constexpr uint64_t kGfxCommon = cg::kGfxMgcg | cg::kGfxMgls | cg::kGfxRlcLs | cg::kGfxCpLs | cg::kGfxCgts | cg::kGfxCgtsLs | cg::kGfxCgls;
constexpr uint64_t kApuSystem = cg::kBifLs | cg::kHdpMgcg | cg::kHdpLs | cg::kSdmaMgcg | cg::kSdmaLs | cg::kUvdMgcg | cg::kVceMgcg;
constexpr uint32_t kApuPg = pg::kGfxSmg | pg::kGfxPipeline | pg::kCp | pg::kUvd | pg::kVce;

// RLC_CGTT_MGCG_OVERRIDE bits of the MGCG sequence.
constexpr uint32_t kMgcgOverrides = reg::kRlcCgttMgcgOverride_Cpf.mask() | reg::kRlcCgttMgcgOverride_Rlc.mask() |
                                    reg::kRlcCgttMgcgOverride_Mgcg.mask();
constexpr uint32_t kGrbmOverride = reg::kRlcCgttMgcgOverride_Grbm.mask();
constexpr uint32_t kCgcgOverride = reg::kRlcCgttMgcgOverride_Cgcg.mask(), kCglsOverride = reg::kRlcCgttMgcgOverride_Cgls.mask();

bool has(const GatingContext& c, uint64_t flag) { return (c.features.cg & flag) != 0; }
bool has_pg(const GatingContext& c, uint32_t flag) { return (c.features.pg & flag) != 0; }

// Read, change the bits of `mask` to `value`, write only when the value changed.
void update_if_changed(AmdPolarisAccess& access, uint32_t index, uint32_t mask, uint32_t value) {
  const uint32_t old = access.read(index), next = (old & ~mask) | (value & mask);
  if (next != old) access.write(index, next);
}

bool serdes_idle(AmdPolarisAccess& access, const GatingContext& c) { return access.serdes_wait_idle(c.shader_engines, c.sh_per_se); }

uint32_t states(bool cg_flag, bool ls_flag, uint32_t cg_bit, uint32_t ls_bit) { return (cg_flag ? cg_bit : 0u) | (ls_flag ? ls_bit : 0u); }

// One word for a block with clock gating `cg_flag` and light sleep `ls_flag`; nothing when the block supports neither.
void add_word(ArrayView<uint32_t> out, uint32_t* count, uint32_t group, uint32_t block, bool cg_flag, bool ls_flag, bool gate) {
  const uint32_t supported = states(cg_flag, ls_flag, kCgSupportCg, kCgSupportLs);
  if (supported == 0 || *count >= out.size()) return;
  const uint32_t requested = gate ? states(cg_flag, ls_flag, kCgStateCg, kCgStateLs) : 0u;
  out[*count] = cg_request_word(group, block, supported, requested);
  ++*count;
}

// The (clock-gating mask, light-sleep mask) of a block; 0 where the block has no such state on the SMC side.
struct BlockMasks {
  uint32_t cg = 0, ls = 0;
};
bool block_masks(uint32_t group, uint32_t block, BlockMasks* out) {
  if (group == kCgGroupGfx) {
    switch (block) {
      case kCgBlockGfxCg: *out = {kMaskGfxCgcg, kMaskGfxCgls}; return true;
      case kCgBlockGfx3d: *out = {kMaskGfx3dCg, kMaskGfx3dLs}; return true;
      case kCgBlockGfxRlc: *out = {0, kMaskGfxRlcLs}; return true;
      case kCgBlockGfxCp: *out = {0, kMaskGfxCpLs}; return true;
      case kCgBlockGfxMg: *out = {kMaskCpfMgcg | kMaskRlcMgcg | kMaskGfxOthersMgcg, 0}; return true;
      default: return false;
    }
  }
  if (group == kCgGroupSys) {
    switch (block) {
      case kCgBlockSysBif: *out = {kMaskSysBifMgcg, kMaskSysBifMgls}; return true;
      case kCgBlockSysMc: *out = {kMaskSysMcMgcg, kMaskSysMcMgls}; return true;
      case kCgBlockSysDrm: *out = {kMaskSysDrmMgcg, kMaskSysDrmMgls}; return true;
      case kCgBlockSysHdp: *out = {kMaskSysHdpMgcg, kMaskSysHdpMgls}; return true;
      case kCgBlockSysSdma: *out = {kMaskSysSdmaMgcg, kMaskSysSdmaMgls}; return true;
      case kCgBlockSysRom: *out = {kMaskSysRom, 0}; return true;
      default: return false;
    }
  }
  return false;
}

}  // namespace

const char* gating_status_name(GatingStatus status) {
  switch (status) {
    case GatingStatus::Done: return "done";
    case GatingStatus::SafeModeTimeout: return "RLC safe mode timed out";
    case GatingStatus::SerdesTimeout: return "SERDES not idle";
    case GatingStatus::SmcFailed: return "SMC message failed";
  }
  return "?";
}

GatingFeatures default_gating_features(Chip chip, uint32_t rev_id, const Variants& variants) {
  GatingFeatures f;
  switch (chip) {
    case Chip::Tonga:
      f.cg = cg::kGfxMgcg | cg::kGfxCgcg | cg::kGfxCgls | cg::kSdmaMgcg | cg::kSdmaLs | cg::kBifLs | cg::kHdpMgcg | cg::kHdpLs |
             cg::kRomMgcg | cg::kMcMgcg | cg::kMcLs | cg::kDrmLs | cg::kUvdMgcg;
      break;
    case Chip::Fiji:
      f.cg = kGfxCommon | cg::kGfxCgcg | cg::kSdmaMgcg | cg::kSdmaLs | cg::kBifLs | cg::kHdpMgcg | cg::kHdpLs | cg::kRomMgcg |
             cg::kMcMgcg | cg::kMcLs | cg::kUvdMgcg;
      break;
    case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12:
      f.cg = cg::kGfxMgcg | cg::kGfxRlcLs | cg::kGfxCpLs | cg::kGfxCgcg | cg::kGfxCgls | cg::kGfx3dCgcg | cg::kGfx3dCgls | cg::kSdmaMgcg |
             cg::kSdmaLs | cg::kBifMgcg | cg::kBifLs | cg::kHdpMgcg | cg::kHdpLs | cg::kRomMgcg | cg::kMcMgcg | cg::kMcLs | cg::kDrmLs |
             cg::kUvdMgcg | cg::kVceMgcg;
      break;
    case Chip::Carrizo:
      f.cg = kGfxCommon | cg::kGfxCgcg | kApuSystem;
      if (rev_id != 0 || variants.bristol_ridge) f.pg = kApuPg;
      break;
    case Chip::Stoney:
      f.cg = kGfxCommon | kApuSystem;
      f.pg = pg::kGfxPg | kApuPg;
      break;
    default: break;   // Topaz, VegaM: none
  }
  return f;
}

// ------------------------------------------------------------------------------------------------------------------- 15.2

PowerGatingForm power_gating_form(Chip chip) {
  switch (chip) {
    case Chip::Carrizo: case Chip::Stoney: return PowerGatingForm::Apu;
    case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM: return PowerGatingForm::Polaris;
    default: return PowerGatingForm::None;
  }
}

bool power_gating_needs_safe_mode(const GatingFeatures& features) {
  return (features.pg & (pg::kGfxSmg | pg::kRlcSmuHs | pg::kCp | pg::kGfxDmg)) != 0;
}

GatingStatus set_gfx_power_gating(AmdPolarisAccess& access, const GatingContext& c, bool gate, uint32_t active_cus) {
  const PowerGatingForm form = power_gating_form(access.info().chip);
  if (c.virtual_function || form == PowerGatingForm::None) return GatingStatus::Done;
  GatingStatus status = GatingStatus::Done;
  const bool safe = power_gating_needs_safe_mode(c.features);
  if (safe) {
    const SafeModeResult entered = access.enter_safe_mode(true);
    if (entered == SafeModeResult::ClockOrPowerTimeout || entered == SafeModeResult::AckTimeout) [[unlikely]] {
      status = GatingStatus::SafeModeTimeout;
    }
  }
  const auto bit = [&](reg::Field field, bool set) { access.update(reg::kRlcPgCntl, field.mask(), set ? field.mask() : 0u); };
  if (form == PowerGatingForm::Apu) {
    // 1: clock slow-down on power-up and power-down with the RLC-SMU handshake.
    const uint32_t slowdown = reg::kRlcPgCntl_SmuClkSlowdownOnPuEnable.mask() | reg::kRlcPgCntl_SmuClkSlowdownOnPdEnable.mask();
    access.update(reg::kRlcPgCntl, slowdown, has_pg(c, pg::kRlcSmuHs) ? slowdown : 0u);
    // 2: CP gating allowed with the CP feature, whatever `gate` is.
    bit(reg::kRlcPgCntl_CpPgDisable, !has_pg(c, pg::kCp));
    // 3: coarse gating (and the pipeline), or both off with the block woken.
    if (gate && has_pg(c, pg::kGfxPg)) {
      bit(reg::kRlcPgCntl_GfxPowerGatingEnable, true);
      if (has_pg(c, pg::kGfxPipeline)) bit(reg::kRlcPgCntl_GfxPipelinePgEnable, true);
    } else {
      access.update(reg::kRlcPgCntl, reg::kRlcPgCntl_GfxPowerGatingEnable.mask() | reg::kRlcPgCntl_GfxPipelinePgEnable.mask(), 0);
      (void)access.read(reg::kDbRenderControl);
    }
    // 4, 5.
    bit(reg::kRlcPgCntl_StaticPerCuPgEnable, gate && has_pg(c, pg::kGfxSmg));
    bit(reg::kRlcPgCntl_DynPerCuPgEnable, gate && has_pg(c, pg::kGfxDmg));
  } else {
    // 1: the SMU handles static per-CU gating: message first, then the bit.
    const bool smg = gate && has_pg(c, pg::kGfxSmg);
    const amd_fw::SmuStatus sent = smg ? access.smc_message(static_cast<uint16_t>(smu7::PPSMC_MSG_GFX_CU_PG_ENABLE), active_cus, true)
                                       : access.smc_message(static_cast<uint16_t>(smu7::PPSMC_MSG_GFX_CU_PG_DISABLE), 0, false);
    if (sent != amd_fw::SmuStatus::Ok && status == GatingStatus::Done) [[unlikely]] status = GatingStatus::SmcFailed;
    bit(reg::kRlcPgCntl_StaticPerCuPgEnable, smg);
    // 2, 3.
    bit(reg::kRlcPgCntl_DynPerCuPgEnable, gate && has_pg(c, pg::kGfxDmg));
    bit(reg::kRlcPgCntl_QuickPgEnable, gate && has_pg(c, pg::kGfxQuickMg));
  }
  if (safe && !access.exit_safe_mode() && status == GatingStatus::Done) [[unlikely]] status = GatingStatus::SafeModeTimeout;
  return status;
}

// ------------------------------------------------------------------------------------------------------------------- 15.3

ClockGatingForm clock_gating_form(Chip chip) {
  switch (chip) {
    case Chip::Fiji: case Chip::Carrizo: case Chip::Stoney: return ClockGatingForm::Direct;
    case Chip::Tonga: case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: return ClockGatingForm::Smc;
    default: return ClockGatingForm::None;
  }
}

uint32_t gfx_cg_requests(Chip chip, const GatingFeatures& features, bool gate, ArrayView<uint32_t> out) {
  const auto f = [&](uint64_t flag) { return (features.cg & flag) != 0; };
  uint32_t count = 0;
  if (chip == Chip::Tonga) {
    add_word(out, &count, kCgGroupGfx, kCgBlockGfxCg, f(cg::kGfxCgcg), f(cg::kGfxCgls), gate);
    add_word(out, &count, kCgGroupGfx, kCgBlockGfxMg, f(cg::kGfxMgcg), f(cg::kGfxMgls), gate);
  } else if (is_polaris(chip)) {
    add_word(out, &count, kCgGroupGfx, kCgBlockGfxCg, f(cg::kGfxCgcg), f(cg::kGfxCgls), gate);
    add_word(out, &count, kCgGroupGfx, kCgBlockGfx3d, f(cg::kGfx3dCgcg), f(cg::kGfx3dCgls), gate);
    add_word(out, &count, kCgGroupGfx, kCgBlockGfxMg, f(cg::kGfxMgcg), f(cg::kGfxMgls), gate);
    add_word(out, &count, kCgGroupGfx, kCgBlockGfxRlc, false, f(cg::kGfxRlcLs), gate);
    add_word(out, &count, kCgGroupGfx, kCgBlockGfxCp, false, f(cg::kGfxCpLs), gate);
  }
  return count;
}

uint32_t system_cg_requests(Chip chip, const GatingFeatures& features, bool gate, ArrayView<uint32_t> out) {
  if (clock_gating_form(chip) != ClockGatingForm::Smc) return 0;
  const auto f = [&](uint64_t flag) { return (features.cg & flag) != 0; };
  uint32_t count = 0;
  add_word(out, &count, kCgGroupSys, kCgBlockSysMc, f(cg::kMcMgcg), f(cg::kMcLs), gate);
  add_word(out, &count, kCgGroupSys, kCgBlockSysSdma, f(cg::kSdmaMgcg), f(cg::kSdmaLs), gate);
  add_word(out, &count, kCgGroupSys, kCgBlockSysHdp, f(cg::kHdpMgcg), f(cg::kHdpLs), gate);
  add_word(out, &count, kCgGroupSys, kCgBlockSysBif, false, f(cg::kBifLs), gate);
  add_word(out, &count, kCgGroupSys, kCgBlockSysBif, f(cg::kBifMgcg), false, gate);
  add_word(out, &count, kCgGroupSys, kCgBlockSysDrm, false, f(cg::kDrmLs), gate);
  add_word(out, &count, kCgGroupSys, kCgBlockSysRom, f(cg::kRomMgcg), false, gate);
  return count;
}

uint32_t translate_cg_request(uint32_t word, SmcCgMessage out[2]) {
  BlockMasks masks;
  if (!block_masks(word >> 28, (word >> 8) & 0xFF, &masks)) [[unlikely]] return 0;
  const auto message = [](bool on) {
    return static_cast<uint16_t>(on ? smu7::PPSMC_MSG_EnableClockGatingFeature : smu7::PPSMC_MSG_DisableClockGatingFeature);
  };
  uint32_t count = 0;
  if ((word & kCgSupportCg) && masks.cg) out[count++] = {message((word & kCgStateCg) != 0), masks.cg};
  if ((word & kCgSupportLs) && masks.ls) out[count++] = {message((word & kCgStateLs) != 0), masks.ls};
  return count;
}

GatingStatus send_cg_requests(AmdPolarisAccess& access, ArrayView<const uint32_t> words) {
  GatingStatus status = GatingStatus::Done;
  for (const uint32_t word : words) {
    SmcCgMessage messages[2];
    const uint32_t count = translate_cg_request(word, messages);
    for (uint32_t i = 0; i < count; ++i) {
      if (access.smc_message(messages[i].message, messages[i].mask, true) != amd_fw::SmuStatus::Ok) [[unlikely]] {
        status = GatingStatus::SmcFailed;
      }
    }
  }
  return status;
}

bool direct_mgcg(AmdPolarisAccess& access, const GatingContext& c, bool enable) {
  bool idle = true;
  const uint32_t ls = reg::kRlcMemSlpCntl_RlcMemLsEn.mask(), cp_ls = reg::kCpMemSlpCntl_CpMemLsEn.mask();
  const uint32_t cgts_override = reg::kCgtsSmCtrlReg_Override.mask() | reg::kCgtsSmCtrlReg_LsOverride.mask();
  if (enable) {
    // 1.
    if (has(c, cg::kGfxMgls)) {
      if (has(c, cg::kGfxRlcLs)) update_if_changed(access, reg::kRlcMemSlpCntl, ls, ls);
      if (has(c, cg::kGfxCpLs)) update_if_changed(access, reg::kCpMemSlpCntl, cp_ls, cp_ls);
    }
    // 2: the GRBM override only on discrete parts.
    update_if_changed(access, reg::kRlcCgttMgcgOverride, kMgcgOverrides | (access.info().apu ? 0u : kGrbmOverride), 0);
    // 3.
    idle &= serdes_idle(access, c);
    access.serdes_command(BpmRegister::MgcgOverride, 0);
    // 4.
    if (has(c, cg::kGfxCgts)) {
      const uint32_t old = access.read(reg::kCgtsSmCtrlReg);
      uint32_t value = (old & ~reg::kCgtsSmCtrlReg_SmMode.mask()) | reg::kCgtsSmCtrlReg_SmMode.place(kCgtsSmMode) |
                      reg::kCgtsSmCtrlReg_SmModeEnable.mask();
      value &= ~reg::kCgtsSmCtrlReg_Override.mask();
      if (has(c, cg::kGfxMgls) && has(c, cg::kGfxCgtsLs)) value &= ~reg::kCgtsSmCtrlReg_LsOverride.mask();
      value |= reg::kCgtsSmCtrlReg_OnMonitorAddEn.mask();
      value = (value & ~reg::kCgtsSmCtrlReg_OnMonitorAdd.mask()) | reg::kCgtsSmCtrlReg_OnMonitorAdd.place(kCgtsOnMonitorAdd);
      if (value != old) access.write(reg::kCgtsSmCtrlReg, value);
    }
  } else {
    update_if_changed(access, reg::kRlcCgttMgcgOverride, kMgcgOverrides | kGrbmOverride, kMgcgOverrides | kGrbmOverride);
    update_if_changed(access, reg::kRlcMemSlpCntl, ls, 0);
    update_if_changed(access, reg::kCpMemSlpCntl, cp_ls, 0);
    update_if_changed(access, reg::kCgtsSmCtrlReg, cgts_override, cgts_override);
    idle &= serdes_idle(access, c);
    access.serdes_command(BpmRegister::MgcgOverride, 1);
  }
  // 5 (and the tail of the disable sequence).
  access.time().delay_us(kMgcgDelayUs);
  idle &= serdes_idle(access, c);
  return idle;
}

bool direct_cgcg(AmdPolarisAccess& access, const GatingContext& c, bool enable) {
  bool idle = true;
  const uint32_t cgcg_en = reg::kRlcCgcgCglsCtrl_CgcgEn.mask(), cgls_en = reg::kRlcCgcgCglsCtrl_CglsEn.mask();
  if (enable) {
    update_if_changed(access, reg::kRlcCgttMgcgOverride, kCgcgOverride, 0);
    idle &= serdes_idle(access, c);
    access.serdes_command(BpmRegister::CgcgOverride, 0);
    idle &= serdes_idle(access, c);
    access.serdes_command(BpmRegister::CglsEnable, 1);
    if (has(c, cg::kGfxCgls)) update_if_changed(access, reg::kRlcCgttMgcgOverride, kCglsOverride, 0);
    update_if_changed(access, reg::kRlcCgcgCglsCtrl, cgcg_en | cgls_en, cgcg_en | (has(c, cg::kGfxCgls) ? cgls_en : 0u));
    set_idle_busy_interrupts(access, true);
    idle &= serdes_idle(access, c);
    return idle;
  }
  set_idle_busy_interrupts(access, false);
  update_if_changed(access, reg::kRlcCgttMgcgOverride, kCgcgOverride | kCglsOverride, kCgcgOverride | kCglsOverride);
  for (uint32_t i = 0; i < kCbCgttSclkReads; ++i) (void)access.read(reg::kCbCgttSclkCtrl);   // forces the clocks on
  idle &= serdes_idle(access, c);
  access.serdes_command(BpmRegister::CgcgOverride, 1);
  idle &= serdes_idle(access, c);
  access.serdes_command(BpmRegister::CglsEnable, 0);
  update_if_changed(access, reg::kRlcCgcgCglsCtrl, cgcg_en | cgls_en, 0);
  set_idle_busy_interrupts(access, true);
  idle &= serdes_idle(access, c);
  return idle;
}

GatingStatus set_gfx_clock_gating(AmdPolarisAccess& access, const GatingContext& c, bool gate) {
  if (c.virtual_function) return GatingStatus::Done;
  const Chip chip = access.info().chip;
  switch (clock_gating_form(chip)) {
    case ClockGatingForm::None: return GatingStatus::Done;
    case ClockGatingForm::Smc: {
      if (!c.cg_through_smu) return GatingStatus::Done;
      uint32_t words[kMaxCgRequests];
      const uint32_t count = gfx_cg_requests(chip, c.features, gate, ArrayView<uint32_t>(words, kMaxCgRequests));
      return send_cg_requests(access, ArrayView<const uint32_t>(words, count));
    }
    case ClockGatingForm::Direct: break;
  }
  GatingStatus status = GatingStatus::Done;
  const SafeModeResult entered = access.enter_safe_mode(c.features.any());
  if (entered == SafeModeResult::ClockOrPowerTimeout || entered == SafeModeResult::AckTimeout) [[unlikely]] {
    status = GatingStatus::SafeModeTimeout;
  }
  bool idle = true;
  if (gate) {
    idle &= direct_mgcg(access, c, has(c, cg::kGfxMgcg));
    idle &= direct_cgcg(access, c, has(c, cg::kGfxCgcg));
  } else {
    idle &= direct_cgcg(access, c, false);
    idle &= direct_mgcg(access, c, false);
  }
  if (!idle && status == GatingStatus::Done) [[unlikely]] status = GatingStatus::SerdesTimeout;
  if (!access.exit_safe_mode() && status == GatingStatus::Done) [[unlikely]] status = GatingStatus::SafeModeTimeout;
  return status;
}

GatingStatus set_system_clock_gating(AmdPolarisAccess& access, const GatingContext& c, bool gate) {
  if (c.virtual_function) return GatingStatus::Done;
  const Chip chip = access.info().chip;
  switch (clock_gating_form(chip)) {
    case ClockGatingForm::None: return GatingStatus::Done;
    case ClockGatingForm::Smc: {
      if (!c.cg_through_smu) return GatingStatus::Done;
      uint32_t words[kMaxCgRequests];
      const uint32_t count = system_cg_requests(chip, c.features, gate, ArrayView<uint32_t>(words, kMaxCgRequests));
      return send_cg_requests(access, ArrayView<const uint32_t>(words, count));
    }
    case ClockGatingForm::Direct: break;
  }
  uint32_t gates = 0;
  const auto map = [&](uint64_t flag, SystemGate g) { gates |= has(c, flag) ? system_gate_bit(g) : 0u; };
  map(cg::kBifLs, SystemGate::BifLs);
  map(cg::kHdpMgcg, SystemGate::HdpMgcg);
  map(cg::kHdpLs, SystemGate::HdpLs);
  map(cg::kRomMgcg, SystemGate::RomMgcg);
  map(cg::kDrmLs, SystemGate::DrmLs);
  map(cg::kMcMgcg, SystemGate::McMgcg);
  map(cg::kMcLs, SystemGate::McLs);
  map(cg::kSdmaMgcg, SystemGate::SdmaMgcg);
  map(cg::kSdmaLs, SystemGate::SdmaLs);
  (void)set_system_gating(access, gates, gate);
  return GatingStatus::Done;
}

}  // namespace hardware::amd_polaris
