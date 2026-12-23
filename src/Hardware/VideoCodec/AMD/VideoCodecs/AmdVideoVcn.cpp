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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

namespace hardware::amd_video {

namespace {

constexpr bool same(reg::Field a, reg::Field b) { return a.shift == b.shift && a.bits == b.bits; }

// ---- Tile power tables (15.2): each table lists the 2-bit fields by their shift.

struct TileSet {
  uint8_t on[4];         // fields set to 1 when ungating with power gating
  uint8_t on_count;
  uint8_t off[12];       // fields set to 2 when ungating with power gating
  uint8_t off_count;
};
constexpr TileSet kTiles10{{0, 2}, 2, {4, 6, 8, 10, 12, 14, 16, 18, 20}, 9};                              // M U | F C B IL IR TD TE E W
constexpr TileSet kTiles20{{0, 2}, 2, {4, 6, 8, 10, 12, 14, 16, 18}, 8};                                  // M U | F C B IL IR TD TE E
constexpr TileSet kTiles30{{0, 2, 12}, 3, {4, 6, 8, 10, 14, 16, 18, 20, 24, 26, 28}, 11};                 // M U LM | F C B IRL TD TE E AB ATD NA NB
constexpr TileSet kTiles40 = kTiles30;                                                                     // M S LM | F TC B TA TD TE E AB TB NA NB

constexpr uint32_t fields(const uint8_t* shifts, uint8_t count, uint32_t value) {
  uint32_t out = 0;
  for (uint8_t i = 0; i < count; ++i) out |= value << shifts[i];
  return out;
}
constexpr uint32_t on_bits(const TileSet& t, uint32_t value) { return fields(t.on, t.on_count, value); }
constexpr uint32_t off_bits(const TileSet& t, uint32_t value) { return fields(t.off, t.off_count, value); }
constexpr uint32_t all_bits(const TileSet& t, uint32_t value) { return on_bits(t, value) | off_bits(t, value); }

// The document's literal wait values (15.2) against the tables.
static_assert(off_bits(kTiles10, 2) == 0x2AAAA0 && all_bits(kTiles10, 3) == 0x3FFFFF);
static_assert(off_bits(kTiles20, 2) == 0xAAAA0 && all_bits(kTiles20, 3) == 0xFFFFF);
static_assert(off_bits(kTiles30, 2) == 0x2A2A8AA0 && all_bits(kTiles30, 3) == 0x3F3FFFFF);
// The field names of the headers sit where the tables put them.
static_assert(reg::vcn10::kUvdPgfsmConfig_UvdwPwrConfig.shift == 20 && reg::vcn20::kUvdPgfsmConfig_UvdePwrConfig.shift == 18);
static_assert(reg::vcn30::kUvdPgfsmConfig_UvdlmPwrConfig.shift == 12 && reg::vcn30::kUvdPgfsmConfig_UvdatdPwrConfig.shift == 24 &&
              reg::vcn30::kUvdPgfsmConfig_UvdnbPwrConfig.shift == 28 && reg::vcn30::kUvdPgfsmConfig_UvdjPwrConfig.shift == 22);
static_assert(reg::vcn40::kUvdPgfsmConfig_UvdsPwrConfig.shift == 2 && reg::vcn40::kUvdPgfsmConfig_UvdlmPwrConfig.shift == 12 &&
              reg::vcn40::kUvdPgfsmConfig_UvdtbPwrConfig.shift == 24 && reg::vcn40::kUvdPgfsmConfig_UvdnbPwrConfig.shift == 28);

constexpr uint32_t kVcn40Instance1NoPgWait = 0x2200800;

const TileSet* tile_set(VcnTilePower p) {
  switch (p) {
    case VcnTilePower::Pgfsm10: return &kTiles10;
    case VcnTilePower::Pgfsm20: return &kTiles20;
    case VcnTilePower::Pgfsm30: return &kTiles30;
    case VcnTilePower::Pgfsm40: return &kTiles40;
    default: return nullptr;
  }
}

struct PowerRegs {
  reg::Reg config, status, power_status;
};
bool power_regs(VcnTilePower p, PowerRegs* out) {
  switch (p) {
    case VcnTilePower::Pgfsm10: *out = {reg::vcn10::kUvdPgfsmConfig, reg::vcn10::kUvdPgfsmStatus, reg::vcn10::kUvdPowerStatus}; return true;
    case VcnTilePower::Pgfsm20: *out = {reg::vcn20::kUvdPgfsmConfig, reg::vcn20::kUvdPgfsmStatus, reg::vcn20::kUvdPowerStatus}; return true;
    case VcnTilePower::Pgfsm30: *out = {reg::vcn30::kUvdPgfsmConfig, reg::vcn30::kUvdPgfsmStatus, reg::vcn30::kUvdPowerStatus}; return true;
    case VcnTilePower::Pgfsm40: *out = {reg::vcn40::kUvdPgfsmConfig, reg::vcn40::kUvdPgfsmStatus, reg::vcn40::kUvdPowerStatus}; return true;
    case VcnTilePower::Dldo405:
      *out = {reg::vcn405::kUvdIpxDldoConfig, reg::vcn405::kUvdIpxDldoStatus, reg::vcn405::kUvdPowerStatus};
      return true;
    case VcnTilePower::Dldo50: *out = {reg::vcn50::kUvdIpxDldoConfig, reg::vcn50::kUvdIpxDldoStatus, reg::vcn50::kUvdPowerStatus}; return true;
    case VcnTilePower::None: break;
  }
  return false;
}

// The DLDO islands of the VCN (Sequences 4.1): ONO2 to ONO5, each a 2-bit config field and a status bit (1 = off).
struct Island {
  reg::Field config;
  reg::Field status;
};
constexpr Island kIslands[4] = {
    {reg::vcn405::kUvdIpxDldoConfig_Ono2PwrConfig, reg::vcn405::kUvdIpxDldoStatus_Ono2PwrStatus},
    {reg::vcn405::kUvdIpxDldoConfig_Ono3PwrConfig, reg::vcn405::kUvdIpxDldoStatus_Ono3PwrStatus},
    {reg::vcn405::kUvdIpxDldoConfig_Ono4PwrConfig, reg::vcn405::kUvdIpxDldoStatus_Ono4PwrStatus},
    {reg::vcn405::kUvdIpxDldoConfig_Ono5PwrConfig, reg::vcn405::kUvdIpxDldoStatus_Ono5PwrStatus},
};
static_assert(same(reg::vcn405::kUvdIpxDldoConfig_Ono5PwrConfig, reg::vcn50::kUvdIpxDldoConfig_Ono5PwrConfig) &&
              same(reg::vcn405::kUvdIpxDldoStatus_Ono5PwrStatus, reg::vcn50::kUvdIpxDldoStatus_Ono5PwrStatus) &&
              same(reg::vcn405::kUvdIpxDldoConfig_Ono2PwrConfig, reg::vcn50::kUvdIpxDldoConfig_Ono2PwrConfig) &&
              same(reg::vcn405::kUvdIpxDldoStatus_Ono2PwrStatus, reg::vcn50::kUvdIpxDldoStatus_Ono2PwrStatus));
static_assert(kIslands[0].config.shift == 6 && kIslands[0].status.shift == 3 && kIslands[3].config.shift == 12 && kIslands[3].status.shift == 6);

constexpr uint32_t kTileOn = 1, kTileOff = 2;

// One island to `value` (written alone, as the driver does), then its status bit polled for `value == off`.
bool island_step(AmdVideoRegisters& regs, driver::ITimeSource& time, const PowerRegs& r, const Island& island, uint32_t value) {
  regs.write(r.config, island.config.place(value));
  return wait_soc15(regs, time, r.status, island.status.mask(), value == kTileOff ? island.status.mask() : 0);
}

}  // namespace

bool wait_soc15(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t want) {
  uint32_t run = 0;
  uint32_t previous = 0;
  for (uint32_t total = 0; total < kSoc15WaitCap; ++total) {
    const uint32_t value = regs.read(r);
    if (regs.fault()) [[unlikely]] return false;
    if (value != 0xFFFFFFFFu && (value & mask) == want) return true;
    run = (total != 0 && value != previous) ? 1 : run + 1;   // a changed value restarts the budget
    previous = value;
    if (run >= kSoc15WaitReads) return false;
    time.delay_us(1);
  }
  return false;
}

VcnTilePower vcn_tile_power(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn10: return VcnTilePower::Pgfsm10;
    case VcnModel::Vcn20: return VcnTilePower::Pgfsm20;
    case VcnModel::Vcn30: return VcnTilePower::Pgfsm30;
    case VcnModel::Vcn40: return VcnTilePower::Pgfsm40;
    case VcnModel::Vcn405: return VcnTilePower::Dldo405;
    case VcnModel::Vcn50: return VcnTilePower::Dldo50;
    default: return VcnTilePower::None;
  }
}

