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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayMpc.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint64_t kIdlePollUs = 1, kIdleTimeoutUs = 100'000;
constexpr uint32_t kModeTopOnly = 1, kModeBlend = 3;   // MPCC_MODE: 1 top layer pass-through, 3 top/bottom blend
constexpr uint32_t kFlowControlCount0 = 0x80;          // 7.3 step 7 (DCN 2.0.1)

}  // namespace

AmdDisplayStatus AmdDisplayMpc::init() {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const uint32_t mpccs = registers_.instance_count(R::MpccTopSel);
  const uint32_t outs = registers_.instance_count(R::MpcOutMux);
  if (mpccs == 0 || outs == 0) [[unlikely]] return S::MissingRegister;
  for (uint32_t m = 0; m < mpccs; ++m) {
    if (!registers_.has(R::MpccTopSel, m)) continue;   // an instance the version leaves out
    const AmdDisplayField selectors[4] = {Fd::MpccTopSel_MpccTopSel, Fd::MpccBotSel_MpccBotSel, Fd::MpccOppId_MpccOppId,
                                          Fd::MpccUpdateLockSel_MpccUpdateLockSel};
    for (const AmdDisplayField f : selectors) {
      const S status = amd_update_field(registers_, f, m, kAmdMpcNone);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  for (uint32_t o = 0; o < outs; ++o) {
    if (!registers_.has(R::MpcOutMux, o)) continue;
    const S status = amd_update_field(registers_, Fd::MpcOutMux_MpcOutMux, o, kAmdMpcNone);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayMpc::tree(uint32_t opp, ArrayView<uint8_t> out, uint32_t* count) {
  *count = 0;
  uint32_t node = kAmdMpcNone;
  if (!read_sel(Fd::MpcOutMux_MpcOutMux, opp, &node)) [[unlikely]] return S::MissingRegister;
  const uint32_t mpccs = registers_.instance_count(R::MpccTopSel);
  // A chain longer than the number of MPCCs is a loop (corrupt or foreign state): refuse it instead of walking forever.
  for (uint32_t steps = 0; node != kAmdMpcNone; ++steps) {
    if (steps >= mpccs || node >= mpccs) [[unlikely]] return S::Failed;
    if (*count >= out.size()) [[unlikely]] return S::BadArgument;
    out[*count] = uint8_t(node);
    ++*count;
    if (!read_sel(Fd::MpccBotSel_MpccBotSel, node, &node)) [[unlikely]] return S::MissingRegister;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayMpc::find_above(uint32_t opp, uint32_t target, uint32_t* above, bool* is_mux) {
  uint32_t node = kAmdMpcNone;
  if (!read_sel(Fd::MpcOutMux_MpcOutMux, opp, &node)) [[unlikely]] return S::MissingRegister;
  if (node == target) {
    *above = kAmdMpcNone;
    *is_mux = true;
    return S::Ok;
  }
  const uint32_t mpccs = registers_.instance_count(R::MpccTopSel);
  for (uint32_t steps = 0; node != kAmdMpcNone; ++steps) {
    if (steps >= mpccs || node >= mpccs) [[unlikely]] return S::Failed;
    uint32_t next = kAmdMpcNone;
    if (!read_sel(Fd::MpccBotSel_MpccBotSel, node, &next)) [[unlikely]] return S::MissingRegister;
    if (next == target) {
      *above = node;
      *is_mux = false;
      return S::Ok;
    }
    node = next;
  }
  return S::BadArgument;   // not in this tree
}

AmdDisplayStatus AmdDisplayMpc::insert(uint32_t mpcc, uint32_t dpp, uint32_t opp, uint32_t otg, uint32_t below) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const uint32_t mpccs = registers_.instance_count(R::MpccTopSel);
  if (mpcc >= mpccs || mpcc == below || dpp >= kAmdMpcNone || otg >= kAmdMpcNone) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::MpccTopSel, mpcc) || !registers_.has(R::MpcOutMux, opp)) [[unlikely]] return S::MissingRegister;
  uint32_t current = 0;
  if (!read_sel(Fd::MpccOppId_MpccOppId, mpcc, &current)) [[unlikely]] return S::MissingRegister;
  if (current != kAmdMpcNone) [[unlikely]] return S::BadArgument;   // already in a tree

  // Where the new MPCC goes: above `below` (whose parent, or the mux, will point at it), or at the bottom (under the current bottom).
  uint32_t above = kAmdMpcNone;
  bool is_mux = true;
  S status = S::Ok;
  if (below != kAmdMpcNone) {
    if ((status = find_above(opp, below, &above, &is_mux)) != S::Ok) [[unlikely]] return status;
  } else {
    uint8_t chain[16] = {};
    uint32_t count = 0;
    if ((status = tree(opp, ArrayView<uint8_t>(chain, sizeof(chain)), &count)) != S::Ok) [[unlikely]] return status;
    if (count != 0) {
      above = chain[count - 1];
      is_mux = false;
    }
  }

  // Steps 1 and 2.
  if ((status = amd_update_field(registers_, Fd::MpccBotSel_MpccBotSel, mpcc, below)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::MpccControl_MpccMode, mpcc, below != kAmdMpcNone ? kModeBlend : kModeTopOnly)) != S::Ok)
      [[unlikely]]
    return status;
  if ((status = amd_update_field(registers_, Fd::MpccTopSel_MpccTopSel, mpcc, dpp)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::MpccOppId_MpccOppId, mpcc, opp)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::MpccUpdateLockSel_MpccUpdateLockSel, mpcc, otg)) != S::Ok) [[unlikely]] return status;
  // Step 3.
  if (is_mux) return amd_update_field(registers_, Fd::MpcOutMux_MpcOutMux, opp, mpcc);
  if ((status = amd_update_field(registers_, Fd::MpccBotSel_MpccBotSel, above, mpcc)) != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::MpccControl_MpccMode, above, kModeBlend);
}

