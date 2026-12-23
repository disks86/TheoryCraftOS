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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaScratch.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;   // the base registers hold address bits 47:8 (address >> 8, then address >> 40)
constexpr uint32_t kWavesFieldMax = 0xFFF;       // TMPRING_SIZE.WAVES [11:0]

// TMPRING_SIZE has the graphics/compute layout of the database level; GFX12.5 compute takes GFX12's (the only TMPRING it has).
Optional<RegLevel> tmpring_level(const IsaTarget& t, bool compute) { return layout_level(t, compute ? HwStage::Cs : HwStage::Ps); }

ShaderReg tmpring_reg(bool compute) { return compute ? ShaderReg::ComputeTmpringSize : ShaderReg::SpiTmpringSize; }

uint8_t wavesize_width(RegLevel level, bool compute) {
  const RegVariant* v = find_register(tmpring_reg(compute), level);
  if (v == nullptr) [[unlikely]] return 0;
  const RegFieldDef* f = find_field(*v, RegField::Wavesize);
  return f ? f->width : 0;
}

}  // namespace

uint32_t scratch_wave_granule(const IsaTarget& t) { return below(t, GfxLevel::Gfx11) ? 1024u : 256u; }

Optional<uint32_t> scratch_bytes_per_wave(uint32_t per_lane_bytes, bool wave32) {
  const uint32_t lanes = wave32 ? 32u : 64u;
  if (per_lane_bytes > 0xFFFFFFFFu / lanes) [[unlikely]] return {};
  return per_lane_bytes * lanes;
}

Optional<uint32_t> tmpring_wavesize(const IsaTarget& t, uint32_t bytes_per_wave) {
  // The graphics and compute fields have the same width on every level of the database (11.4).
  const Optional<RegLevel> level = tmpring_level(t, true);
  if (!level) [[unlikely]] return {};
  if (bytes_per_wave == 0) return 0u;
  const uint32_t granule = scratch_wave_granule(t);
  const uint32_t granules = (bytes_per_wave / granule + (bytes_per_wave % granule != 0)) | 1u;
  const uint8_t width = wavesize_width(*level, true);
  if (width == 0 || granules >= (1u << width)) [[unlikely]] return {};
  return granules;
}

Optional<uint32_t> scratch_ring_waves(const IsaTarget& t, const ScratchTopology& topo) {
  if (topo.cus_per_sa == 0 || topo.sas_per_se == 0 || topo.ses == 0) [[unlikely]] return {};
  // 32 * CUs per SA * SAs per SE * SEs, computed in 64 bits so that no product can wrap.
  uint64_t waves = 32ull * topo.cus_per_sa * topo.sas_per_se * topo.ses;
  waves = waves < 32 ? 32 : waves;
  if (at_least(t, GfxLevel::Gfx11)) waves /= topo.ses;
  if (waves > kWavesFieldMax) [[unlikely]] return {};
  return static_cast<uint32_t>(waves);
}

Optional<uint64_t> scratch_ring_bytes(const IsaTarget& t, uint32_t waves, uint32_t wavesize_field, uint32_t ses) {
  if (ses == 0) [[unlikely]] return {};
  // At most 2^12 waves * 2^18 granules * 2^10 bytes * 2^32 engines: below 2^72, so check before the last multiplication.
  const uint64_t per_engine = static_cast<uint64_t>(waves) * wavesize_field * scratch_wave_granule(t);
  const uint64_t engines = at_least(t, GfxLevel::Gfx11) ? ses : 1u;
  if (per_engine != 0 && engines > UINT64_MAX / per_engine) [[unlikely]] return {};
  return per_engine * engines;
}

