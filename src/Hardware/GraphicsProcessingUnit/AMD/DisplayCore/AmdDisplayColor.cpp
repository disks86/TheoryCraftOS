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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColor.hpp"

namespace hardware::amd_display {

namespace {

using F = AmdDisplayField;
using R = AmdDisplayReg;
using S = AmdDisplayStatus;

constexpr uint32_t kNone = 0xF;           // an MPCC, HUBP or RMCM selector that selects nothing
constexpr uint32_t kRamMode = 2;          // CONTROL.MODE of a RAM curve
constexpr uint32_t kAllChannels = 7;      // LUT_WRITE_COLOR_MASK / WRITE_EN_MASK: blue, green, red
constexpr uint32_t kMaxLut3dEntries = 17u * 17u * 17u;
constexpr uint32_t kLowPowerMode = 3;     // the *_MEM_LOW_PWR_MODE value of Sequences 4.5
constexpr uint32_t kOcscFirstMode = 4;    // DCN 1.0 CM_OCSC_MODE: 4 = CM_OCSC coefficients, 5 = CM_COMB (status file: from the reference)

struct MemoryFields {
  F force, dis, state;
};
// In the order of AmdDisplayLutMemory.
constexpr MemoryFields kMemories[] = {
    {F::CmMemPwrCtrl_GamcorMemPwrForce, F::CmMemPwrCtrl_GamcorMemPwrDis, F::CmMemPwrStatus_GamcorMemPwrState},
    {F::CmMemPwrCtrl_BlndgamMemPwrForce, F::CmMemPwrCtrl_BlndgamMemPwrDis, F::CmMemPwrStatus_BlndgamMemPwrState},
    {F::CmMemPwrCtrl2_ShaperMemPwrForce, F::CmMemPwrCtrl2_ShaperMemPwrDis, F::CmMemPwrStatus2_ShaperMemPwrState},
    {F::CmMemPwrCtrl2_Hdr3dlutMemPwrForce, F::CmMemPwrCtrl2_Hdr3dlutMemPwrDis, F::CmMemPwrStatus2_Hdr3dlutMemPwrState},
    {F::MpccMemPwrCtrl_MpccOgamMemPwrForce, F::MpccMemPwrCtrl_MpccOgamMemPwrDis, F::MpccMemPwrCtrl_MpccOgamMemPwrState},
    {F::MpccMcmMemPwrCtrl_MpccMcmShaperMemPwrForce, F::MpccMcmMemPwrCtrl_MpccMcmShaperMemPwrDis, F::MpccMcmMemPwrCtrl_MpccMcmShaperMemPwrState},
    {F::MpccMcmMemPwrCtrl_MpccMcm3dlutMemPwrForce, F::MpccMcmMemPwrCtrl_MpccMcm3dlutMemPwrDis, F::MpccMcmMemPwrCtrl_MpccMcm3dlutMemPwrState},
    {F::MpccMcmMemPwrCtrl_MpccMcm1dlutMemPwrForce, F::MpccMcmMemPwrCtrl_MpccMcm1dlutMemPwrDis, F::MpccMcmMemPwrCtrl_MpccMcm1dlutMemPwrState},
    {F::RmcmMemPwrCtrl_MpcRmcmShaperMemPwrForce, F::RmcmMemPwrCtrl_MpcRmcmShaperMemPwrDis, F::RmcmMemPwrCtrl_MpcRmcmShaperMemPwrState},
    {F::RmcmMemPwrCtrl_MpcRmcm3dlutMemPwrForce, F::RmcmMemPwrCtrl_MpcRmcm3dlutMemPwrDis, F::RmcmMemPwrCtrl_MpcRmcm3dlutMemPwrState},
};
static_assert(sizeof(kMemories) / sizeof(kMemories[0]) == uint32_t(AmdDisplayLutMemory::Rmcm3dlut) + 1);
// AmdDisplayMatrixBlock follows MATRIX_BLOCKS of generate_registers.py; DppOcsc is its last row.
static_assert(uint32_t(AmdDisplayMatrixBlock::DppOcsc) + 1 == kAmdDisplayMatrixBlockCount);

constexpr AmdDisplayLutMemory kPwlMemory[] = {AmdDisplayLutMemory::Gamcor, AmdDisplayLutMemory::Blndgam, AmdDisplayLutMemory::Ogam,
                                              AmdDisplayLutMemory::Mcm1dlut};
constexpr AmdDisplayLutMemory kShaperMemory[] = {AmdDisplayLutMemory::DppShaper, AmdDisplayLutMemory::McmShaper,
                                                 AmdDisplayLutMemory::RmcmShaper};
constexpr AmdDisplayLutMemory k3dLutMemory[] = {AmdDisplayLutMemory::Dpp3dlut, AmdDisplayLutMemory::Mcm3dlut, AmdDisplayLutMemory::Rmcm3dlut};

// MPC_OUT_CSC_COEF_FORMAT has one bit per OPP, as separate fields.
constexpr F kOcscFormat[] = {F::MpcOutCscCoefFormat_MpcOcsc0CoefFormat, F::MpcOutCscCoefFormat_MpcOcsc1CoefFormat,
                             F::MpcOutCscCoefFormat_MpcOcsc2CoefFormat, F::MpcOutCscCoefFormat_MpcOcsc3CoefFormat,
                             F::MpcOutCscCoefFormat_MpcOcsc4CoefFormat, F::MpcOutCscCoefFormat_MpcOcsc5CoefFormat};

// The curve programs hold red, green, blue (AmdDisplayColorCurve's order); the per-channel registers of a bank run B, G, R.
constexpr uint32_t kRegisterChannel[3] = {2, 1, 0};

// The unit-wide "this version has the register at all" test that separates NotSupported from a bad instance.
bool version_has(const AmdDisplayRegisterMap& map, R reg) { return uint32_t(reg) < kAmdDisplayRegisterCount && map.instance_count(reg) > 0; }

}  // namespace

AmdDisplayStatus amd_display_matrix_from_s15_16(const int32_t (&values)[12], AmdDisplayColorMatrix* out) {
  for (uint32_t i = 0; i < 12; ++i) {
    // 15.16 to 2.13: divide by 8 rounding to nearest (an arithmetic shift of the value plus half).
    const int64_t rounded = (int64_t(values[i]) + 4) >> 3;
    if (rounded < -32768 || rounded > 32767) [[unlikely]] return S::BadArgument;
    out->c[i] = int16_t(rounded);
  }
  return S::Ok;
}

bool AmdDisplayColor::has(AmdDisplayField f) const { return uint32_t(f) < kAmdDisplayFieldCount && map_.has_field(f); }

AmdDisplayStatus AmdDisplayColor::write_fields(AmdDisplayReg anchor, uint32_t instance, uint32_t dwords, AmdDisplayReg shape,
                                               const AmdFieldValue* fields, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    if (!amd_fits(map_, fields[i].field, fields[i].value)) [[unlikely]] return has(fields[i].field) ? S::BadArgument : S::MissingRegister;
  }
  uint32_t value = 0;
  if (!map_.compose(shape, fields, count, &value)) [[unlikely]] return S::MissingRegister;
  return map_.write_laid_out(anchor, instance, dwords, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayColor::enable_dpp_cm(uint32_t dpp) {
  const F bypass = has(F::CmControl_CmBypass) ? F::CmControl_CmBypass : F::CmControl_CmBypassEn;
  if (!has(bypass)) return S::Ok;   // no CM bypass control on this version
  return amd_update_field(map_, bypass, dpp, 0);
}

AmdDisplayStatus AmdDisplayColor::set_dpp_cm_bypass(uint32_t dpp, bool bypass) {
  const F field = has(F::CmControl_CmBypass) ? F::CmControl_CmBypass : F::CmControl_CmBypassEn;
  if (!has(field)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, field, dpp, bypass ? 1 : 0);
}

// ---------------------------------------------------------------------------------------------------------------------------- memory

AmdDisplayStatus AmdDisplayColor::power_up(AmdDisplayLutMemory memory, uint32_t instance) {
  const uint32_t index = uint32_t(memory);
  if (index >= sizeof(kMemories) / sizeof(kMemories[0])) [[unlikely]] return S::BadArgument;
  if (!low_power_) return S::Ok;
  const MemoryFields& m = kMemories[index];
  if (!has(m.force)) return S::Ok;   // the version has no power control for this memory: it is always on
  const bool dcn60 = group_ == AmdDcnGroup::Dcn60;
  AmdDisplayStatus status = amd_update_field(map_, m.force, instance, 0);
  if (status == S::Ok && dcn60 && has(m.dis)) status = amd_update_field(map_, m.dis, instance, 1);
  if (status != S::Ok) [[unlikely]] return status;
  if (!has(m.state)) return S::Ok;
  return amd_poll(map_, m.state, instance, 0, time_, dcn60 ? 100 : 5, 1);
}

AmdDisplayStatus AmdDisplayColor::power_down(AmdDisplayLutMemory memory, uint32_t instance) {
  const uint32_t index = uint32_t(memory);
  if (index >= sizeof(kMemories) / sizeof(kMemories[0])) [[unlikely]] return S::BadArgument;
  if (!low_power_) return S::Ok;
  const MemoryFields& m = kMemories[index];
  if (!has(m.force)) return S::Ok;
  if (group_ == AmdDcnGroup::Dcn60 && has(m.dis)) {
    const AmdDisplayStatus status = amd_update_field(map_, m.dis, instance, 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update_field(map_, m.force, instance, 1);
}

AmdDisplayStatus AmdDisplayColor::init_mpc_memory_low_power(uint32_t mpcc) {
  const F fields[] = {F::MpccMcmMemPwrCtrl_MpccMcmShaperMemLowPwrMode, F::MpccMcmMemPwrCtrl_MpccMcm3dlutMemLowPwrMode,
                      F::MpccMcmMemPwrCtrl_MpccMcm1dlutMemLowPwrMode, F::MpccMemPwrCtrl_MpccOgamMemLowPwrMode};
  bool any = false;
  for (const F f : fields) {
    if (!has(f)) continue;
    any = true;
    const AmdDisplayStatus status = amd_update_field(map_, f, mpcc, kLowPowerMode);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return any ? S::Ok : S::NotSupported;
}

// ---------------------------------------------------------------------------------------------------------------------------- PWL

AmdDisplayStatus AmdDisplayColor::pwl_next_bank(AmdDisplayPwlBlock block, uint32_t instance, uint32_t* bank) {
  const AmdDisplayPwlBlockRegs& d = kAmdDisplayPwlBlocks[uint32_t(block)];
  const F mode_field = has(d.mode_current) ? d.mode_current : d.mode;
  const F select_field = has(d.select_current) ? d.select_current : d.select;
  uint32_t mode = 0, select = 0;
  if (!map_.read_field(mode_field, instance, &mode) || !map_.read_field(select_field, instance, &select)) [[unlikely]] {
    return S::MissingRegister;
  }
  const bool bypass = mode == 0;
  const uint32_t other = select == 0 ? 1u : 0u;
  // GAMCOR takes RAM B when bypassed (Dcn60.md 10.3); the blend gamma and the 1D LUT take RAM A (Sequences 4.2, 4.5), and so does the
  // MPCC output gamma, which has the same register shape. Otherwise the bank not in use.
  const uint32_t from_bypass = block == AmdDisplayPwlBlock::Gamcor ? 1u : 0u;
  *bank = bypass ? from_bypass : other;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayColor::load_pwl(AmdDisplayPwlBlock block, uint32_t instance, const AmdDisplayPwlProgram& program, uint32_t* bank) {
  if (uint32_t(block) >= kAmdDisplayPwlBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplayPwlBlockRegs& d = kAmdDisplayPwlBlocks[uint32_t(block)];
  // The DCN 3 register shape: LUT_CONTROL with a colour mask and START_SLOPE_CNTL (DCN 2.x has another blend gamma and output gamma).
  if (!version_has(map_, d.lut_control) || !version_has(map_, d.start_slope) || !has(d.color_mask) || !has(d.host_sel)) [[unlikely]] {
    return S::NotSupported;
  }
  if (!map_.has(d.start, instance) || !map_.has(d.lut_control, instance)) [[unlikely]] return S::MissingRegister;
  if (program.entries < 2 || program.entries > kAmdPwlMaxPoints + 1 || !amd_fits(map_, d.index, program.entries - 1u)) [[unlikely]] {
    return S::BadArgument;
  }
  uint32_t next = 0;
  AmdDisplayStatus status = pwl_next_bank(block, instance, &next);
  if (status == S::Ok) status = power_up(kPwlMemory[uint32_t(block)], instance);
  if (status == S::Ok && (block == AmdDisplayPwlBlock::Gamcor || block == AmdDisplayPwlBlock::Blndgam)) status = enable_dpp_cm(instance);
  if (status != S::Ok) [[unlikely]] return status;

  const AmdFieldValue control[] = {{d.color_mask, kAllChannels}, {d.host_sel, next}};
  status = amd_update(map_, d.lut_control, instance, control);
  if (status == S::Ok) status = amd_update_field(map_, d.index, instance, 0);
  if (status != S::Ok) [[unlikely]] return status;

  const uint32_t bank_dwords = next * kAmdPwlBank;
  for (uint32_t c = 0; c < 3 && status == S::Ok; ++c) {
    const AmdFieldValue start[] = {{d.start_x, program.start_x[c]}, {d.start_segment, 0}};
    const uint32_t channel = kRegisterChannel[c];
    status = write_fields(d.start, instance, bank_dwords + channel, d.start, start, 2);
    if (status == S::Ok) {
      const AmdFieldValue slope[] = {{d.slope, program.start_slope[c]}};
      status = write_fields(d.start, instance, bank_dwords + kAmdPwlStartSlope + channel, d.start_slope, slope, 1);
    }
    // END_CNTL1 and END_CNTL2 carry end x, end y and end slope; which one holds which differs by version, so each register gets the
    // fields it has, and each value must land in one of them.
    const F end_fields[2][3] = {{d.end1_x, d.end1_base, d.end1_slope}, {d.end2_x, d.end2_base, d.end2_slope}};
    const uint32_t end_values[3] = {program.end_x[c], program.end_base[c], program.end_slope[c]};
    bool placed[3] = {false, false, false};
    for (uint32_t r = 0; r < 2 && status == S::Ok; ++r) {
      AmdFieldValue values[3] = {};
      uint32_t count = 0;
      for (uint32_t k = 0; k < 3; ++k) {
        if (!has(end_fields[r][k])) continue;
        values[count++] = {end_fields[r][k], end_values[k]};
        placed[k] = true;
      }
      if (count == 0) continue;
      const uint32_t dwords = bank_dwords + (r == 0 ? kAmdPwlEnd1 : kAmdPwlEnd2) + channel * kAmdPwlEndStride;
      status = write_fields(d.start, instance, dwords, r == 0 ? d.end1 : d.end2, values, count);
    }
    if (status == S::Ok && !(placed[0] & placed[1] & placed[2])) [[unlikely]] status = S::MissingRegister;
  }
  for (uint32_t k = 0; k < kAmdColorRegionPairs && status == S::Ok; ++k) {
    const AmdFieldValue region[] = {{d.region0_offset, program.region_offset[2 * k]}, {d.region0_segments, program.region_segments[2 * k]},
                                    {d.region1_offset, program.region_offset[2 * k + 1]},
                                    {d.region1_segments, program.region_segments[2 * k + 1]}};
    status = write_fields(d.start, instance, bank_dwords + kAmdPwlRegion + k, d.region, region, 4);
  }
  if (status != S::Ok) [[unlikely]] return status;

  // Data: base values only. One pass with all three channels when they are equal; otherwise red (mask 4), green (2), blue (1), each from
  // index 0 (Sequences 4.2 step 4). program.data is red, green, blue.
  const driver::RegisterField data = map_.field(d.data);
  if (data.bits == 0) [[unlikely]] return S::MissingRegister;
  const uint32_t passes = program.channels_equal ? 1u : 3u;
  for (uint32_t p = 0; p < passes; ++p) {
    if (!program.channels_equal) {
      status = amd_update_field(map_, d.index, instance, 0);
      if (status == S::Ok) status = amd_update_field(map_, d.color_mask, instance, 4u >> p);
      if (status != S::Ok) [[unlikely]] return status;
    }
    for (uint32_t i = 0; i < program.entries; ++i) {
      const uint32_t value = program.data[p][i];
      if (data.bits < 32 && value >= (1u << data.bits)) [[unlikely]] return S::BadArgument;
      if (!map_.write(d.lut_data, instance, data.place(value))) [[unlikely]] return S::MissingRegister;
    }
  }
  *bank = next;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayColor::select_pwl(AmdDisplayPwlBlock block, uint32_t instance, uint32_t bank) {
  if (uint32_t(block) >= kAmdDisplayPwlBlockCount || bank > 1) [[unlikely]] return S::BadArgument;
  const AmdDisplayPwlBlockRegs& d = kAmdDisplayPwlBlocks[uint32_t(block)];
  if (!version_has(map_, d.lut_control) || !has(d.mode) || !has(d.select)) [[unlikely]] return S::NotSupported;
  const AmdFieldValue control[] = {{d.mode, kRamMode}, {d.select, bank}};
  return amd_update(map_, d.control, instance, control);
}

AmdDisplayStatus AmdDisplayColor::program_pwl(AmdDisplayPwlBlock block, uint32_t instance, const AmdDisplayPwlProgram& program) {
  uint32_t bank = 0;
  const AmdDisplayStatus status = load_pwl(block, instance, program, &bank);
  if (status != S::Ok) [[unlikely]] return status;
  return select_pwl(block, instance, bank);
}

AmdDisplayStatus AmdDisplayColor::bypass_pwl(AmdDisplayPwlBlock block, uint32_t instance) {
  if (uint32_t(block) >= kAmdDisplayPwlBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplayPwlBlockRegs& d = kAmdDisplayPwlBlocks[uint32_t(block)];
  if (!version_has(map_, d.lut_control) || !has(d.mode)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, d.mode, instance, 0);
}

// ---------------------------------------------------------------------------------------------------------------------------- shaper

AmdDisplayStatus AmdDisplayColor::load_shaper(AmdDisplayShaperBlock block, uint32_t instance, const AmdDisplayShaperProgram& program,
                                              uint32_t* bank) {
  if (uint32_t(block) >= kAmdDisplayShaperBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplayShaperBlockRegs& d = kAmdDisplayShaperBlocks[uint32_t(block)];
  if (!version_has(map_, d.control) || !version_has(map_, d.start) || !has(d.mask) || !has(d.write_sel)) [[unlikely]] return S::NotSupported;
  if (!map_.has(d.start, instance) || !map_.has(d.control, instance)) [[unlikely]] return S::MissingRegister;
  if (program.entries < 1 || program.entries > kAmdPwlMaxPoints || !amd_fits(map_, d.index, program.entries - 1u)) [[unlikely]] {
    return S::BadArgument;
  }
  // Next bank = B if the current mode (0 bypass, 1 A, 2 B) is bypass or A, else A (Sequences 4.3 step 1).
  uint32_t current = 0;
  if (!map_.read_field(has(d.mode_current) ? d.mode_current : d.mode, instance, &current)) [[unlikely]] return S::MissingRegister;
  const uint32_t next = current == 2 ? 0u : 1u;
  AmdDisplayStatus status = power_up(kShaperMemory[uint32_t(block)], instance);
  if (status == S::Ok && block == AmdDisplayShaperBlock::Dpp) status = enable_dpp_cm(instance);
  if (status != S::Ok) [[unlikely]] return status;

  const AmdFieldValue mask[] = {{d.mask, kAllChannels}, {d.write_sel, next}};
  status = amd_update(map_, d.write_en_mask, instance, mask);
  if (status == S::Ok) status = amd_update_field(map_, d.index, instance, 0);
  const uint32_t bank_dwords = next * kAmdShaperBank;
  for (uint32_t c = 0; c < 3 && status == S::Ok; ++c) {
    const AmdFieldValue start[] = {{d.start_x, program.start_x[c]}, {d.start_segment, 0}};
    const uint32_t channel = kRegisterChannel[c];
    status = write_fields(d.start, instance, bank_dwords + channel, d.start, start, 2);
    if (status == S::Ok) {
      const AmdFieldValue end[] = {{d.end_x, program.end_x[c]}, {d.end_base, program.end_base[c]}};
      status = write_fields(d.start, instance, bank_dwords + kAmdShaperEnd + channel, d.end, end, 2);
    }
  }
  for (uint32_t k = 0; k < kAmdColorRegionPairs && status == S::Ok; ++k) {
    const AmdFieldValue region[] = {{d.region0_offset, program.region_offset[2 * k]}, {d.region0_segments, program.region_segments[2 * k]},
                                    {d.region1_offset, program.region_offset[2 * k + 1]},
                                    {d.region1_segments, program.region_segments[2 * k + 1]}};
    status = write_fields(d.start, instance, bank_dwords + kAmdShaperRegion + k, d.region, region, 4);
  }
  if (status != S::Ok) [[unlikely]] return status;
  // Three words per point: red, green, blue (Sequences 4.3 step 4).
  const driver::RegisterField data = map_.field(d.data);
  if (data.bits == 0) [[unlikely]] return S::MissingRegister;
  for (uint32_t i = 0; i < program.entries; ++i) {
    for (uint32_t c = 0; c < 3; ++c) {
      const uint32_t value = program.data[c][i];
      if (data.bits < 32 && value >= (1u << data.bits)) [[unlikely]] return S::BadArgument;
      if (!map_.write(d.lut_data, instance, data.place(value))) [[unlikely]] return S::MissingRegister;
    }
  }
  *bank = next;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayColor::select_shaper(AmdDisplayShaperBlock block, uint32_t instance, uint32_t bank) {
  if (uint32_t(block) >= kAmdDisplayShaperBlockCount || bank > 1) [[unlikely]] return S::BadArgument;
  const AmdDisplayShaperBlockRegs& d = kAmdDisplayShaperBlocks[uint32_t(block)];
  if (!version_has(map_, d.control) || !has(d.mode)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, d.mode, instance, bank + 1);
}

AmdDisplayStatus AmdDisplayColor::program_shaper(AmdDisplayShaperBlock block, uint32_t instance, const AmdDisplayShaperProgram& program) {
  uint32_t bank = 0;
  const AmdDisplayStatus status = load_shaper(block, instance, program, &bank);
  if (status != S::Ok) [[unlikely]] return status;
  return select_shaper(block, instance, bank);
}

AmdDisplayStatus AmdDisplayColor::bypass_shaper(AmdDisplayShaperBlock block, uint32_t instance) {
  if (uint32_t(block) >= kAmdDisplayShaperBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplayShaperBlockRegs& d = kAmdDisplayShaperBlocks[uint32_t(block)];
  if (!version_has(map_, d.control) || !has(d.mode)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, d.mode, instance, 0);
}

// ---------------------------------------------------------------------------------------------------------------------------- 3D LUT

AmdDisplayStatus AmdDisplayColor::load_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, const AmdDisplay3dLut& lut, uint32_t* bank) {
  if (uint32_t(block) >= kAmdDisplay3dLutBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(block)];
  // The RMCM loads its 3D LUT only through a HUBP (Dcn60.md 11.2: a host load request is an error).
  if (block == AmdDisplay3dLutBlock::Rmcm || !version_has(map_, d.mode_reg) || !has(d.write_mask)) [[unlikely]] return S::NotSupported;
  if (!map_.has(d.mode_reg, instance)) [[unlikely]] return S::MissingRegister;
  if (lut.size != 17 && lut.size != 9) [[unlikely]] return S::BadArgument;
  const uint32_t total = lut.size * lut.size * lut.size;
  if (lut.entries.size() != total || total > kMaxLut3dEntries) [[unlikely]] return S::BadArgument;
  const uint32_t limit = lut.ten_bit ? 1024u : 4096u;
  for (const AmdDisplayLutColor& e : lut.entries) {
    if (e.red >= limit || e.green >= limit || e.blue >= limit) [[unlikely]] return S::BadArgument;
  }
  if (lut.ten_bit ? !has(d.data30) : !(has(d.data0) && has(d.data1))) [[unlikely]] return S::MissingRegister;
  // Next bank = A if the current mode (0 bypass, 1 A, 2 B) is bypass or B, else B (Sequences 4.4 step 1).
  uint32_t current = 0;
  if (!map_.read_field(has(d.mode_current) ? d.mode_current : d.mode, instance, &current)) [[unlikely]] return S::MissingRegister;
  const uint32_t next = current == 1 ? 1u : 0u;
  AmdDisplayStatus status = power_up(k3dLutMemory[uint32_t(block)], instance);
  if (status == S::Ok && block == AmdDisplay3dLutBlock::Dpp) status = enable_dpp_cm(instance);
  if (status != S::Ok) [[unlikely]] return status;

  // READ_WRITE_CONTROL {RAM_SEL, 30BIT_EN}; DCN 4.0.1 and later first enable all four RAMs (Sequences 4.5).
  {
    AmdFieldValue control[3] = {{d.bit30_en, lut.ten_bit ? 1u : 0u}, {d.ram_sel, next}, {d.write_mask, 0xF}};
    const uint32_t count = (has(d.ram_sel) ? 2u : 1u) + (version_has(map_, d.fl_select_reg) ? 1u : 0u);
    if (!has(d.ram_sel)) control[1] = control[2];
    if (!map_.update(d.rw_control, instance, control, count)) [[unlikely]] return S::MissingRegister;
  }
  const driver::RegisterField data0 = map_.field(d.data0), data1 = map_.field(d.data1), data30 = map_.field(d.data30);
  for (uint32_t ram = 0; ram < 4; ++ram) {
    status = amd_update_field(map_, d.write_mask, instance, 1u << ram);
    if (status == S::Ok) status = amd_update_field(map_, d.index, instance, 0);
    if (status != S::Ok) [[unlikely]] return status;
    // Entry i goes to RAM i mod 4 at position i / 4.
    if (lut.ten_bit) {
      for (uint32_t i = ram; i < total; i += 4) {
        const AmdDisplayLutColor& e = lut.entries[i];
        const uint32_t word = (uint32_t(e.red) << 20) | (uint32_t(e.green) << 10) | e.blue;
        if (!map_.write(d.data30_reg, instance, data30.place(word))) [[unlikely]] return S::MissingRegister;
      }
      continue;
    }
    // 12 bits: two entries per three writes, red of entries k and k + 1 (each << 4), then green, then blue. An odd last entry pairs with 0.
    for (uint32_t i = ram; i < total; i += 8) {
      const AmdDisplayLutColor& a = lut.entries[i];
      const bool pair = i + 4 < total;
      const AmdDisplayLutColor b = pair ? lut.entries[i + 4] : AmdDisplayLutColor{0, 0, 0};
      const uint32_t words[3] = {data0.place(uint32_t(a.red) << 4) | data1.place(uint32_t(b.red) << 4),
                                 data0.place(uint32_t(a.green) << 4) | data1.place(uint32_t(b.green) << 4),
                                 data0.place(uint32_t(a.blue) << 4) | data1.place(uint32_t(b.blue) << 4)};
      for (const uint32_t w : words) {
        if (!map_.write(d.data_reg, instance, w)) [[unlikely]] return S::MissingRegister;
      }
    }
  }
  *bank = next;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayColor::select_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, uint32_t bank, uint32_t size) {
  if (uint32_t(block) >= kAmdDisplay3dLutBlockCount || bank > 1) [[unlikely]] return S::BadArgument;
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(block)];
  if (!version_has(map_, d.mode_reg) || !has(d.mode) || !has(d.size)) [[unlikely]] return S::NotSupported;
  // Size code 0 = 17^3, 1 = 9^3, 2 = 33^3 (the RMCM only; the MCM of DCN 6.0 has no 33^3, Dcn60.md 11.1).
  const uint32_t code = size == 17 ? 0u : size == 9 ? 1u : size == 33 && block == AmdDisplay3dLutBlock::Rmcm ? 2u : 3u;
  if (code == 3 || !amd_fits(map_, d.size, code)) [[unlikely]] return S::BadArgument;
  if (block == AmdDisplay3dLutBlock::Mcm && group_ == AmdDcnGroup::Dcn32) {
    const AmdDisplayStatus status = set_mcm_location(instance, false);   // DCN 3.2: before blending, with the 3D LUT mode
    if (status != S::Ok) [[unlikely]] return status;
  }
  const AmdFieldValue mode[] = {{d.mode, bank + 1}, {d.size, code}};
  return amd_update(map_, d.mode_reg, instance, mode);
}

AmdDisplayStatus AmdDisplayColor::program_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, const AmdDisplay3dLut& lut) {
  uint32_t bank = 0;
  const AmdDisplayStatus status = load_3dlut(block, instance, lut, &bank);
  if (status != S::Ok) [[unlikely]] return status;
  return select_3dlut(block, instance, bank, lut.size);
}

AmdDisplayStatus AmdDisplayColor::bypass_3dlut(AmdDisplay3dLutBlock block, uint32_t instance) {
  if (uint32_t(block) >= kAmdDisplay3dLutBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(block)];
  if (!version_has(map_, d.mode_reg) || !has(d.mode)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, d.mode, instance, 0);
}

AmdDisplayStatus AmdDisplayColor::fast_load_3dlut(AmdDisplay3dLutBlock block, uint32_t instance, const AmdDisplay3dLutFastLoad& load) {
  if (uint32_t(block) >= kAmdDisplay3dLutBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(block)];
  if (block == AmdDisplay3dLutBlock::Dpp || !version_has(map_, d.fl_select_reg) || !version_has(map_, R::Hubp3dlutControl)) [[unlikely]] {
    return S::NotSupported;
  }
  const bool width_ok = load.width == 9 || load.width == 17 || load.width == 33 || load.width == 4916;
  const uint32_t mode = uint32_t(load.mode), format = uint32_t(load.format);
  if (!width_ok || mode == 0 || mode > 3 || format > 2 || load.hubp >= kNone) [[unlikely]] return S::BadArgument;
  if (!amd_fits(map_, F::Hubp3dlutAddressHigh_Hubp3dlutAddressHigh, uint32_t(load.address >> 32)) || (load.address >> 48) != 0 ||
      !amd_fits(map_, F::Hubp3dlutDlgParam_RefcycPer3dlutGroup, load.refcyc_per_group) ||
      !amd_fits(map_, F::Hubp3dlutControl_Hubp3dlutWidth, load.width)) [[unlikely]] {
    return S::BadArgument;
  }
  // The crossbar fields are named per component on DCN 4.0.1 (Y_G, CB_B, CR_R) and per colour from DCN 4.2 (G, B, R).
  const bool named_yuv = has(F::Hubp3dlutControl_Hubp3dlutCrossbarSelectYG);
  const F xbar_g = named_yuv ? F::Hubp3dlutControl_Hubp3dlutCrossbarSelectYG : F::Hubp3dlutControl_Hubp3dlutCrossbarSelG;
  const F xbar_b = named_yuv ? F::Hubp3dlutControl_Hubp3dlutCrossbarSelectCbB : F::Hubp3dlutControl_Hubp3dlutCrossbarSelB;
  const F xbar_r = named_yuv ? F::Hubp3dlutControl_Hubp3dlutCrossbarSelectCrR : F::Hubp3dlutControl_Hubp3dlutCrossbarSelR;
  if (!has(xbar_g) || !has(xbar_b) || !has(xbar_r)) [[unlikely]] return S::MissingRegister;
  // Every register of the HUBP side is there before the first write, so a refusal leaves the hardware as it was.
  const R hubp_regs[] = {R::Hubp3dlutControl, R::Hubp3dlutAddressLow, R::Hubp3dlutAddressHigh, R::Hubp3dlutDlgParam, R::Hubp3dlutFlConfig,
                         R::Hubp3dlutFlBiasScale};
  for (const R reg : hubp_regs) {
    if (!map_.has(reg, load.hubp)) [[unlikely]] return S::MissingRegister;
  }
  if (!map_.has(d.mode_reg, instance) || !map_.has(d.fl_select_reg, instance) || !map_.has(d.rw_control, instance)) [[unlikely]] {
    return S::MissingRegister;
  }

  // The MPC side: its 3D LUT mode and size (mode 1, Dcn60.md 11.1/11.2) and the read/write control with every RAM enabled, 12-bit.
  uint32_t code = 0;
  {
    code = load.size == 17 ? 0u : load.size == 9 ? 1u : load.size == 33 && block == AmdDisplay3dLutBlock::Rmcm ? 2u : 3u;
    if (code == 3 || !amd_fits(map_, d.size, code)) [[unlikely]] return S::BadArgument;
  }
  AmdDisplayStatus status = power_up(k3dLutMemory[uint32_t(block)], instance);
  // 1. The MPC's fast-load select = the HUBP.
  if (status == S::Ok) status = amd_update_field(map_, d.fl_select, instance, load.hubp);
  // 2. The LUT's address and the DLG parameter in that HUBP.
  if (status == S::Ok) status = amd_update_field(map_, F::Hubp3dlutAddressHigh_Hubp3dlutAddressHigh, load.hubp, uint32_t(load.address >> 32));
  if (status == S::Ok) status = amd_update_field(map_, F::Hubp3dlutAddressLow_Hubp3dlutAddressLow, load.hubp, uint32_t(load.address));
  if (status == S::Ok) status = amd_update_field(map_, F::Hubp3dlutDlgParam_RefcycPer3dlutGroup, load.hubp, load.refcyc_per_group);
  // 3. Fast-load configuration, bias and scale.
  if (status == S::Ok) {
    const AmdFieldValue config[] = {{F::Hubp3dlutFlConfig_HubpN3dlutFlMode, mode}, {F::Hubp3dlutFlConfig_HubpN3dlutFlFormat, format}};
    status = amd_update(map_, R::Hubp3dlutFlConfig, load.hubp, config);
  }
  if (status == S::Ok) {
    const AmdFieldValue bias[] = {{F::Hubp3dlutFlBiasScale_HubpN3dlutFlBias, load.bias}, {F::Hubp3dlutFlBiasScale_HubpN3dlutFlScale, load.scale}};
    status = amd_update(map_, R::Hubp3dlutFlBiasScale, load.hubp, bias);
  }
  if (status == S::Ok) {
    const AmdFieldValue mpc[] = {{d.mode, 1}, {d.size, code}};
    status = amd_update(map_, d.mode_reg, instance, mpc);
  }
  if (status == S::Ok) {
    AmdFieldValue rw[3] = {{d.write_mask, 0xF}, {d.bit30_en, 0}, {d.ram_sel, 0}};
    status = map_.update(d.rw_control, instance, rw, has(d.ram_sel) ? 3u : 2u) ? S::Ok : S::MissingRegister;
  }
  // 4. HUBP_3DLUT_CONTROL: width, addressing, TMZ, crossbar (green in bits 16..31; red or blue in the low slice).
  if (status == S::Ok) {
    const AmdFieldValue control[] = {{F::Hubp3dlutControl_Hubp3dlutWidth, load.width},
                                     {F::Hubp3dlutControl_Hubp3dlutAddressingMode, load.simple_linear ? 1u : 0u},
                                     {F::Hubp3dlutControl_Hubp3dlutTmz, load.tmz ? 1u : 0u},
                                     {xbar_g, 1},
                                     {xbar_b, load.red_in_low_slice ? 2u : 0u},
                                     {xbar_r, load.red_in_low_slice ? 0u : 2u}};
    status = map_.update(R::Hubp3dlutControl, load.hubp, control, 6) ? S::Ok : S::MissingRegister;
  }
  // 5. Enable; completion in HUBP_3DLUT_DONE and the MPC's FAST_LOAD_STATUS (fast_load_status).
  if (status == S::Ok) status = amd_update_field(map_, F::Hubp3dlutControl_Hubp3dlutEnable, load.hubp, 1);
  return status;
}

AmdDisplayStatus AmdDisplayColor::fast_load_status(AmdDisplay3dLutBlock block, uint32_t instance, uint32_t hubp,
                                                   AmdDisplay3dLutFastLoadStatus* status) {
  if (uint32_t(block) >= kAmdDisplay3dLutBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(block)];
  if (block == AmdDisplay3dLutBlock::Dpp || !version_has(map_, d.fl_status_reg)) [[unlikely]] return S::NotSupported;
  uint32_t hubp_done = 0, done = 0, soft = 0, hard = 0;
  if (!map_.read_field(F::Hubp3dlutControl_Hubp3dlutDone, hubp, &hubp_done) || !map_.read_field(d.fl_done, instance, &done) ||
      !map_.read_field(d.fl_soft_underflow, instance, &soft) || !map_.read_field(d.fl_hard_underflow, instance, &hard)) [[unlikely]] {
    return S::MissingRegister;
  }
  *status = {hubp_done != 0, done != 0, soft != 0, hard != 0};
  return S::Ok;
}

AmdDisplayStatus AmdDisplayColor::disable_fast_load(AmdDisplay3dLutBlock block, uint32_t instance, uint32_t hubp) {
  if (uint32_t(block) >= kAmdDisplay3dLutBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(block)];
  if (block == AmdDisplay3dLutBlock::Dpp || !version_has(map_, d.fl_select_reg)) [[unlikely]] return S::NotSupported;
  AmdDisplayStatus status = amd_update_field(map_, d.fl_select, instance, kNone);
  if (status == S::Ok) status = map_.write(R::Hubp3dlutFlConfig, hubp, 0) ? S::Ok : S::MissingRegister;
  if (status == S::Ok) status = map_.write(R::Hubp3dlutFlBiasScale, hubp, 0) ? S::Ok : S::MissingRegister;
  if (status == S::Ok) status = amd_update_field(map_, F::Hubp3dlutControl_Hubp3dlutEnable, hubp, 0);
  return status;
}

AmdDisplayStatus AmdDisplayColor::attach_rmcm(uint32_t rmcm, uint32_t mpcc) {
  if (!version_has(map_, R::RmcmCntl)) [[unlikely]] return S::NotSupported;
  if (mpcc >= kNone || !amd_fits(map_, F::RmcmCntl_MpcRmcmCntl, mpcc)) [[unlikely]] return S::BadArgument;
  const AmdDisplayStatus status = amd_update_field(map_, F::RmcmCntl_MpcRmcmCntl, rmcm, kNone);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(map_, F::RmcmCntl_MpcRmcmCntl, rmcm, mpcc);
}

AmdDisplayStatus AmdDisplayColor::detach_rmcm(uint32_t rmcm) {
  if (!version_has(map_, R::RmcmCntl)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, F::RmcmCntl_MpcRmcmCntl, rmcm, kNone);
}

AmdDisplayStatus AmdDisplayColor::set_mcm_location(uint32_t mpcc, bool after_blend) {
  if (!has(F::MpccMovableCmLocationControl_MpccMovableCmLocationCntl)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, F::MpccMovableCmLocationControl_MpccMovableCmLocationCntl, mpcc, after_blend ? 1 : 0);
}

// ---------------------------------------------------------------------------------------------------------------------------- matrices

AmdDisplayStatus AmdDisplayColor::program_matrix(AmdDisplayMatrixBlock block, uint32_t instance, const AmdDisplayColorMatrix& matrix) {
  if (uint32_t(block) >= kAmdDisplayMatrixBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplayMatrixBlockRegs& d = kAmdDisplayMatrixBlocks[uint32_t(block)];
  if (!version_has(map_, d.mode_reg) || !version_has(map_, d.coef_a) || !has(d.mode)) [[unlikely]] return S::NotSupported;
  if (!map_.has(d.coef_a, instance) || !map_.has(d.mode_reg, instance)) [[unlikely]] return S::MissingRegister;
  // DCN 1.0's output CSC selects its sets with modes 4 (CM_OCSC) and 5 (CM_COMB); every other block with 1 (A) and 2 (B).
  const uint32_t first_mode = block == AmdDisplayMatrixBlock::DppOcsc ? kOcscFirstMode : 1u;
  uint32_t set = 0;
  if (map_.has(d.coef_b, instance)) {
    uint32_t current = 0;
    if (!map_.read_field(has(d.mode_current) ? d.mode_current : d.mode, instance, &current)) [[unlikely]] return S::MissingRegister;
    set = current == first_mode ? 1u : 0u;   // set A in use: write B; bypass or B in use: write A
  }
  const bool dpp_cm = block == AmdDisplayMatrixBlock::DppGamutRemap || block == AmdDisplayMatrixBlock::DppPostCsc ||
                      block == AmdDisplayMatrixBlock::DppIcsc || block == AmdDisplayMatrixBlock::DppOcsc;
  AmdDisplayStatus status = dpp_cm ? enable_dpp_cm(instance) : S::Ok;
  // Coefficient format 0 = S2.13 (the format of the matrix; the document gives the coefficients as S2.13).
  if (status == S::Ok && d.coef_format_reg != R::Count && has(d.coef_format)) status = amd_update_field(map_, d.coef_format, instance, 0);
  if (status == S::Ok && block == AmdDisplayMatrixBlock::MpcOcsc && instance < sizeof(kOcscFormat) / sizeof(kOcscFormat[0]) &&
      has(kOcscFormat[instance])) {
    status = amd_update_field(map_, kOcscFormat[instance], 0, 0);
  }
  if (status != S::Ok) [[unlikely]] return status;
  const R first = set == 0 ? d.coef_a : d.coef_b;
  // C11 in the low half; six registers in a row (checked by the generator).
  for (uint32_t k = 0; k < 6; ++k) {
    const uint32_t word = uint32_t(uint16_t(matrix.c[2 * k])) | (uint32_t(uint16_t(matrix.c[2 * k + 1])) << 16);
    if (!map_.write_laid_out(first, instance, k, word)) [[unlikely]] return S::MissingRegister;
  }
  if (!amd_fits(map_, d.mode, set + first_mode)) [[unlikely]] return S::MissingRegister;
  return amd_update_field(map_, d.mode, instance, set + first_mode);
}

AmdDisplayStatus AmdDisplayColor::bypass_matrix(AmdDisplayMatrixBlock block, uint32_t instance) {
  if (uint32_t(block) >= kAmdDisplayMatrixBlockCount) [[unlikely]] return S::BadArgument;
  const AmdDisplayMatrixBlockRegs& d = kAmdDisplayMatrixBlocks[uint32_t(block)];
  if (!version_has(map_, d.mode_reg) || !has(d.mode)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, d.mode, instance, 0);
}

}  // namespace hardware::amd_display
