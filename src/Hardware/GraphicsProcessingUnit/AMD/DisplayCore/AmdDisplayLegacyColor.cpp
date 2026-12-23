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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLegacyColor.hpp"

namespace hardware::amd_display {

namespace {

using F = AmdDisplayField;
using R = AmdDisplayReg;
using S = AmdDisplayStatus;
using B = AmdDisplayLegacyPwlBlock;

constexpr uint32_t kAllChannels = 7;          // write mask: blue, green, red
constexpr uint32_t kMemPowerTimeoutUs = 5;    // 1 us x 5 (Sequences 4.1; 11.2 gives no limit)
// The curve programs hold red, green, blue; the per-channel registers of a bank run B, G, R.
constexpr uint32_t kRegisterChannel[3] = {2, 1, 0};
// CM_IGAM_DGAM_CONFIG_STATUS (DCN 1.0) and CM_DGAM_CONFIG_STATUS (DCN 2.x) for "RAM B in use" (status file: from the reference).
constexpr uint32_t kDcn1DgamStatusRamB = 10;
constexpr uint32_t kDcn2DgamStatusRamB = 4;
// CM_BLNDGAM_CONFIG_STATUS / MPCC_OGAM_CONFIG_STATUS: 0 bypass, 1 RAM A, 2 RAM B.
constexpr uint32_t kStatusRamB = 2;

// The registers and fields of one block with the DCN 1.0/2.x shape (the bank layout constants are generated: kAmdLegacyPwl*).
struct Block {
  R mode_reg;
  F mode;
  uint32_t ram_a_mode;     // the mode value of RAM A; RAM B is the next one
  R write_reg;
  F write_mask, write_sel;
  F index, data;
  R start, slope, end1, end2, region;
  F start_x, start_segment, slope_value, end_x, end_slope, end_base, r0_offset, r0_segments, r1_offset, r1_segments;
  F power_force, power_state;
};

constexpr Block kBlocks[] = {
    {R::DgamControl, F::DgamControl_CmDgamLutMode, 3, R::DgamLutWriteEnMask, F::DgamLutWriteEnMask_CmDgamLutWriteEnMask,
     F::DgamLutWriteEnMask_CmDgamLutWriteSel, F::DgamLutIndex_CmDgamLutIndex, F::DgamLutData_CmDgamLutData, R::DgamStartCntl,
     R::DgamSlopeCntl, R::DgamEndCntl1, R::DgamEndCntl2, R::DgamRegion, F::DgamStartCntl_CmDgamRamaExpRegionStartB,
     F::DgamStartCntl_CmDgamRamaExpRegionStartSegmentB, F::DgamSlopeCntl_CmDgamRamaExpRegionLinearSlopeB,
     F::DgamEndCntl1_CmDgamRamaExpRegionEndB, F::DgamEndCntl2_CmDgamRamaExpRegionEndSlopeB, F::DgamEndCntl2_CmDgamRamaExpRegionEndBaseB,
     F::DgamRegion_CmDgamRamaExpRegion0LutOffset, F::DgamRegion_CmDgamRamaExpRegion0NumSegments,
     F::DgamRegion_CmDgamRamaExpRegion1LutOffset, F::DgamRegion_CmDgamRamaExpRegion1NumSegments, F::CmMemPwrCtrl_SharedMemPwrForce,
     F::CmMemPwrStatus_SharedMemPwrState},
    {R::RgamControl, F::RgamControl_CmRgamLutMode, 3, R::RgamLutWriteEnMask, F::RgamLutWriteEnMask_CmRgamLutWriteEnMask,
     F::RgamLutWriteEnMask_CmRgamLutWriteSel, F::RgamLutIndex_CmRgamLutIndex, F::RgamLutData_CmRgamLutData, R::RgamStartCntl,
     R::RgamSlopeCntl, R::RgamEndCntl1, R::RgamEndCntl2, R::RgamRegion, F::RgamStartCntl_CmRgamRamaExpRegionStartB,
     F::RgamStartCntl_CmRgamRamaExpRegionStartSegmentB, F::RgamSlopeCntl_CmRgamRamaExpRegionLinearSlopeB,
     F::RgamEndCntl1_CmRgamRamaExpRegionEndB, F::RgamEndCntl2_CmRgamRamaExpRegionEndSlopeB, F::RgamEndCntl2_CmRgamRamaExpRegionEndBaseB,
     F::RgamRegion_CmRgamRamaExpRegion0LutOffset, F::RgamRegion_CmRgamRamaExpRegion0NumSegments,
     F::RgamRegion_CmRgamRamaExpRegion1LutOffset, F::RgamRegion_CmRgamRamaExpRegion1NumSegments, F::CmMemPwrCtrl_RgamMemPwrForce,
     F::CmMemPwrStatus_RgamMemPwrState},
    {R::BlndgamControl, F::BlndgamControl_CmBlndgamLutMode, 1, R::BlndgamLutWriteEnMask, F::BlndgamLutWriteEnMask_CmBlndgamLutWriteEnMask,
     F::BlndgamLutWriteEnMask_CmBlndgamLutWriteSel, F::BlndgamLutIndex_CmBlndgamLutIndex, F::BlndgamLutData_CmBlndgamLutData,
     R::BlndgamStartCntl, R::BlndgamSlopeCntl, R::BlndgamEndCntl1, R::BlndgamEndCntl2, R::BlndgamRegion,
     F::BlndgamStartCntl_CmBlndgamRamaExpRegionStartB, F::BlndgamStartCntl_CmBlndgamRamaExpRegionStartSegmentB,
     F::BlndgamSlopeCntl_CmBlndgamRamaExpRegionLinearSlopeB, F::BlndgamEndCntl1_CmBlndgamRamaExpRegionEndB,
     F::BlndgamEndCntl2_CmBlndgamRamaExpRegionEndSlopeB, F::BlndgamEndCntl2_CmBlndgamRamaExpRegionEndBaseB,
     F::BlndgamRegion_CmBlndgamRamaExpRegion0LutOffset, F::BlndgamRegion_CmBlndgamRamaExpRegion0NumSegments,
     F::BlndgamRegion_CmBlndgamRamaExpRegion1LutOffset, F::BlndgamRegion_CmBlndgamRamaExpRegion1NumSegments,
     F::CmMemPwrCtrl_BlndgamMemPwrForce, F::CmMemPwrStatus_BlndgamMemPwrState},
    {R::OgamMode, F::OgamMode_MpccOgamMode, 1, R::OgamLutRamControl, F::OgamLutRamControl_MpccOgamLutWriteEnMask,
     F::OgamLutRamControl_MpccOgamLutRamSel, F::OgamLutIndex_MpccOgamLutIndex, F::OgamLutData_MpccOgamLutData, R::OgamStartCntl,
     R::OgamSlopeCntl, R::OgamEndCntl1, R::OgamEndCntl2, R::OgamRegion, F::OgamStartCntl_MpccOgamRamaExpRegionStartB,
     F::OgamStartCntl_MpccOgamRamaExpRegionStartSegmentB, F::OgamSlopeCntl_MpccOgamRamaExpRegionLinearSlopeB,
     F::OgamEndCntl1_MpccOgamRamaExpRegionEndB, F::OgamEndCntl2_MpccOgamRamaExpRegionEndSlopeB, F::OgamEndCntl2_MpccOgamRamaExpRegionEndBaseB,
     F::OgamRegion_MpccOgamRamaExpRegion0LutOffset, F::OgamRegion_MpccOgamRamaExpRegion0NumSegments,
     F::OgamRegion_MpccOgamRamaExpRegion1LutOffset, F::OgamRegion_MpccOgamRamaExpRegion1NumSegments, F::MpccMemPwrCtrl_MpccOgamMemPwrForce,
     F::MpccMemPwrCtrl_MpccOgamMemPwrState},
};
static_assert(sizeof(kBlocks) / sizeof(kBlocks[0]) == uint32_t(B::Count));
static_assert(sizeof(kAmdLegacyPwlPairs) / sizeof(kAmdLegacyPwlPairs[0]) == uint32_t(B::Count));

bool version_has(const AmdDisplayRegisterMap& map, R reg) { return uint32_t(reg) < kAmdDisplayRegisterCount && map.instance_count(reg) > 0; }
bool is_dpp(B block) { return block != B::Ogam; }

}  // namespace

bool AmdDisplayLegacyColor::has(AmdDisplayField f) const { return uint32_t(f) < kAmdDisplayFieldCount && map_.has_field(f); }

bool AmdDisplayLegacyColor::supported(AmdDisplayLegacyPwlBlock block) const {
  if (uint32_t(block) >= uint32_t(B::Count)) [[unlikely]] return false;
  const Block& d = kBlocks[uint32_t(block)];
  // The older shape: a write-enable register with the bank's write select and SLOPE_CNTL (DCN 3 has LUT_CONTROL and START_SLOPE_CNTL).
  return version_has(map_, d.write_reg) && version_has(map_, d.slope) && has(d.write_sel) && has(d.mode);
}

AmdDisplayStatus AmdDisplayLegacyColor::laid(AmdDisplayReg anchor, uint32_t instance, uint32_t dwords, AmdDisplayReg shape,
                                             const AmdFieldValue* fields, uint32_t count) {
  uint32_t value = 0;
  if (!map_.compose(shape, fields, count, &value)) [[unlikely]] return S::MissingRegister;
  return map_.write_laid_out(anchor, instance, dwords, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayLegacyColor::bank_in_use(AmdDisplayLegacyPwlBlock block, uint32_t instance, bool* ram, uint32_t* bank) {
  if (!supported(block)) [[unlikely]] return S::NotSupported;
  const Block& d = kBlocks[uint32_t(block)];
  uint32_t value = 0;
  switch (block) {
    case B::Dgam:
      // DCN 1.0 reports the degamma RAM through CM_IGAM_LUT_RW_CONTROL (9 = A, 10 = B), DCN 2.x through CM_DGAM_CONFIG_STATUS (3, 4).
      if (has(F::IgamLutRwControl_CmIgamDgamConfigStatus)) {
        if (!map_.read_field(F::IgamLutRwControl_CmIgamDgamConfigStatus, instance, &value)) [[unlikely]] return S::MissingRegister;
        *ram = value == kDcn1DgamStatusRamB - 1 || value == kDcn1DgamStatusRamB;
        *bank = value == kDcn1DgamStatusRamB ? 1u : 0u;
        return S::Ok;
      }
      if (!map_.read_field(F::DgamLutWriteEnMask_CmDgamConfigStatus, instance, &value)) [[unlikely]] return S::MissingRegister;
      *ram = value == kDcn2DgamStatusRamB - 1 || value == kDcn2DgamStatusRamB;
      *bank = value == kDcn2DgamStatusRamB ? 1u : 0u;
      return S::Ok;
    case B::Rgam:
      // The regamma's status codes are not documented: the mode last programmed tells the bank (3 = A, 4 = B).
      if (!map_.read_field(d.mode, instance, &value)) [[unlikely]] return S::MissingRegister;
      *ram = value == d.ram_a_mode || value == d.ram_a_mode + 1;
      *bank = value == d.ram_a_mode + 1 ? 1u : 0u;
      return S::Ok;
    case B::Blndgam:
    case B::Ogam: {
      const F status = block == B::Blndgam ? F::BlndgamLutWriteEnMask_CmBlndgamConfigStatus : F::OgamLutRamControl_MpccOgamConfigStatus;
      if (!map_.read_field(status, instance, &value)) [[unlikely]] return S::MissingRegister;
      *ram = value == kStatusRamB - 1 || value == kStatusRamB;
      *bank = value == kStatusRamB ? 1u : 0u;
      return S::Ok;
    }
    case B::Count:
      break;
  }
  return S::BadArgument;
}

AmdDisplayStatus AmdDisplayLegacyColor::next_bank(AmdDisplayLegacyPwlBlock block, uint32_t instance, uint32_t* bank) {
  bool ram = false;
  uint32_t current = 0;
  const S status = bank_in_use(block, instance, &ram, &current);
  if (status != S::Ok) [[unlikely]] return status;
  // The bank not in use. From bypass or a built-in curve the regamma takes A and the others B (the reference's choices; either is free).
  *bank = ram ? 1u - current : (block == B::Rgam ? 0u : 1u);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayLegacyColor::write_bank(AmdDisplayLegacyPwlBlock block, uint32_t instance, uint32_t bank,
                                                   const AmdDisplayLegacyPwlProgram& program) {
  const Block& d = kBlocks[uint32_t(block)];
  const uint32_t pairs = kAmdLegacyPwlPairs[uint32_t(block)];
  const uint32_t bank_dwords = bank * (kAmdLegacyPwlRegion + pairs);
  S status = S::Ok;
  for (uint32_t c = 0; c < 3 && status == S::Ok; ++c) {
    const uint32_t channel = kRegisterChannel[c];
    const AmdFieldValue start[] = {{d.start_x, program.start_x[c]}, {d.start_segment, 0}};
    const AmdFieldValue slope[] = {{d.slope_value, program.start_slope[c]}};
    const AmdFieldValue end1[] = {{d.end_x, program.end_x[c]}};
    const AmdFieldValue end2[] = {{d.end_slope, program.end_slope[c]}, {d.end_base, program.end_base[c]}};
    status = laid(d.start, instance, bank_dwords + channel, d.start, start, 2);
    if (status == S::Ok) status = laid(d.start, instance, bank_dwords + kAmdLegacyPwlSlope + channel, d.slope, slope, 1);
    if (status == S::Ok) {
      status = laid(d.start, instance, bank_dwords + kAmdLegacyPwlEnd1 + channel * kAmdLegacyPwlEndStride, d.end1, end1, 1);
    }
    if (status == S::Ok) {
      status = laid(d.start, instance, bank_dwords + kAmdLegacyPwlEnd2 + channel * kAmdLegacyPwlEndStride, d.end2, end2, 2);
    }
  }
  // Every region pair of the bank; the pairs past the program's regions are written 0.
  for (uint32_t k = 0; k < pairs && status == S::Ok; ++k) {
    const AmdFieldValue region[] = {{d.r0_offset, program.region_offset[2 * k]}, {d.r0_segments, program.region_segments[2 * k]},
                                    {d.r1_offset, program.region_offset[2 * k + 1]}, {d.r1_segments, program.region_segments[2 * k + 1]}};
    status = laid(d.start, instance, bank_dwords + kAmdLegacyPwlRegion + k, d.region, region, 4);
  }
  return status;
}

AmdDisplayStatus AmdDisplayLegacyColor::load(AmdDisplayLegacyPwlBlock block, uint32_t instance, const AmdDisplayLegacyPwlProgram& program,
                                             uint32_t* bank) {
  if (uint32_t(block) >= uint32_t(B::Count)) [[unlikely]] return S::BadArgument;
  if (!supported(block)) [[unlikely]] return S::NotSupported;
  const Block& d = kBlocks[uint32_t(block)];
  if (!map_.has(d.start, instance) || !map_.has(d.write_reg, instance) || !map_.has(d.mode_reg, instance)) [[unlikely]] {
    return S::MissingRegister;
  }
  // Check the whole program against this version's fields before writing anything.
  const uint32_t pairs = kAmdLegacyPwlPairs[uint32_t(block)];
  if (program.points < 2 || program.points > kAmdPwlMaxPoints || program.regions > 2 * pairs || program.regions > kAmdPwlMaxRegions ||
      !amd_fits(map_, d.index, program.points - 1u)) [[unlikely]] {
    return S::BadArgument;
  }
  for (uint32_t r = 0; r < kAmdPwlMaxRegions; ++r) {
    if (r >= 2 * pairs && (program.region_offset[r] != 0 || program.region_segments[r] != 0)) [[unlikely]] return S::BadArgument;
    const bool even = (r & 1) == 0;
    if (r < 2 * pairs && (!amd_fits(map_, even ? d.r0_offset : d.r1_offset, program.region_offset[r]) ||
                          (program.region_segments[r] != 0 && !amd_fits(map_, even ? d.r0_segments : d.r1_segments,
                                                                        program.region_segments[r])))) [[unlikely]] {
      return S::BadArgument;
    }
  }
  for (uint32_t c = 0; c < 3; ++c) {
    if (!amd_fits(map_, d.start_x, program.start_x[c]) || !amd_fits(map_, d.slope_value, program.start_slope[c]) ||
        !amd_fits(map_, d.end_x, program.end_x[c]) || !amd_fits(map_, d.end_slope, program.end_slope[c]) ||
        !amd_fits(map_, d.end_base, program.end_base[c])) [[unlikely]] {
      return S::BadArgument;
    }
    for (uint32_t i = 0; i < program.points; ++i) {
      if (!amd_fits(map_, d.data, program.base[c][i]) || !amd_fits(map_, d.data, program.delta[c][i])) [[unlikely]] return S::BadArgument;
    }
  }

  uint32_t next = 0;
  S status = next_bank(block, instance, &next);
  if (status != S::Ok) [[unlikely]] return status;
  // 11.2: power the LUT memory first (FORCE = 0, then STATE = 0).
  if (has(d.power_force)) {
    status = amd_update_field(map_, d.power_force, instance, 0);
    if (status == S::Ok && has(d.power_state)) status = amd_poll(map_, d.power_state, instance, 0, time_, kMemPowerTimeoutUs, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (is_dpp(block)) {
    // The DPP's colour block out of bypass (CM_BYPASS_EN on DCN 1.0, CM_BYPASS on DCN 2.x).
    const F bypass = has(F::CmControl_CmBypass) ? F::CmControl_CmBypass : F::CmControl_CmBypassEn;
    if (has(bypass) && (status = amd_update_field(map_, bypass, instance, 0)) != S::Ok) [[unlikely]] return status;
  }
  // DCN 1.0: the degamma RAM is written by the host path, so the IGAM host access is turned off first.
  if (block == B::Dgam && has(F::IgamLutRwControl_CmIgamLutHostEn)) {
    if ((status = amd_update_field(map_, F::IgamLutRwControl_CmIgamLutHostEn, instance, 0)) != S::Ok) [[unlikely]] return status;
  }
  // Write mask 7 and the bank; DCN 2.x DGAM's "base only" mode off, since every point carries its delta.
  if (block == B::Dgam && has(F::DgamLutWriteEnMask_CmDgamWriteLutBaseOnly)) {
    const AmdFieldValue control[] = {{d.write_mask, kAllChannels}, {d.write_sel, next}, {F::DgamLutWriteEnMask_CmDgamWriteLutBaseOnly, 0}};
    status = amd_update(map_, d.write_reg, instance, control);
  } else {
    const AmdFieldValue control[] = {{d.write_mask, kAllChannels}, {d.write_sel, next}};
    status = amd_update(map_, d.write_reg, instance, control);
  }
  if (status == S::Ok) status = amd_update_field(map_, d.index, instance, 0);
  if (status == S::Ok) status = write_bank(block, instance, next, program);
  if (status != S::Ok) [[unlikely]] return status;

  // The points: base of red, green, blue, then their deltas (the data port advances on every write).
  const driver::RegisterField data = map_.field(d.data);
  const R data_reg = kAmdDisplayFieldRegister[uint32_t(d.data)];
  for (uint32_t i = 0; i < program.points; ++i) {
    const uint32_t words[6] = {program.base[0][i],  program.base[1][i],  program.base[2][i],
                               program.delta[0][i], program.delta[1][i], program.delta[2][i]};
    for (const uint32_t word : words) {
      if (!map_.write(data_reg, instance, data.place(word))) [[unlikely]] return S::MissingRegister;
    }
  }
  *bank = next;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayLegacyColor::select(AmdDisplayLegacyPwlBlock block, uint32_t instance, uint32_t bank) {
  if (uint32_t(block) >= uint32_t(B::Count) || bank > 1) [[unlikely]] return S::BadArgument;
  if (!supported(block)) [[unlikely]] return S::NotSupported;
  const Block& d = kBlocks[uint32_t(block)];
  return amd_update_field(map_, d.mode, instance, d.ram_a_mode + bank);
}

AmdDisplayStatus AmdDisplayLegacyColor::program(AmdDisplayLegacyPwlBlock block, uint32_t instance, const AmdDisplayLegacyPwlProgram& program) {
  uint32_t bank = 0;
  const S status = load(block, instance, program, &bank);
  if (status != S::Ok) [[unlikely]] return status;
  return select(block, instance, bank);
}

AmdDisplayStatus AmdDisplayLegacyColor::set_builtin(AmdDisplayLegacyPwlBlock block, uint32_t instance, AmdDisplayBuiltinCurve curve) {
  if (uint32_t(block) >= uint32_t(B::Count) || uint32_t(curve) > uint32_t(AmdDisplayBuiltinCurve::Xvycc)) [[unlikely]] return S::BadArgument;
  if (!supported(block)) [[unlikely]] return S::NotSupported;
  const bool rom = block == B::Dgam || block == B::Rgam;
  if (!rom && curve != AmdDisplayBuiltinCurve::Bypass) [[unlikely]] return S::NotSupported;
  const Block& d = kBlocks[uint32_t(block)];
  if (!map_.has(d.mode_reg, instance)) [[unlikely]] return S::MissingRegister;
  if (curve != AmdDisplayBuiltinCurve::Bypass && is_dpp(block)) {
    const F bypass = has(F::CmControl_CmBypass) ? F::CmControl_CmBypass : F::CmControl_CmBypassEn;
    if (has(bypass)) {
      const S status = amd_update_field(map_, bypass, instance, 0);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  return amd_update_field(map_, d.mode, instance, uint32_t(curve));
}

AmdDisplayStatus AmdDisplayLegacyColor::set_bias_and_scale(uint32_t dpp, const uint16_t (&bias)[3], const uint16_t (&scale)[3]) {
  if (!version_has(map_, R::CmBnsValuesR)) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::CmBnsValuesR, dpp) || !map_.has(R::CmBnsValuesG, dpp) || !map_.has(R::CmBnsValuesB, dpp)) [[unlikely]] {
    return S::MissingRegister;
  }
  const AmdFieldValue red[] = {{F::CmBnsValuesR_CmBnsBiasR, bias[0]}, {F::CmBnsValuesR_CmBnsScaleR, scale[0]}};
  const AmdFieldValue green[] = {{F::CmBnsValuesG_CmBnsBiasG, bias[1]}, {F::CmBnsValuesG_CmBnsScaleG, scale[1]}};
  const AmdFieldValue blue[] = {{F::CmBnsValuesB_CmBnsBiasB, bias[2]}, {F::CmBnsValuesB_CmBnsScaleB, scale[2]}};
  S status = amd_update(map_, R::CmBnsValuesR, dpp, red);
  if (status == S::Ok) status = amd_update(map_, R::CmBnsValuesG, dpp, green);
  if (status == S::Ok) status = amd_update(map_, R::CmBnsValuesB, dpp, blue);
  return status;
}

}  // namespace hardware::amd_display