ProgramStatus build_tmpring_size(const IsaTarget& t, bool compute, uint32_t waves, uint32_t bytes_per_wave, RegWrite* out,
                                 ProgramError* error) {
  const Optional<RegLevel> level = tmpring_level(t, compute);
  if (!level) [[unlikely]] return ProgramStatus::NotOnLevel;
  if (waves > kWavesFieldMax) [[unlikely]] return ProgramStatus::TooMany;
  const Optional<uint32_t> wavesize = tmpring_wavesize(t, bytes_per_wave);
  if (!wavesize) [[unlikely]] return ProgramStatus::TooMany;
  RegisterBuilder b(tmpring_reg(compute), *level);
  b.set(RegField::Waves, waves).set(RegField::Wavesize, *wavesize);
  const Optional<uint32_t> value = b.value();
  if (!value) [[unlikely]] {
    if (error) *error = ProgramError{tmpring_reg(compute), b.failed_field(), b.status()};
    return ProgramStatus::Register;
  }
  *out = RegWrite{b.address(), *value, tmpring_reg(compute)};
  return ProgramStatus::Ok;
}

Optional<bool> tmpring_can_update_in_place(const IsaTarget& t, bool compute, uint32_t current, uint32_t next) {
  const Optional<RegLevel> level = tmpring_level(t, compute);
  if (!level) [[unlikely]] return {};
  const ShaderReg reg = tmpring_reg(compute);
  const Optional<uint32_t> cur_size = get_field(reg, *level, current, RegField::Wavesize);
  const Optional<uint32_t> next_size = get_field(reg, *level, next, RegField::Wavesize);
  const Optional<uint32_t> cur_waves = get_field(reg, *level, current, RegField::Waves);
  const Optional<uint32_t> next_waves = get_field(reg, *level, next, RegField::Waves);
  if (!cur_size || !next_size || !cur_waves || !next_waves) [[unlikely]] return {};
  // WAVESIZE must not change under running waves: a different size, even a larger one, moves every wave's slice. A larger WAVES only
  // adds slices at the end of the ring.
  return *next_size == *cur_size && *next_waves >= *cur_waves;
}

ProgramStatus scratch_base_registers(const IsaTarget& t, bool compute, uint64_t address, ScratchBaseRegisters* out) {
  const Optional<RegLevel> level = tmpring_level(t, compute);
  if (!level || below(t, GfxLevel::Gfx11)) [[unlikely]] return ProgramStatus::NotOnLevel;
  if ((address & 0xFF) != 0) [[unlikely]] return ProgramStatus::Misaligned;
  if (address >= kAddressLimit) [[unlikely]] return ProgramStatus::AddressTooHigh;
  const uint32_t lo = static_cast<uint32_t>(address >> 8);
  const uint32_t hi = static_cast<uint32_t>(address >> 40);
  if (compute) {
    const RegVariant* vlo = find_register(ShaderReg::ComputeDispatchScratchBaseLo, *level);
    RegisterBuilder bhi(ShaderReg::ComputeDispatchScratchBaseHi, *level);
    bhi.set(RegField::Data, hi);
    if (vlo == nullptr || !bhi.value()) [[unlikely]] return ProgramStatus::Register;
    *out = ScratchBaseRegisters{RegWrite{vlo->address, lo, ShaderReg::ComputeDispatchScratchBaseLo},
                                RegWrite{bhi.address(), *bhi.value(), ShaderReg::ComputeDispatchScratchBaseHi}};
    return ProgramStatus::Ok;
  }
  // The graphics base registers are the two after SPI_TMPRING_SIZE; the register companion does not list them, so they carry no
  // ShaderReg (6.5 gives their place and their shifts).
  const RegVariant* tmpring = find_register(ShaderReg::SpiTmpringSize, *level);
  if (tmpring == nullptr) [[unlikely]] return ProgramStatus::Register;
  *out = ScratchBaseRegisters{RegWrite{tmpring->address + 4, lo, ShaderReg{}}, RegWrite{tmpring->address + 8, hi, ShaderReg{}}};
  return ProgramStatus::Ok;
}