bool pgfsm_ungate_step(VcnTilePower power, bool power_gating, uint32_t instance, PgfsmStep* out) {
  const TileSet* t = tile_set(power);
  if (t == nullptr) [[unlikely]] return false;
  if (power_gating) {
    *out = PgfsmStep{on_bits(*t, kTileOn) | off_bits(*t, kTileOff), all_bits(*t, 3), off_bits(*t, kTileOff)};
    // The VCN 1.0 and 2.0 masks of the document cover the whole low register (0xFFFFFF, 0xFFFFF), which equals the listed fields there.
    return true;
  }
  const uint32_t want = (power == VcnTilePower::Pgfsm40 && instance == 1) ? kVcn40Instance1NoPgWait : 0;
  *out = PgfsmStep{all_bits(*t, kTileOn), 0xFFFFFFFFu, want};
  return true;
}

bool pgfsm_gate_step(VcnTilePower power, PgfsmStep* out) {
  const TileSet* t = tile_set(power);
  if (t == nullptr) [[unlikely]] return false;
  *out = PgfsmStep{all_bits(*t, kTileOff), all_bits(*t, 3), all_bits(*t, kTileOff)};
  return true;
}

EngineStatus vcn_ungate_tiles(AmdVideoRegisters& regs, driver::ITimeSource& time, VcnModel model, bool power_gating, uint32_t instance) {
  const VcnTilePower power = vcn_tile_power(model);
  PowerRegs r;
  if (!power_regs(power, &r)) [[unlikely]] return EngineStatus::BadConfig;
  regs.clear_fault();
  bool reached = true;
  if (power == VcnTilePower::Dldo405 || power == VcnTilePower::Dldo50) {
    if (power_gating) {
      // ONO2 on, then ONO3 to ONO5 off: the engine's own power controller brings those up when it needs them.
      reached = island_step(regs, time, r, kIslands[0], kTileOn) && island_step(regs, time, r, kIslands[1], kTileOff) &&
                island_step(regs, time, r, kIslands[2], kTileOff) && island_step(regs, time, r, kIslands[3], kTileOff);
    } else {
      for (const Island& island : kIslands) {
        if (!island_step(regs, time, r, island, kTileOn)) [[unlikely]] {
          reached = false;
          break;
        }
      }
    }
  } else {
    PgfsmStep step;
    if (!pgfsm_ungate_step(power, power_gating, instance, &step)) [[unlikely]] return EngineStatus::BadConfig;
    regs.write(r.config, step.config);
    reached = wait_soc15(regs, time, r.status, step.mask, step.want);
  }
  if (regs.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!reached) [[unlikely]] return EngineStatus::PowerTimeout;
  (void)regs.update(r.power_status, kVcnPowerStatusMask, power_gating ? (2u | (1u << 8)) : 0u);
  return regs.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

EngineStatus vcn_gate_tiles(AmdVideoRegisters& regs, driver::ITimeSource& time, VcnModel model, bool power_gating) {
  const VcnTilePower power = vcn_tile_power(model);
  PowerRegs r;
  if (!power_regs(power, &r)) [[unlikely]] return EngineStatus::BadConfig;
  if (!power_gating) return EngineStatus::Ok;   // without power-gating support the tiles stay up (15.2, Sequences 4.1)
  regs.clear_fault();
  (void)regs.update(r.power_status, 0x3, 1);   // UVD_POWER_STATUS_TILES_OFF
  bool reached = true;
  if (power == VcnTilePower::Dldo405 || power == VcnTilePower::Dldo50) {
    for (uint32_t i = 4; i-- > 0;) {   // ONO5, ONO4, ONO3, ONO2
      if (!island_step(regs, time, r, kIslands[i], kTileOff)) [[unlikely]] {
        reached = false;
        break;
      }
    }
  } else {
    PgfsmStep step;
    if (!pgfsm_gate_step(power, &step)) [[unlikely]] return EngineStatus::BadConfig;
    regs.write(r.config, step.config);
    reached = wait_soc15(regs, time, r.status, step.mask, step.want);
  }
  if (regs.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return reached ? EngineStatus::Ok : EngineStatus::PowerTimeout;
}

EngineStatus jpeg_dldo_power(AmdVideoRegisters& regs, driver::ITimeSource& time, JpegModel model, bool on) {
  PowerRegs r;
  Island island{reg::vcn405::kUvdIpxDldoConfig_Ono1PwrConfig, reg::vcn405::kUvdIpxDldoStatus_Ono1PwrStatus};
  switch (model) {
    case JpegModel::Jpeg405: r = {reg::vcn405::kUvdIpxDldoConfig, reg::vcn405::kUvdIpxDldoStatus, {}}; break;
    case JpegModel::Jpeg50: r = {reg::vcn50::kUvdIpxDldoConfig, reg::vcn50::kUvdIpxDldoStatus, {}}; break;
    case JpegModel::Jpeg53:
      r = {reg::vcn53::kUvdIpxDldoConfigOno1, reg::vcn53::kUvdIpxDldoStatus, {}};
      island = {reg::vcn53::kUvdIpxDldoConfigOno1_Ono1PwrConfig, reg::vcn53::kUvdIpxDldoStatus_Ono1PwrStatus};
      break;
    default: return EngineStatus::BadConfig;
  }
  static_assert(same(reg::vcn405::kUvdIpxDldoConfig_Ono1PwrConfig, reg::vcn50::kUvdIpxDldoConfig_Ono1PwrConfig) &&
                same(reg::vcn405::kUvdIpxDldoStatus_Ono1PwrStatus, reg::vcn50::kUvdIpxDldoStatus_Ono1PwrStatus));
  regs.clear_fault();
  const bool reached = island_step(regs, time, r, island, on ? kTileOn : kTileOff);
  if (regs.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return reached ? EngineStatus::Ok : EngineStatus::PowerTimeout;
}

// ---- VCN 1.0 / 2.0 without DPG

namespace {

namespace v1 = reg::vcn10;
namespace v2 = reg::vcn20;

// The registers the start and stop name, per version (VCN 1.0 and 2.0 place the same registers at different offsets).
struct VcnRegs {
  reg::Reg status, cgc_ctrl, cgc_gate, suvd_cgc_gate, suvd_cgc_ctrl, vcpu_cntl, mastint, lmi_ctrl, lmi_ctrl2, lmi_status, mpc_cntl, muxa0,
      muxb0, mux, soft_reset, swap, rb_cntl, rb_rptr, rb_wptr, rb_bar_lo, rb_bar_hi;
  reg::Reg cache_bar_lo, cache_bar_hi, cache1_bar_lo, cache1_bar_hi, cache2_bar_lo, cache2_bar_hi, offset0;
  reg::Reg enc_rptr[2], enc_wptr[2], enc_base_lo[2], enc_base_hi[2], enc_size[2];
};
constexpr VcnRegs kRegs10{
    v1::kUvdStatus, v1::kUvdCgcCtrl, v1::kUvdCgcGate, v1::kUvdSuvdCgcGate, v1::kUvdSuvdCgcCtrl, v1::kUvdVcpuCntl, v1::kUvdMastintEn,
    v1::kUvdLmiCtrl, v1::kUvdLmiCtrl2, v1::kUvdLmiStatus, v1::kUvdMpcCntl, v1::kUvdMpcSetMuxa0, v1::kUvdMpcSetMuxb0, v1::kUvdMpcSetMux,
    v1::kUvdSoftReset, v1::kUvdLmiSwapCntl, v1::kUvdRbcRbCntl, v1::kUvdRbcRbRptr, v1::kUvdRbcRbWptr, v1::kUvdLmiRbcRb64bitBarLow,
    v1::kUvdLmiRbcRb64bitBarHigh, v1::kUvdLmiVcpuCache64bitBarLow, v1::kUvdLmiVcpuCache64bitBarHigh, v1::kUvdLmiVcpuCache164bitBarLow,
    v1::kUvdLmiVcpuCache164bitBarHigh, v1::kUvdLmiVcpuCache264bitBarLow, v1::kUvdLmiVcpuCache264bitBarHigh, v1::kUvdVcpuCacheOffset0,
    {v1::kUvdRbRptr, v1::kUvdRbRptr2}, {v1::kUvdRbWptr, v1::kUvdRbWptr2}, {v1::kUvdRbBaseLo, v1::kUvdRbBaseLo2},
    {v1::kUvdRbBaseHi, v1::kUvdRbBaseHi2}, {v1::kUvdRbSize, v1::kUvdRbSize2}};
constexpr VcnRegs kRegs20{
    v2::kUvdStatus, v2::kUvdCgcCtrl, v2::kUvdCgcGate, v2::kUvdSuvdCgcGate, v2::kUvdSuvdCgcCtrl, v2::kUvdVcpuCntl, v2::kUvdMastintEn,
    v2::kUvdLmiCtrl, v2::kUvdLmiCtrl2, v2::kUvdLmiStatus, v2::kUvdMpcCntl, v2::kUvdMpcSetMuxa0, v2::kUvdMpcSetMuxb0, v2::kUvdMpcSetMux,
    v2::kUvdSoftReset, v2::kUvdLmiSwapCntl, v2::kUvdRbcRbCntl, v2::kUvdRbcRbRptr, v2::kUvdRbcRbWptr, v2::kUvdLmiRbcRb64bitBarLow,
    v2::kUvdLmiRbcRb64bitBarHigh, v2::kUvdLmiVcpuCache64bitBarLow, v2::kUvdLmiVcpuCache64bitBarHigh, v2::kUvdLmiVcpuCache164bitBarLow,
    v2::kUvdLmiVcpuCache164bitBarHigh, v2::kUvdLmiVcpuCache264bitBarLow, v2::kUvdLmiVcpuCache264bitBarHigh, v2::kUvdVcpuCacheOffset0,
    {v2::kUvdRbRptr, v2::kUvdRbRptr2}, {v2::kUvdRbWptr, v2::kUvdRbWptr2}, {v2::kUvdRbBaseLo, v2::kUvdRbBaseLo2},
    {v2::kUvdRbBaseHi, v2::kUvdRbBaseHi2}, {v2::kUvdRbSize, v2::kUvdRbSize2}};
// OFFSETn / SIZEn pairs are consecutive on both versions.
static_assert(v1::kUvdVcpuCacheSize0.dword == v1::kUvdVcpuCacheOffset0.dword + 1 && v1::kUvdVcpuCacheSize2.dword == v1::kUvdVcpuCacheOffset0.dword + 5);
static_assert(v2::kUvdVcpuCacheSize0.dword == v2::kUvdVcpuCacheOffset0.dword + 1 && v2::kUvdVcpuCacheSize2.dword == v2::kUvdVcpuCacheOffset0.dword + 5);
constexpr reg::Reg window_offset(reg::Reg offset0, uint32_t i) { return reg::Reg{offset0.dword + 2 * i, offset0.segment, false}; }
constexpr reg::Reg window_size(reg::Reg offset0, uint32_t i) { return reg::Reg{offset0.dword + 2 * i + 1, offset0.segment, false}; }

// The fields the sequences use have the same place on both versions; the code names the VCN 2.0 ones.
static_assert(same(v1::kUvdCgcCtrl_ClkOffDelay, v2::kUvdCgcCtrl_ClkOffDelay) && same(v1::kUvdCgcCtrl_ScpuMode, v2::kUvdCgcCtrl_ScpuMode) &&
              same(v1::kUvdCgcGate_Scpu, v2::kUvdCgcGate_Scpu) && same(v1::kUvdSuvdCgcGate_ImeHevc, v2::kUvdSuvdCgcGate_ImeHevc) &&
              same(v1::kUvdSuvdCgcCtrl_SiteMode, v2::kUvdSuvdCgcCtrl_SiteMode) && same(v1::kUvdVcpuCntl_ClkEn, v2::kUvdVcpuCntl_ClkEn) &&
              same(v1::kUvdLmiCtrl2_StallArbUmc, v2::kUvdLmiCtrl2_StallArbUmc) &&
              same(v1::kUvdSoftReset_VcpuSoftReset, v2::kUvdSoftReset_VcpuSoftReset) &&
              same(v1::kUvdSoftReset_LmiUmcSoftReset, v2::kUvdSoftReset_LmiUmcSoftReset) &&
              same(v1::kUvdRbcRbCntl_RbRptrWrEn, v2::kUvdRbcRbCntl_RbRptrWrEn) &&
              same(v1::kUvdLmiStatus_UmcWriteCleanRaw, v2::kUvdLmiStatus_UmcWriteCleanRaw) &&
              same(v1::kUvdMpcCntl_ReplacementMode, v2::kUvdMpcCntl_ReplacementMode));

constexpr uint32_t kCgcCtrlModes =
    v2::kUvdCgcCtrl_UdecReMode.mask() | v2::kUvdCgcCtrl_UdecCmMode.mask() | v2::kUvdCgcCtrl_UdecItMode.mask() |
    v2::kUvdCgcCtrl_UdecDbMode.mask() | v2::kUvdCgcCtrl_UdecMpMode.mask() | v2::kUvdCgcCtrl_SysMode.mask() | v2::kUvdCgcCtrl_UdecMode.mask() |
    v2::kUvdCgcCtrl_Mpeg2Mode.mask() | v2::kUvdCgcCtrl_RegsMode.mask() | v2::kUvdCgcCtrl_RbcMode.mask() | v2::kUvdCgcCtrl_LmiMcMode.mask() |
    v2::kUvdCgcCtrl_LmiUmcMode.mask() | v2::kUvdCgcCtrl_IdctMode.mask() | v2::kUvdCgcCtrl_MprdMode.mask() | v2::kUvdCgcCtrl_MpcMode.mask() |
    v2::kUvdCgcCtrl_LbsiMode.mask() | v2::kUvdCgcCtrl_LrbbmMode.mask() | v2::kUvdCgcCtrl_WcbMode.mask() | v2::kUvdCgcCtrl_VcpuMode.mask() |
    v2::kUvdCgcCtrl_ScpuMode.mask();
constexpr uint32_t kCgcGateBlocks = 0xFFFFF;   // SYS[0] to SCPU[19]: every sub-block gate of both headers (MMSCH[20] is not the driver's)
static_assert(v2::kUvdCgcGate_Sys.shift == 0 && v2::kUvdCgcGate_Scpu.shift == 19 && v1::kUvdCgcGate_Scpu.shift == 19);
constexpr uint32_t kSuvdGateBlocks = 0x1FEFFFF;   // SRE[0] to IME_HEVC[24] without IME[16]
static_assert(v2::kUvdSuvdCgcGate_Ime.shift == 16 && v2::kUvdSuvdCgcGate_ImeHevc.shift == 24);
constexpr uint32_t kSuvdCtrlModes = 0x3FF;        // SRE_MODE[0] to SITE_MODE[9] (EFC_MODE[10] is VCN 2.0's only and not the driver's)
static_assert(v2::kUvdSuvdCgcCtrl_SiteMode.shift == 9 && v2::kUvdSuvdCgcCtrl_EfcMode.shift == 10);
// UVD_CGC_CTRL / JPEG_CGC_CTRL timing fields: DYN_CLOCK_MODE per MGCG, CLK_GATE_DLY_TIMER = 1, CLK_OFF_DELAY = 4.
constexpr uint32_t kCgcTimingMask = v2::kUvdCgcCtrl_DynClockMode.mask() | v2::kUvdCgcCtrl_ClkGateDlyTimer.mask() | v2::kUvdCgcCtrl_ClkOffDelay.mask();
constexpr uint32_t cgc_timing(bool mgcg) {
  return v2::kUvdCgcCtrl_DynClockMode.place(mgcg ? 1 : 0) | v2::kUvdCgcCtrl_ClkGateDlyTimer.place(1) | v2::kUvdCgcCtrl_ClkOffDelay.place(4);
}
static_assert(same(v1::kJpegCgcCtrl_ClkOffDelay, v2::kUvdCgcCtrl_ClkOffDelay) && same(v1::kJpegCgcCtrl_ClkGateDlyTimer, v2::kUvdCgcCtrl_ClkGateDlyTimer));
constexpr uint32_t kJpegGateBlocks = v1::kJpegCgcGate_Jpeg.mask() | v1::kJpegCgcGate_Jpeg2.mask();

constexpr uint32_t kLmiCtrlEnables = v2::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v2::kUvdLmiCtrl_MaskMcUrgent.mask() |
                                     v2::kUvdLmiCtrl_DataCoherencyEn.mask() | v2::kUvdLmiCtrl_VcpuDataCoherencyEn.mask();
constexpr uint32_t kMuxA0 = 1u | (2u << 8) | (3u << 16) | (4u << 24);   // VARA_1..4 = 1, 2, 3, 4 (8-bit fields)
constexpr uint32_t kMuxB0 = kMuxA0;                                     // VARB_1..4 = 1, 2, 3, 4
constexpr uint32_t kMux = v2::kUvdMpcSetMux_Set0.place(0) | v2::kUvdMpcSetMux_Set1.place(1) | v2::kUvdMpcSetMux_Set2.place(2);
static_assert(kMux == 0x88);

constexpr uint32_t kSoftVcpu = v2::kUvdSoftReset_VcpuSoftReset.mask(), kSoftLmi = v2::kUvdSoftReset_LmiSoftReset.mask(),
                   kSoftLmiUmc = v2::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kClkEn = v2::kUvdVcpuCntl_ClkEn.mask();
constexpr uint32_t kStallArbUmc = v2::kUvdLmiCtrl2_StallArbUmc.mask();
constexpr uint32_t kMastintVcpu = v2::kUvdMastintEn_VcpuEn.mask();
constexpr uint32_t kRbNoFetch = v2::kUvdRbcRbCntl_RbNoFetch.mask();
// The memory interface is drained when these read set (15.4 step 2), and the UMC channel when these do (step 3).
constexpr uint32_t kLmiClean = v2::kUvdLmiStatus_VcpuLmiWriteClean.mask() | v2::kUvdLmiStatus_ReadClean.mask() |
                               v2::kUvdLmiStatus_WriteClean.mask() | v2::kUvdLmiStatus_WriteCleanRaw.mask();
constexpr uint32_t kUmcClean = v2::kUvdLmiStatus_UmcReadCleanRaw.mask() | v2::kUvdLmiStatus_UmcWriteCleanRaw.mask();

constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBootPollUs = 10'000, kVcpuPulseUs = 10'000;

const VcnRegs* regs_for(VcnModel model) {
  if (model == VcnModel::Vcn10) return &kRegs10;
  if (model == VcnModel::Vcn20) return &kRegs20;
  return nullptr;
}

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

}  // namespace

EngineStatus AmdVideoVcn::finish() { return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok; }

EngineStatus AmdVideoVcn::check(const AmdVideoVcnConfig& c) const {
  if (regs_for(c.model) == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  const VcnLayout& l = c.layout;
  if (l.buffer_bytes == 0 || l.stack.offset != l.firmware_part || l.context.offset != l.stack.offset + l.stack.bytes ||
      l.shared.offset != l.context.offset + l.context.bytes || l.buffer_bytes < l.shared.offset + l.shared.bytes) [[unlikely]]
    return EngineStatus::BadConfig;
  if (c.psp_load != (l.firmware_part == 0)) [[unlikely]] return EngineStatus::BadConfig;
  if ((c.vcpu_buffer & (kGpuPage - 1)) != 0 || c.vcpu_buffer > UINT64_MAX - l.buffer_bytes) [[unlikely]] return EngineStatus::BadConfig;
  if (c.psp_load && (c.psp_tmr == 0 || (c.psp_tmr & (kGpuPage - 1)) != 0)) [[unlikely]] return EngineStatus::BadConfig;
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order) || (c.ring & 0xFF) != 0 || c.ring == 0) [[unlikely]] return EngineStatus::BadConfig;
  for (const AmdVideoVcnConfig::EncodeRing& e : c.encode) {
    if (e.address == 0 || (e.address & 63) != 0 || e.bytes == 0 || (e.bytes & 63) != 0 || e.wptr >= e.bytes / 4) [[unlikely]]
      return EngineStatus::BadConfig;
  }
  if (c.model == VcnModel::Vcn20 && (c.shared == nullptr || c.shared->kind() != FwSharedKind::Vcn1To3)) [[unlikely]]
    return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn::set_clock_gating(VcnModel model, bool mgcg, bool gate) {
  if (regs_for(model) == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  regs_.clear_fault();
  clock_gating(model, mgcg, gate);
  return finish();
}

void AmdVideoVcn::clock_gating(VcnModel model, bool mgcg, bool gate) {
  const VcnRegs* r = regs_for(model);
  const uint32_t timing = cgc_timing(mgcg);
  if (model == VcnModel::Vcn10) {
    // VCN 1.0 gates the JPEG block with the engine.
    (void)regs_.update(v1::kJpegCgcCtrl, kCgcTimingMask, timing);
    (void)regs_.update(v1::kJpegCgcGate, kJpegGateBlocks, gate ? kJpegGateBlocks : 0);
  }
  (void)regs_.update(r->cgc_ctrl, kCgcTimingMask, timing);
  if (gate) {
    (void)regs_.update(r->cgc_ctrl, kCgcCtrlModes, kCgcCtrlModes);
    (void)regs_.update(r->suvd_cgc_ctrl, kSuvdCtrlModes, kSuvdCtrlModes);
  } else {
    (void)regs_.update(r->cgc_gate, kCgcGateBlocks, 0);
    (void)regs_.update(r->cgc_ctrl, kCgcCtrlModes, 0);
    (void)regs_.update(r->suvd_cgc_gate, kSuvdGateBlocks, kSuvdGateBlocks);
    (void)regs_.update(r->suvd_cgc_ctrl, kSuvdCtrlModes, 0);
  }
}

EngineStatus AmdVideoVcn::mc_resume(const AmdVideoVcnConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  regs_.clear_fault();
  program_windows(c);
  return finish();
}

void AmdVideoVcn::program_windows(const AmdVideoVcnConfig& c) {
  const VcnRegs& r = *regs_for(c.model);
  const VcnLayout& l = c.layout;
  const uint64_t firmware_base = c.psp_load ? c.psp_tmr : c.vcpu_buffer;
  regs_.write(r.cache_bar_lo, lo32(firmware_base));
  regs_.write(r.cache_bar_hi, hi32(firmware_base));
  regs_.write(window_offset(r.offset0, 0), l.firmware.offset_register);
  regs_.write(window_size(r.offset0, 0), l.firmware.size_register);
  const uint64_t stack = c.vcpu_buffer + l.stack.offset, context = c.vcpu_buffer + l.context.offset;
  regs_.write(r.cache1_bar_lo, lo32(stack));
  regs_.write(r.cache1_bar_hi, hi32(stack));
  regs_.write(window_offset(r.offset0, 1), 0);
  regs_.write(window_size(r.offset0, 1), l.stack.size_register);
  regs_.write(r.cache2_bar_lo, lo32(context));
  regs_.write(r.cache2_bar_hi, hi32(context));
  regs_.write(window_offset(r.offset0, 2), 0);
  regs_.write(window_size(r.offset0, 2), l.context.size_register);
  if (c.model == VcnModel::Vcn10) {
    // VCN 1.0 has no non-cache window; it takes GB_ADDR_CONFIG in each decoder, MIF and JPEG address register.
    const reg::Reg address_configs[] = {v1::kUvdUdecAddrConfig,       v1::kUvdUdecDbAddrConfig,    v1::kUvdUdecDbwAddrConfig,
                                        v1::kUvdUdecDbwUvAddrConfig,  v1::kUvdMifCurrAddrConfig,   v1::kUvdMifCurrUvAddrConfig,
                                        v1::kUvdMifRecon1AddrConfig,  v1::kUvdMifRecon1UvAddrConfig, v1::kUvdMifRefAddrConfig,
                                        v1::kUvdMifRefUvAddrConfig,   v1::kUvdJpegAddrConfig,      v1::kUvdJpegUvAddrConfig};
    for (const reg::Reg& a : address_configs) regs_.write(a, c.gb_addr_config);
    return;
  }
  const uint64_t shared = c.vcpu_buffer + l.shared.offset;
  regs_.write(v2::kUvdLmiVcpuNc064bitBarLow, lo32(shared));
  regs_.write(v2::kUvdLmiVcpuNc064bitBarHigh, hi32(shared));
  regs_.write(v2::kUvdVcpuNoncacheOffset0, 0);
  regs_.write(v2::kUvdVcpuNoncacheSize0, l.shared.size_register);
  regs_.write(v2::kUvdGfx10AddrConfig, c.gb_addr_config);
}

bool AmdVideoVcn::boot_vcpu(VcnModel model) {
  const VcnRegs& r = *regs_for(model);
  for (uint32_t attempt = 0; attempt < kBootAttempts; ++attempt) {
    if (wait_any(regs_, time_, r.status, kVcnStatusIdle, kBootPolls, kBootPollUs)) return true;
    if (regs_.fault()) [[unlikely]] return false;
    regs_.set_bits(r.soft_reset, kSoftVcpu);
    time_.delay_us(kVcpuPulseUs);
    regs_.clear_bits(r.soft_reset, kSoftVcpu);
    time_.delay_us(kVcpuPulseUs);
  }
  return false;
}

void AmdVideoVcn::abandon(const AmdVideoVcnConfig& c) {
  // A VCPU that never started is left in reset with its clock off, the busy mark cleared and the tiles gated again: nothing runs.
  const VcnRegs& r = *regs_for(c.model);
  regs_.set_bits(r.soft_reset, kSoftVcpu | kSoftLmi | kSoftLmiUmc);
  regs_.clear_bits(r.vcpu_cntl, kClkEn);
  regs_.write(r.status, 0);
  (void)vcn_gate_tiles(regs_, time_, c.model, c.power_gating);
}

EngineStatus AmdVideoVcn::start(const AmdVideoVcnConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const VcnRegs& r = *regs_for(c.model);
  const bool vcn1 = c.model == VcnModel::Vcn10;
  uint32_t order = 0;
  (void)ring_order(c.ring_bytes, &order);   // checked above
  // 1: static power gating off.
  const EngineStatus power = vcn_ungate_tiles(regs_, time_, c.model, c.power_gating, 0);
  if (power != EngineStatus::Ok) [[unlikely]] return power;
  regs_.clear_fault();
  regs_.set_bits(r.status, kVcnStatusBusy);                                     // 2
  clock_gating(c.model, c.mgcg, false);                                         // 3
  regs_.set_bits(r.vcpu_cntl, kClkEn);                                          // 4
  regs_.clear_bits(r.mastint, kMastintVcpu);                                    // 5
  regs_.set_bits(r.lmi_ctrl, kLmiCtrlEnables);                                  // 6
  (void)regs_.update(r.mpc_cntl, v2::kUvdMpcCntl_ReplacementMode.mask(), v2::kUvdMpcCntl_ReplacementMode.place(2));   // 7
  regs_.write(r.muxa0, kMuxA0);
  regs_.write(r.muxb0, kMuxB0);
  regs_.write(r.mux, kMux);
  program_windows(c);                                                           // 8
  if (vcn1) {                                                                   // 9
    const reg::Reg xx_mask{reg::local::vcn_v1_0::kUvdRegXxMask10, static_cast<uint8_t>(reg::local::vcn_v1_0::kUvdRegXxMask10BaseIdx), false};
    const reg::Reg ib_check{reg::local::vcn_v1_0::kUvdRbcXxIbRegCheck10,
                            static_cast<uint8_t>(reg::local::vcn_v1_0::kUvdRbcXxIbRegCheck10BaseIdx), false};
    regs_.write(xx_mask, kVcn10RegXxMask);
    regs_.set_bits(ib_check, kVcn10IbRegCheck);
  }
  regs_.clear_bits(r.soft_reset, kSoftVcpu);                                    // 10
  regs_.clear_bits(r.lmi_ctrl2, kStallArbUmc);                                  // 11
  regs_.clear_bits(r.soft_reset, kSoftLmi | kSoftLmiUmc);                       // 12
  regs_.write(r.swap, 0);                                                       // 13 (little-endian host)
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!boot_vcpu(c.model)) [[unlikely]] {                                       // 14
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    abandon(c);
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(r.mastint, kMastintVcpu);                                      // 15
  if (vcn1) regs_.set_bits(v1::kUvdSysIntEn, v1::kUvdSysIntEn_UvdJrbcEn.mask());
  regs_.clear_bits(r.status, kVcnStatusBusy);                                   // 16 (VCN 2.0: 2 << VCPU_REPORT, the same bit)
  if (!vcn1) regs_.write(v2::kUvdLmiRbcRbVmid, 0);                              // 17 (VCN 1.0 has no such register)
  const FwShared* shared = c.shared;
  if (!vcn1 && !shared->set_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset)) [[unlikely]] return EngineStatus::BadConfig;   // 18
  // 19: the decode ring, the RBC held idle (no fetch, no update) while it is programmed.
  regs_.write(r.rb_cntl, v2::kUvdRbcRbCntl_RbBufsz.place(order) | v2::kUvdRbcRbCntl_RbBlksz.place(1) | kRbNoFetch |
                             v2::kUvdRbcRbCntl_RbNoUpdate.mask() | v2::kUvdRbcRbCntl_RbRptrWrEn.mask());
  if (vcn1) {
    regs_.write(v1::kUvdRbcRbWptrCntl, 0);
    regs_.write(v1::kUvdRbcRbRptrAddr, hi32(c.ring) >> 2);
  }
  regs_.write(r.rb_bar_lo, lo32(c.ring));
  regs_.write(r.rb_bar_hi, hi32(c.ring));
  regs_.write(r.rb_rptr, 0);
  if (vcn1) regs_.write(v1::kUvdScratch2, 0);
  regs_.write(r.rb_wptr, regs_.read(r.rb_rptr));
  if (vcn1) {
    regs_.clear_bits(r.rb_cntl, kRbNoFetch);
  } else {
    (void)shared->clear_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);   // the firmware fetches the ring itself from here
  }
  // 20: the two encode rings, each inside its fw_shared ring-reset handshake on VCN 2.0.
  const SharedQueue queues[2] = {SharedQueue::EncodeGeneral, SharedQueue::EncodeLowLatency};
  for (uint32_t i = 0; i < 2; ++i) {
    const AmdVideoVcnConfig::EncodeRing& e = c.encode[i];
    if (!vcn1) (void)shared->set_queue_mode(queues[i], fwshared::kQueueRingReset);
    regs_.write(r.enc_rptr[i], e.wptr);
    regs_.write(r.enc_wptr[i], e.wptr);
    regs_.write(r.enc_base_lo[i], lo32(e.address));
    regs_.write(r.enc_base_hi[i], hi32(e.address));
    regs_.write(r.enc_size[i], e.bytes / 4);
    if (!vcn1) (void)shared->clear_queue_mode(queues[i], fwshared::kQueueRingReset);
  }
  (void)regs_.read(r.status);   // one read-back so that every write above has landed before a submission
  return finish();
}

EngineStatus AmdVideoVcn::stop(const AmdVideoVcnConfig& c) {
  const VcnRegs* rp = regs_for(c.model);
  if (rp == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  if (dpg_active_) return stop_dpg(c);
  const VcnRegs& r = *rp;
  const bool vcn1 = c.model == VcnModel::Vcn10;
  regs_.clear_fault();
  // 1, 2: idle, then the memory interface drained. VCN 2.0 refuses the stop when either never comes; VCN 1.0 goes on.
  const bool idle = wait_soc15(regs_, time_, r.status, 0x7, kVcnStatusIdle);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!idle && !vcn1) [[unlikely]] return EngineStatus::Busy;
  const bool drained = wait_soc15(regs_, time_, r.lmi_status, kLmiClean, kLmiClean);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!drained && !vcn1) [[unlikely]] return EngineStatus::Busy;
  regs_.set_bits(r.lmi_ctrl2, kStallArbUmc);                                    // 3
  const bool umc = wait_soc15(regs_, time_, r.lmi_status, kUmcClean, kUmcClean);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!umc && !vcn1) [[unlikely]] return EngineStatus::Busy;
  regs_.clear_bits(r.vcpu_cntl, kClkEn);                                        // 4
  regs_.set_bits(r.soft_reset, kSoftLmiUmc);                                    // 5
  regs_.set_bits(r.soft_reset, kSoftLmi);
  regs_.set_bits(r.soft_reset, kSoftVcpu);
  regs_.write(r.status, 0);                                                     // 6
  clock_gating(c.model, c.mgcg, true);                                          // 7
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return vcn_gate_tiles(regs_, time_, c.model, c.power_gating);
}