AmdDisplayStatus AmdDisplayMpc::remove(uint32_t mpcc, uint32_t opp) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (mpcc >= registers_.instance_count(R::MpccTopSel)) [[unlikely]] return S::BadArgument;
  uint32_t above = kAmdMpcNone;
  bool is_mux = false;
  S status = find_above(opp, mpcc, &above, &is_mux);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t next = kAmdMpcNone;
  if (!read_sel(Fd::MpccBotSel_MpccBotSel, mpcc, &next)) [[unlikely]] return S::MissingRegister;
  if (is_mux) {
    status = amd_update_field(registers_, Fd::MpcOutMux_MpcOutMux, opp, next);
  } else {
    status = amd_update_field(registers_, Fd::MpccBotSel_MpccBotSel, above, next);
    if (status == S::Ok && next == kAmdMpcNone) status = amd_update_field(registers_, Fd::MpccControl_MpccMode, above, kModeTopOnly);
  }
  if (status != S::Ok) [[unlikely]] return status;
  const AmdDisplayField selectors[4] = {Fd::MpccTopSel_MpccTopSel, Fd::MpccBotSel_MpccBotSel, Fd::MpccOppId_MpccOppId,
                                        Fd::MpccUpdateLockSel_MpccUpdateLockSel};
  for (const AmdDisplayField f : selectors) {
    if ((status = amd_update_field(registers_, f, mpcc, kAmdMpcNone)) != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayMpc::set_blend(uint32_t mpcc, const AmdDisplayBlend& b) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (b.alpha_mode > 2 || b.global_alpha > 0xFF || b.global_gain > 0xFF) [[unlikely]] return S::BadArgument;
  AmdFieldValue control[7] = {{Fd::MpccControl_MpccAlphaBlndMode, b.alpha_mode},
                              {Fd::MpccControl_MpccAlphaMultipliedMode, b.premultiplied ? 1u : 0u},
                              {Fd::MpccControl_MpccBlndActiveOverlapOnly, b.overlap_only ? 1u : 0u},
                              {Fd::MpccControl_MpccGlobalAlpha, b.global_alpha},
                              {Fd::MpccControl_MpccGlobalGain, b.global_gain},
                              {Fd::MpccControl_MpccBotGainMode, b.bottom_gain_mode}};
  uint32_t count = 6;
  if (group_ != G::Dcn1) {
    if (!amd_fits(registers_, Fd::MpccControl_MpccBgBpc, b.background_bpc)) [[unlikely]] return S::BadArgument;
    control[count++] = {Fd::MpccControl_MpccBgBpc, b.background_bpc};
  }
  if (!amd_fits(registers_, Fd::MpccControl_MpccBotGainMode, b.bottom_gain_mode)) [[unlikely]] return S::BadArgument;
  if (!registers_.update(R::MpccControl, mpcc, control, count)) [[unlikely]] return S::MissingRegister;
  if (!b.program_gains) return S::Ok;
  if (group_ == G::Dcn1) [[unlikely]] return S::NotSupported;
  if (!amd_fits(registers_, Fd::MpccTopGain_MpccTopGain, b.top_gain) || !amd_fits(registers_, Fd::MpccBotGainInside_MpccBotGainInside, b.bottom_gain_inside) ||
      !amd_fits(registers_, Fd::MpccBotGainOutside_MpccBotGainOutside, b.bottom_gain_outside)) [[unlikely]]
    return registers_.has_field(Fd::MpccTopGain_MpccTopGain) ? S::BadArgument : S::MissingRegister;
  S status = amd_update_field(registers_, Fd::MpccTopGain_MpccTopGain, mpcc, b.top_gain);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::MpccBotGainInside_MpccBotGainInside, mpcc, b.bottom_gain_inside);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::MpccBotGainOutside_MpccBotGainOutside, mpcc, b.bottom_gain_outside);
  return status;
}