FlatScratchKind flat_scratch_kind(const IsaTarget& t) {
  if (t.cdna == Cdna::Gfx942 || t.cdna == Cdna::Gfx950) return FlatScratchKind::Architected;
  if (t.level == GfxLevel::Gfx6) return FlatScratchKind::None;
  if (below(t, GfxLevel::Gfx9)) return FlatScratchKind::Offset;
  if (below(t, GfxLevel::Gfx11)) return FlatScratchKind::Absolute;
  return FlatScratchKind::Architected;
}

const char* flat_scratch_kind_name(FlatScratchKind kind) {
  switch (kind) {
    case FlatScratchKind::None: return "none";
    case FlatScratchKind::Offset: return "offset";
    case FlatScratchKind::Absolute: return "absolute";
    case FlatScratchKind::Architected: return "architected";
  }
  return "?";
}

Optional<uint32_t> flat_scratch_init_sgpr(const IsaTarget& t, uint32_t allocated) {
  if (flat_scratch_kind(t) != FlatScratchKind::Offset) [[unlikely]] return {};
  const uint32_t back = t.level == GfxLevel::Gfx7 ? 4u : 6u;
  if (allocated < back) [[unlikely]] return {};
  return allocated - back;
}

Optional<FlatScratchValues> flat_scratch_offset_values(uint64_t offset, uint32_t per_lane_bytes) {
  if ((offset & 0xFF) != 0) [[unlikely]] return {};
  if (offset >= (1ull << 40)) [[unlikely]] return {};
  return FlatScratchValues{per_lane_bytes, static_cast<uint32_t>(offset >> 8)};
}

FlatScratchInitStatus emit_flat_scratch_init(AmdIsaAssembler& a, const FlatScratchInitRegs& r) {
  const IsaTarget& t = a.target();
  const FlatScratchKind kind = flat_scratch_kind(t);
  if (kind == FlatScratchKind::None || kind == FlatScratchKind::Architected) [[unlikely]] return FlatScratchInitStatus::NotNeeded;
  if (t.level == GfxLevel::Gfx7) [[unlikely]] return FlatScratchInitStatus::NotOnLevel;
  const EncodeStatus before = a.status();
  if (kind == FlatScratchKind::Offset) {
    a.sop2(Sop2::s_lshr_b32, special(OperandKind::FlatScratchHi), sgpr(r.wave_offset), inline_int(8));
    a.sop1(Sop1::s_mov_b32, special(OperandKind::FlatScratchLo), sgpr(r.size));
  } else if (t.level == GfxLevel::Gfx9) {
    a.sop2(Sop2::s_add_u32, special(OperandKind::FlatScratchLo), sgpr(r.base), sgpr(r.wave_offset));
    a.sop2(Sop2::s_addc_u32, special(OperandKind::FlatScratchHi), sgpr(r.base + 1), inline_int(0));
  } else {
    const Optional<uint16_t> lo = hwreg_imm(t, hwreg::kFlatScratchLo);
    const Optional<uint16_t> hi = hwreg_imm(t, hwreg::kFlatScratchHi);
    if (!lo || !hi) [[unlikely]] {
      a.set_error(EncodeStatus::NotOnTarget);
      return FlatScratchInitStatus::Encoding;
    }
    a.sop2(Sop2::s_add_u32, sgpr(r.temp), sgpr(r.base), sgpr(r.wave_offset));
    a.sop2(Sop2::s_addc_u32, sgpr(r.temp + 1), sgpr(r.base + 1), inline_int(0));
    a.sopk(Sopk::s_setreg_b32, sgpr(r.temp), *lo);
    a.sopk(Sopk::s_setreg_b32, sgpr(r.temp + 1), *hi);
  }
  if (a.status() != EncodeStatus::Ok || before != EncodeStatus::Ok) [[unlikely]] return FlatScratchInitStatus::Encoding;
  return FlatScratchInitStatus::Ok;
}

}  // namespace hardware::amd_isa