// ---- VCN 2.0 with DPG (7.7, 15.3, 15.4)

namespace {

constexpr uint32_t kPowerState = v2::kUvdPowerStatus_UvdPowerStatus.mask();
constexpr uint32_t kPgMode = v2::kUvdPowerStatus_UvdPgMode.mask(), kPgEn = v2::kUvdPowerStatus_UvdPgEn.mask();
constexpr uint32_t kStallDpg = v2::kUvdPowerStatus_StallDpgPowerUp.mask();
constexpr uint32_t kPowerTilesOff = 1, kPowerOn = 2;   // UVD_POWER_STATUS states: 1 = gated by the firmware, 2 = UVDM and UVDU on
constexpr uint32_t kPauseReq = v2::kUvdDpgPause_NjPauseDpgReq.mask(), kPauseAck = v2::kUvdDpgPause_NjPauseDpgAck.mask();
constexpr uint32_t kScratch2Valid = 0x80000000u;      // UVD_SCRATCH2: the write pointer is valid (DPG)
constexpr uint32_t kWptrMask = 0x7FFFFFFFu;

// 7.7 step 4 and 6.
constexpr uint32_t kDpgVcpuCntl = v2::kUvdVcpuCntl_PrbTimeoutVal.place(0xFF) | v2::kUvdVcpuCntl_ClkEn.mask() |
                                  v2::kUvdVcpuCntl_MifWrLowThresholdBp.mask();
constexpr uint32_t kDpgLmiCtrlBit20 = 0x00100000u;   // the document's literal (no field of the header covers bit 20)
constexpr uint32_t kDpgLmiCtrl = v2::kUvdLmiCtrl_WriteCleanTimerEn.mask() | v2::kUvdLmiCtrl_ReqMode.mask() | v2::kUvdLmiCtrl_CrcReset.mask() |
                                 v2::kUvdLmiCtrl_MaskMcUrgent.mask() | v2::kUvdLmiCtrl_DataCoherencyEn.mask() |
                                 v2::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() | v2::kUvdLmiCtrl_WriteCleanTimer.place(8) | kDpgLmiCtrlBit20;
static_assert(kDpgVcpuCntl == 0x0FF20200 && kDpgLmiCtrl == 0x00307308);
constexpr uint32_t kDpgLmiCtrl2 = v2::kUvdLmiCtrl2_ReOfldMifWrReqNum.place(0x1F);
constexpr uint32_t kDpgSuvdGate = 1;   // 7.7 step 3: UVD_SUVD_CGC_GATE = 1 (SRE only)
// VCN 2.0's IB register-check pair (driver-local constants of amdgpu_vcn.h).
constexpr reg::Reg kRegXxMask20{reg::local::amdgpu_vcn::kUvdRegXxMask, static_cast<uint8_t>(reg::local::amdgpu_vcn::kUvdRegXxMaskBaseIdx), false};
constexpr reg::Reg kIbRegCheck20{reg::local::amdgpu_vcn::kUvdRbcXxIbRegCheck,
                                 static_cast<uint8_t>(reg::local::amdgpu_vcn::kUvdRbcXxIbRegCheckBaseIdx), false};

}  // namespace