AmdDisplayStatus AmdDisplayMpc::set_background(uint32_t mpcc, uint16_t r_cr, uint16_t g_y, uint16_t b_cb) {
  if (r_cr > 0x3FF || g_y > 0x3FF || b_cb > 0x3FF) [[unlikely]] return S::BadArgument;
  S status = amd_update_field(registers_, Fd::MpccBgRCr_MpccBgRCr, mpcc, uint32_t(r_cr) << 2);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::MpccBgGY_MpccBgGY, mpcc, uint32_t(g_y) << 2);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::MpccBgBCb_MpccBgBCb, mpcc, uint32_t(b_cb) << 2);
  return status;
}

AmdDisplayStatus AmdDisplayMpc::wait_idle(uint32_t mpcc) {
  S status = amd_poll(registers_, Fd::MpccStatus_MpccIdle, mpcc, 1, time_, kIdleTimeoutUs, kIdlePollUs);
  if (status != S::Ok) [[unlikely]] return status;
  if (group_ == G::Dcn1 || !registers_.has_field(Fd::MpccStatus_MpccDisabled)) return S::Ok;
  return amd_poll(registers_, Fd::MpccStatus_MpccDisabled, mpcc, 1, time_, kIdleTimeoutUs, kIdlePollUs);
}

AmdDisplayStatus AmdDisplayMpc::set_output_depth(uint32_t opp, uint32_t bits) {
  uint32_t mode = 0;
  switch (bits) {
    case 6: mode = 1; break;
    case 8: mode = 2; break;
    case 9: mode = 3; break;
    case 10: mode = 4; break;
    case 11: mode = 5; break;
    case 12: mode = 6; break;
    default: return S::BadArgument;
  }
  return amd_update_field(registers_, Fd::MpcOutDenormControl_MpcOutDenormMode, opp, mode);
}

AmdDisplayStatus AmdDisplayMpc::set_output_rate(uint32_t opp, bool two_pixels_per_clock, uint32_t h_blank, uint32_t odm_segments) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (odm_segments == 0 || odm_segments > 4) [[unlikely]] return S::BadArgument;
  if (amd_dcn_at_least_30(group_)) {
    return amd_update(registers_, R::MpcOutMux, opp, {{Fd::MpcOutMux_MpcOutRateControlDisable, 1}, {Fd::MpcOutMux_MpcOutRateControl, 0}});
  }
  if (version_ != AmdDisplayVersion::Dcn201) return S::Ok;   // DCN 1.x and the other 2.x MPCs have no rate control (section 16)
  uint32_t count1 = h_blank;
  if (two_pixels_per_clock || odm_segments > 1) count1 /= 2;
  if (odm_segments == 4) count1 /= 2;
  if (!amd_fits(registers_, Fd::MpcOutMux_MpcOutFlowControlCount1, count1)) [[unlikely]]
    return registers_.has_field(Fd::MpcOutMux_MpcOutFlowControlCount1) ? S::BadArgument : S::MissingRegister;
  return amd_update(registers_, R::MpcOutMux, opp,
                    {{Fd::MpcOutMux_MpcOutRateControlDisable, 0},
                     {Fd::MpcOutMux_MpcOutRateControl, two_pixels_per_clock || odm_segments > 1 ? 1u : 0u},
                     {Fd::MpcOutMux_MpcOutFlowControlMode, 0},
                     {Fd::MpcOutMux_MpcOutFlowControlCount0, kFlowControlCount0},
                     {Fd::MpcOutMux_MpcOutFlowControlCount1, count1}});
}

}  // namespace hardware::amd_display