EngineStatus AmdVideoVcn::check_dpg(const AmdVideoVcnConfig& c, const AmdVideoPsp* psp) const {
  if (c.model != VcnModel::Vcn20) [[unlikely]] return EngineStatus::Unsupported;   // VCN 1.0 DPG start: not in the document
  const EngineStatus base = check(c);
  if (base != EngineStatus::Ok) [[unlikely]] return base;
  if (c.dpg_sram.empty()) return EngineStatus::Ok;
  if (psp == nullptr || c.dpg_sram_address == 0 || (c.dpg_sram_address & 3) != 0 || c.dpg_sram.size() / 2 < kVcn20DpgRecords ||
      c.instance > 1) [[unlikely]]
    return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

void AmdVideoVcn::program_windows_dpg(const AmdVideoVcnConfig& c, DpgWriter& w) {
  // 9.2 through DPG writes. With the SRAM image the PSP fills the firmware window's address and size and the stack window's address
  // itself, so those are recorded as 0 (status file: resolved from the reference driver).
  const VcnLayout& l = c.layout;
  const bool indirect = w.indirect();
  uint64_t firmware_base = c.vcpu_buffer;
  uint32_t firmware_offset = l.firmware.offset_register;
  if (c.psp_load) {
    firmware_base = indirect ? 0 : c.psp_tmr;
    firmware_offset = 0;
  }
  w.write(v2::kUvdLmiVcpuCache64bitBarLow, lo32(firmware_base));
  w.write(v2::kUvdLmiVcpuCache64bitBarHigh, hi32(firmware_base));
  w.write(window_offset(v2::kUvdVcpuCacheOffset0, 0), firmware_offset);
  w.write(window_size(v2::kUvdVcpuCacheOffset0, 0), indirect ? 0 : l.firmware.size_register);
  const uint64_t stack = indirect ? 0 : c.vcpu_buffer + l.stack.offset;
  w.write(v2::kUvdLmiVcpuCache164bitBarLow, lo32(stack));
  w.write(v2::kUvdLmiVcpuCache164bitBarHigh, hi32(stack));
  w.write(window_offset(v2::kUvdVcpuCacheOffset0, 1), 0);
  w.write(window_size(v2::kUvdVcpuCacheOffset0, 1), l.stack.size_register);
  const uint64_t context = c.vcpu_buffer + l.context.offset;
  w.write(v2::kUvdLmiVcpuCache264bitBarLow, lo32(context));
  w.write(v2::kUvdLmiVcpuCache264bitBarHigh, hi32(context));
  w.write(window_offset(v2::kUvdVcpuCacheOffset0, 2), 0);
  w.write(window_size(v2::kUvdVcpuCacheOffset0, 2), l.context.size_register);
  const uint64_t shared = c.vcpu_buffer + l.shared.offset;
  w.write(v2::kUvdLmiVcpuNc064bitBarLow, lo32(shared));
  w.write(v2::kUvdLmiVcpuNc064bitBarHigh, hi32(shared));
  w.write(v2::kUvdVcpuNoncacheOffset0, 0);
  w.write(v2::kUvdVcpuNoncacheSize0, l.shared.size_register);
  w.write(v2::kUvdGfx10AddrConfig, c.gb_addr_config);
}

EngineStatus AmdVideoVcn::start_dpg(const AmdVideoVcnConfig& c, AmdVideoPsp* psp) {
  const EngineStatus valid = check_dpg(c, psp);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const VcnRegs& r = kRegs20;
  uint32_t order = 0;
  (void)ring_order(c.ring_bytes, &order);   // checked above
  sram_bytes_ = 0;
  // 1: static power gating on, then the engine gates itself (dynamic mode with power gating enabled).
  const EngineStatus power = vcn_gate_tiles(regs_, time_, c.model, c.power_gating);
  if (power != EngineStatus::Ok) [[unlikely]] return power;
  regs_.clear_fault();
  regs_.set_bits(v2::kUvdPowerStatus, kPgMode | kPgEn);
  // 2: the writes of steps 3 to 12 go to the SRAM image or through the LMA window.
  DpgSramRecorder recorder(c.dpg_sram);
  const bool indirect = !c.dpg_sram.empty();
  DpgWriter w(regs_, c.model, indirect ? &recorder : nullptr);
  w.write(r.cgc_ctrl, cgc_timing(c.mgcg));                                      // 3: every mode bit 0
  w.write(r.cgc_gate, 0);
  w.write(r.suvd_cgc_gate, kDpgSuvdGate);
  w.write(r.suvd_cgc_ctrl, 0);
  w.write(r.vcpu_cntl, kDpgVcpuCntl);                                           // 4
  w.write(r.mastint, 0);                                                        // 5
  w.write(r.lmi_ctrl, kDpgLmiCtrl);                                             // 6
  w.write(r.mpc_cntl, v2::kUvdMpcCntl_ReplacementMode.place(2));                // 7
  w.write(r.muxa0, kMuxA0);
  w.write(r.muxb0, kMuxB0);
  w.write(r.mux, kMux);
  program_windows_dpg(c, w);                                                    // 8
  w.write(kRegXxMask20, kVcn10RegXxMask);                                       // 9 (the same values as VCN 1.0's)
  w.write(kIbRegCheck20, kVcn10IbRegCheck);
  w.write(r.soft_reset, 0);                                                     // 10
  w.write(r.lmi_ctrl2, kDpgLmiCtrl2);                                           // 11
  w.write(r.mastint, kMastintVcpu);                                             // 12
  if (w.fault() || regs_.fault()) [[unlikely]] {
    regs_.clear_bits(v2::kUvdPowerStatus, kPgMode);   // back out of dynamic mode: the tiles stay gated, nothing runs
    return EngineStatus::RegisterFault;
  }
  if (indirect) {                                                               // 13
    if (!psp->load_dpg_sram(c.instance, c.dpg_sram_address, recorder.bytes())) [[unlikely]] {
      regs_.clear_bits(v2::kUvdPowerStatus, kPgMode);
      return EngineStatus::LoadFailed;
    }
    sram_bytes_ = recorder.bytes();
  }
  dpg_active_ = true;
  dpg_paused_ = false;
  // 14: the decode ring, the RBC idle and DPG power-up stalled while the pointers are reset.
  regs_.write(r.rb_cntl, v2::kUvdRbcRbCntl_RbBufsz.place(order) | v2::kUvdRbcRbCntl_RbBlksz.place(1) | kRbNoFetch |
                             v2::kUvdRbcRbCntl_RbNoUpdate.mask() | v2::kUvdRbcRbCntl_RbRptrWrEn.mask());
  regs_.set_bits(v2::kUvdPowerStatus, kStallDpg);
  const FwShared* shared = c.shared;
  (void)shared->set_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);   // the kind was checked: cannot fail
  regs_.write(v2::kUvdRbcRbWptrCntl, 0);
  regs_.write(v2::kUvdRbcRbRptrAddr, hi32(c.ring) >> 2);
  regs_.write(r.rb_bar_lo, lo32(c.ring));
  regs_.write(r.rb_bar_hi, hi32(c.ring));
  regs_.write(r.rb_rptr, 0);
  regs_.write(v2::kUvdScratch2, 0);
  regs_.write(r.rb_wptr, regs_.read(r.rb_rptr));
  (void)shared->clear_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);
  regs_.clear_bits(v2::kUvdPowerStatus, kStallDpg);
  (void)regs_.read(r.status);   // one read-back so that every write above has landed
  return finish();
}

EngineStatus AmdVideoVcn::pause_dpg(const AmdVideoVcnConfig& c, bool pause) {
  if (c.model != VcnModel::Vcn20) [[unlikely]] return EngineStatus::Unsupported;
  if (!dpg_active_ || c.shared == nullptr || c.shared->kind() != FwSharedKind::Vcn1To3) [[unlikely]] return EngineStatus::BadConfig;
  if (pause == dpg_paused_) return EngineStatus::Ok;
  const VcnRegs& r = kRegs20;
  regs_.clear_fault();
  const uint32_t request = regs_.read(v2::kUvdDpgPause) & ~kPauseAck;
  if (!pause) {
    regs_.write(v2::kUvdDpgPause, request & ~kPauseReq);   // unpause: no wait on VCN 2.0
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    dpg_paused_ = false;
    return EngineStatus::Ok;
  }
  // 1, 2: the engine gated by its firmware, then the pause requested and acknowledged.
  if (!wait_soc15(regs_, time_, v2::kUvdPowerStatus, kPowerState, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  regs_.write(v2::kUvdDpgPause, request | kPauseReq);
  if (!wait_soc15(regs_, time_, v2::kUvdDpgPause, kPauseAck, kPauseAck)) [[unlikely]] {
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.write(v2::kUvdDpgPause, request & ~kPauseReq);   // withdraw the request the firmware never took
    return EngineStatus::PowerTimeout;
  }
  // 3, 4: stalled, both encode rings again at 0 and the decode write pointer from UVD_SCRATCH2, each in its ring-reset handshake.
  regs_.set_bits(v2::kUvdPowerStatus, kStallDpg);
  const SharedQueue queues[2] = {SharedQueue::EncodeGeneral, SharedQueue::EncodeLowLatency};
  for (uint32_t i = 0; i < 2; ++i) {
    const AmdVideoVcnConfig::EncodeRing& e = c.encode[i];
    (void)c.shared->set_queue_mode(queues[i], fwshared::kQueueRingReset);
    regs_.write(r.enc_base_lo[i], lo32(e.address));
    regs_.write(r.enc_base_hi[i], hi32(e.address));
    regs_.write(r.enc_size[i], e.bytes / 4);
    regs_.write(r.enc_rptr[i], 0);
    regs_.write(r.enc_wptr[i], 0);
    (void)c.shared->clear_queue_mode(queues[i], fwshared::kQueueRingReset);
  }
  (void)c.shared->set_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);
  regs_.write(r.rb_wptr, regs_.read(v2::kUvdScratch2) & kWptrMask);
  (void)c.shared->clear_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset);
  // 5: unstalled, then the engine powered up again.
  regs_.clear_bits(v2::kUvdPowerStatus, kStallDpg);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_paused_ = true;   // the request stands and the rings are programmed: unpause is what undoes it
  if (!wait_soc15(regs_, time_, v2::kUvdPowerStatus, kPowerState, kPowerOn)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::PowerTimeout;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoVcn::set_decode_wptr(VcnModel model, uint32_t wptr) {
  const VcnRegs* r = regs_for(model);
  if (r == nullptr) [[unlikely]] return EngineStatus::Unsupported;
  regs_.clear_fault();
  if (dpg_active_) regs_.write(model == VcnModel::Vcn10 ? v1::kUvdScratch2 : v2::kUvdScratch2, (wptr & kWptrMask) | kScratch2Valid);
  regs_.write(r->rb_wptr, wptr & kWptrMask);
  return finish();
}

EngineStatus AmdVideoVcn::stop_dpg(const AmdVideoVcnConfig& c) {
  // 15.4 with DPG: unpaused, gated by the firmware, every ring drained, then dynamic mode off. A wait that runs out refuses the stop
  // with Busy and leaves DPG on (the caller resets the GPU), the way the non-DPG stop of VCN 2.0 refuses.
  const VcnRegs& r = kRegs20;
  const EngineStatus unpaused = pause_dpg(c, false);
  if (unpaused != EngineStatus::Ok) [[unlikely]] return unpaused;
  regs_.clear_fault();
  if (!wait_soc15(regs_, time_, v2::kUvdPowerStatus, kPowerState, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t wptr = regs_.read(r.enc_wptr[i]);
    if (!wait_soc15(regs_, time_, r.enc_rptr[i], 0xFFFFFFFFu, wptr)) [[unlikely]]
      return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  }
  const uint32_t decode_wptr = regs_.read(r.rb_wptr) & kWptrMask;
  if (!wait_soc15(regs_, time_, r.rb_rptr, 0xFFFFFFFFu, decode_wptr)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  if (!wait_soc15(regs_, time_, v2::kUvdPowerStatus, kPowerState, kPowerTilesOff)) [[unlikely]]
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Busy;
  regs_.clear_bits(v2::kUvdPowerStatus, kPgMode);
  (void)regs_.read(r.status);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  dpg_active_ = false;
  return EngineStatus::Ok;
}

}  // namespace hardware::amd_video
