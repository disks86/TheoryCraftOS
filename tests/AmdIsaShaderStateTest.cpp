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

// The shader state around a program (GcnShaderIsa.md 6.5, 7, 11.2, 11.4 to 11.7): scratch sizing and base registers, the FLAT_SCRATCH
// prologue, pixel shader inputs and outputs, the wave launch SGPR/VGPR layouts with their packed values, and the NGG and workgroup rules.
// Register values are worked out by hand from the companion's bit positions.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaLaunchState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaPixelState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaScratch.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;

namespace {

amdisatest::TestAllocator g_alloc;

// ---------------------------------------------------------------- scratch

void test_scratch_sizes() {
  CHECK(scratch_wave_granule(level(GfxLevel::Gfx10_3)) == 1024 && scratch_wave_granule(level(GfxLevel::Gfx11)) == 256);
  CHECK(scratch_bytes_per_wave(256, false) == Optional<uint32_t>(16384u) && scratch_bytes_per_wave(256, true) == Optional<uint32_t>(8192u));
  CHECK(!scratch_bytes_per_wave(0x08000000u, false) && scratch_bytes_per_wave(0x03FFFFFFu, false));

  // Granules rounded up, then made odd.
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx9), 16384) == Optional<uint32_t>(17u));
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx11), 16384) == Optional<uint32_t>(65u));
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx9), 1) == Optional<uint32_t>(1u));
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx9), 1025) == Optional<uint32_t>(3u));
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx9), 0) == Optional<uint32_t>(0u));
  // Field widths: 13 bits to GFX10.3, 15 on GFX11, 18 on GFX12 (and GFX12.5 compute).
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx9), 8191u * 1024) == Optional<uint32_t>(8191u));
  CHECK(!tmpring_wavesize(level(GfxLevel::Gfx9), 8192u * 1024));
  CHECK(!tmpring_wavesize(level(GfxLevel::Gfx11), 32768u * 256));   // 32769 granules: above 15 bits
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx11), 32767u * 256) == Optional<uint32_t>(32767u));
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx12), 32768u * 256) == Optional<uint32_t>(32769u));
  CHECK(tmpring_wavesize(level(GfxLevel::Gfx12_5), 256) == Optional<uint32_t>(1u));
  CHECK(!tmpring_wavesize(level(GfxLevel::Gfx11_7), 256) && !tmpring_wavesize(level(GfxLevel::Gfx13), 256));

  // Ring size: Vega 10 (16 CUs per SA, 1 SA per SE, 4 SEs) 2048 waves; a GFX11 part with 10 CUs, 2 SAs, 6 SEs: 3840 / 6 = 640.
  CHECK(scratch_ring_waves(level(GfxLevel::Gfx9), ScratchTopology{16, 1, 4}) == Optional<uint32_t>(2048u));
  CHECK(scratch_ring_waves(level(GfxLevel::Gfx11), ScratchTopology{10, 2, 6}) == Optional<uint32_t>(640u));
  CHECK(!scratch_ring_waves(level(GfxLevel::Gfx9), ScratchTopology{32, 2, 8}));   // 16384 does not fit WAVES
  CHECK(!scratch_ring_waves(level(GfxLevel::Gfx9), ScratchTopology{0, 1, 1}));
  CHECK(scratch_ring_bytes(level(GfxLevel::Gfx11), 640, 65, 6) == Optional<uint64_t>(640ull * 65 * 256 * 6));
  CHECK(scratch_ring_bytes(level(GfxLevel::Gfx9), 2048, 17, 4) == Optional<uint64_t>(2048ull * 17 * 1024));
  CHECK(!scratch_ring_bytes(level(GfxLevel::Gfx9), 2048, 17, 0));
  CHECK(!scratch_ring_bytes(level(GfxLevel::Gfx11), 4095, 0x3FFFF, 0xFFFFFFFFu));

  RegWrite w;
  CHECK(build_tmpring_size(level(GfxLevel::Gfx9), false, 2048, 16384, &w) == ProgramStatus::Ok);
  CHECK(w.address == 0x286E8 && w.value == (2048u | 17u << 12) && w.reg == ShaderReg::SpiTmpringSize);
  CHECK(build_tmpring_size(level(GfxLevel::Gfx12), true, 100, 1u << 20, &w) == ProgramStatus::Ok);
  CHECK(w.address == 0xB860 && w.value == (100u | 4097u << 12));
  CHECK(build_tmpring_size(level(GfxLevel::Gfx9), false, 4096, 0, &w) == ProgramStatus::TooMany);
  CHECK(build_tmpring_size(level(GfxLevel::Gfx9), false, 1, 8192u * 1024, &w) == ProgramStatus::TooMany);
  CHECK(build_tmpring_size(level(GfxLevel::Gfx13), true, 1, 0, &w) == ProgramStatus::NotOnLevel);
  CHECK(build_tmpring_size(level(GfxLevel::Gfx12_5), false, 1, 0, &w) == ProgramStatus::NotOnLevel);

  const uint32_t cur = 2048u | 17u << 12;
  CHECK(tmpring_can_update_in_place(level(GfxLevel::Gfx9), false, cur, 4000u | 17u << 12) == Optional<bool>(true));
  CHECK(tmpring_can_update_in_place(level(GfxLevel::Gfx9), false, cur, 2048u | 19u << 12) == Optional<bool>(false));
  CHECK(tmpring_can_update_in_place(level(GfxLevel::Gfx9), false, cur, 1000u | 17u << 12) == Optional<bool>(false));
  CHECK(!tmpring_can_update_in_place(level(GfxLevel::Gfx13), false, cur, cur));
}

void test_scratch_base() {
  ScratchBaseRegisters r;
  CHECK(scratch_base_registers(level(GfxLevel::Gfx11), false, 0x12'3456'7800ull, &r) == ProgramStatus::Ok);
  CHECK(r.lo.address == 0x286EC && r.lo.value == 0x12345678u && r.hi.address == 0x286F0 && r.hi.value == 0);
  // Address bits 39:8 in LO, 47:40 in HI.
  CHECK(scratch_base_registers(level(GfxLevel::Gfx12), true, 0x8000'0000'0100ull, &r) == ProgramStatus::Ok);
  CHECK(r.lo.address == 0xB840 && r.lo.value == 0x00000001u && r.hi.address == 0xB844 && r.hi.value == 0x80);
  CHECK(r.lo.reg == ShaderReg::ComputeDispatchScratchBaseLo && r.hi.reg == ShaderReg::ComputeDispatchScratchBaseHi);
  CHECK(scratch_base_registers(level(GfxLevel::Gfx12_5), true, 0x100, &r) == ProgramStatus::Ok);
  CHECK(scratch_base_registers(level(GfxLevel::Gfx11), false, 0x180, &r) == ProgramStatus::Misaligned);
  CHECK(scratch_base_registers(level(GfxLevel::Gfx11), false, 1ull << 48, &r) == ProgramStatus::AddressTooHigh);
  CHECK(scratch_base_registers(level(GfxLevel::Gfx10_3), true, 0x100, &r) == ProgramStatus::NotOnLevel);
  CHECK(scratch_base_registers(level(GfxLevel::Gfx12_5), false, 0x100, &r) == ProgramStatus::NotOnLevel);
  CHECK(has_scratch_offset_sgpr(level(GfxLevel::Gfx10_3)) && !has_scratch_offset_sgpr(level(GfxLevel::Gfx11)));
}

void test_flat_scratch() {
  CHECK(flat_scratch_kind(level(GfxLevel::Gfx6)) == FlatScratchKind::None);
  CHECK(flat_scratch_kind(level(GfxLevel::Gfx7)) == FlatScratchKind::Offset && flat_scratch_kind(level(GfxLevel::Gfx8)) == FlatScratchKind::Offset);
  CHECK(flat_scratch_kind(level(GfxLevel::Gfx9)) == FlatScratchKind::Absolute && flat_scratch_kind(level(GfxLevel::Gfx10_3)) == FlatScratchKind::Absolute);
  CHECK(flat_scratch_kind(cdna_target(Cdna::Gfx90a)) == FlatScratchKind::Absolute && flat_scratch_kind(cdna_target(Cdna::Gfx942)) == FlatScratchKind::Architected);
  CHECK(flat_scratch_kind(level(GfxLevel::Gfx11)) == FlatScratchKind::Architected && flat_scratch_kind(level(GfxLevel::Gfx13)) == FlatScratchKind::Architected);
  for (uint32_t k = 0; k <= static_cast<uint32_t>(FlatScratchKind::Architected); ++k)
    CHECK(flat_scratch_kind_name(static_cast<FlatScratchKind>(k))[0] != '?');

  CHECK(flat_scratch_init_sgpr(level(GfxLevel::Gfx7), 20) == Optional<uint32_t>(16u));
  CHECK(flat_scratch_init_sgpr(level(GfxLevel::Gfx8), 20) == Optional<uint32_t>(14u));
  CHECK(!flat_scratch_init_sgpr(level(GfxLevel::Gfx8), 5) && !flat_scratch_init_sgpr(level(GfxLevel::Gfx9), 20));

  const Optional<FlatScratchValues> v = flat_scratch_offset_values(0x1234500, 48);
  CHECK(v && v->hi == 0x12345 && v->lo == 48);
  CHECK(!flat_scratch_offset_values(0x1234501, 48) && !flat_scratch_offset_values(1ull << 40, 4));

  // GFX9: s_add_u32 flat_scratch_lo, s4, s5 ; s_addc_u32 flat_scratch_hi, s5, 0. SOP2 = 0b10 [31:30], op [29:23], sdst [22:16],
  // ssrc1 [15:8], ssrc0 [7:0]; s_add_u32 is 0 and s_addc_u32 4, FLAT_SCRATCH 102/103, inline 0 is 128.
  {
    AmdIsaAssembler a(g_alloc, level(GfxLevel::Gfx9));
    CHECK(emit_flat_scratch_init(a, FlatScratchInitRegs{4, 5, 0, 0}) == FlatScratchInitStatus::Ok);
    CHECK(a.size() == 2 && a.words()[0] == 0x80660504u && a.words()[1] == 0x82678005u);
  }
  // GFX10: the sum goes to s[10:11], then two s_setreg_b32 of hardware registers 20 and 21 (all 32 bits).
  {
    const IsaTarget t = level(GfxLevel::Gfx10);
    AmdIsaAssembler a(g_alloc, t);
    CHECK(emit_flat_scratch_init(a, FlatScratchInitRegs{4, 6, 0, 10}) == FlatScratchInitStatus::Ok);
    AmdIsaAssembler e(g_alloc, t);
    e.sop2(Sop2::s_add_u32, sgpr(10), sgpr(4), sgpr(6));
    e.sop2(Sop2::s_addc_u32, sgpr(11), sgpr(5), inline_int(0));
    e.sopk(Sopk::s_setreg_b32, sgpr(10), 0xF814);   // (32 - 1) << 11 | 20
    e.sopk(Sopk::s_setreg_b32, sgpr(11), 0xF815);
    CHECK(e.status() == EncodeStatus::Ok && a.size() == 4 && e.size() == 4);
    for (uint32_t i = 0; i < 4 && i < a.size(); ++i) CHECK(a.words()[i] == e.words()[i]);
    CHECK(a.words()[0] == 0x800A0604u && a.words()[1] == 0x820B8005u);
  }
  // GFX8 (offset kind): s_lshr_b32 flat_scratch_hi, s3, 8 ; s_mov_b32 flat_scratch_lo, s4.
  {
    AmdIsaAssembler a(g_alloc, level(GfxLevel::Gfx8));
    CHECK(emit_flat_scratch_init(a, FlatScratchInitRegs{0, 3, 4, 0}) == FlatScratchInitStatus::Ok && a.size() == 2);
    AmdIsaAssembler e(g_alloc, level(GfxLevel::Gfx8));
    e.sop2(Sop2::s_lshr_b32, special(OperandKind::FlatScratchHi), sgpr(3), inline_int(8));
    e.sop1(Sop1::s_mov_b32, special(OperandKind::FlatScratchLo), sgpr(4));
    CHECK(e.size() == 2 && a.words()[0] == e.words()[0] && a.words()[1] == e.words()[1]);
    CHECK((a.words()[0] >> 16 & 0x7F) == 103 && (a.words()[1] >> 16 & 0x7F) == 102);
  }
  {
    AmdIsaAssembler a(g_alloc, level(GfxLevel::Gfx7));
    CHECK(emit_flat_scratch_init(a, FlatScratchInitRegs{}) == FlatScratchInitStatus::NotOnLevel && a.size() == 0);
    AmdIsaAssembler b(g_alloc, level(GfxLevel::Gfx11));
    CHECK(emit_flat_scratch_init(b, FlatScratchInitRegs{}) == FlatScratchInitStatus::NotNeeded && b.size() == 0);
    AmdIsaAssembler c(g_alloc, level(GfxLevel::Gfx6));
    CHECK(emit_flat_scratch_init(c, FlatScratchInitRegs{}) == FlatScratchInitStatus::NotNeeded);
    // An SGPR beyond the operand space: the assembler refuses it.
    AmdIsaAssembler d(g_alloc, level(GfxLevel::Gfx9));
    CHECK(emit_flat_scratch_init(d, FlatScratchInitRegs{200, 5, 0, 0}) == FlatScratchInitStatus::Encoding);
  }
}

// ---------------------------------------------------------------- pixel shader

void test_ps_inputs() {
  using namespace ps_input;
  const PsInputLayout l = ps_input_layout(kPerspCenter | kPosZFloat | kFrontFace | kAncillary);
  CHECK(l.first_vgpr[1] == 0 && l.first_vgpr[10] == 2 && l.first_vgpr[12] == 3 && l.first_vgpr[13] == 4 && l.vgpr_count == 5);
  CHECK(l.first_vgpr[0] == PsInputLayout::kNoVgpr && l.first_vgpr[15] == PsInputLayout::kNoVgpr);
  const PsInputLayout all = ps_input_layout(kAll);
  CHECK(all.vgpr_count == 24 && all.first_vgpr[3] == 6 && all.first_vgpr[4] == 9 && all.first_vgpr[7] == 15 && all.first_vgpr[15] == 23);
  CHECK(ps_input_vgprs(3) == 3 && ps_input_vgprs(7) == 1 && ps_input_vgprs(16) == 0);

  CHECK(ps_inputs_for(level(GfxLevel::Gfx9), 0)->ena == kLineStippleTex && ps_inputs_for(level(GfxLevel::Gfx9), 0)->addr == kLineStippleTex);
  CHECK(ps_inputs_for(level(GfxLevel::Gfx12), 0)->ena == kPerspCenter);
  CHECK(ps_inputs_for(level(GfxLevel::Gfx10), kPosWFloat)->ena == (kPosWFloat | kPerspCenter));
  CHECK(ps_inputs_for(level(GfxLevel::Gfx10), kPosWFloat | kPerspSample)->ena == (kPosWFloat | kPerspSample));
  CHECK(ps_inputs_for(level(GfxLevel::Gfx10), kLinearCenter | kFrontFace)->ena == (kLinearCenter | kFrontFace));
  CHECK(ps_inputs_for(level(GfxLevel::Gfx10), kFrontFace)->ena == (kFrontFace | kLineStippleTex));
  CHECK(!ps_inputs_for(level(GfxLevel::Gfx10), 1u << 16) && !ps_inputs_for(level(GfxLevel::Gfx13), 0));

  CHECK(check_ps_inputs(level(GfxLevel::Gfx10), PsInputs{kPerspCenter, kPerspCenter | kPerspSample}) == ProgramStatus::Ok);
  CHECK(check_ps_inputs(level(GfxLevel::Gfx10), PsInputs{kPerspCenter | kPerspSample, kPerspCenter}) == ProgramStatus::NotAllowed);
  CHECK(check_ps_inputs(level(GfxLevel::Gfx10), PsInputs{kPosXFloat, kPosXFloat}) == ProgramStatus::NotAllowed);
  CHECK(check_ps_inputs(level(GfxLevel::Gfx10), PsInputs{kPosWFloat | kLinearCenter, kPosWFloat | kLinearCenter}) == ProgramStatus::NotAllowed);
  CHECK(check_ps_inputs(level(GfxLevel::Gfx10), PsInputs{kPerspCenter, kPerspCenter | 1u << 20}) == ProgramStatus::NotAllowed);
  CHECK(check_ps_inputs(level(GfxLevel::Gfx11_7), PsInputs{kPerspCenter, kPerspCenter}) == ProgramStatus::NotOnLevel);

  PsInputRegisters r;
  CHECK(build_ps_input_registers(level(GfxLevel::Gfx10), PsInputs{0x22, 0x23}, 0, &r) == ProgramStatus::Ok);
  CHECK(r.ena.address == 0x286CC && r.ena.value == 0x22 && r.addr.address == 0x286D0 && r.addr.value == 0x23);
  CHECK(build_ps_input_registers(level(GfxLevel::Gfx12), PsInputs{0x22, 0x22}, 2, &r) == ProgramStatus::Ok);
  CHECK(r.ena.address == 0x2865C && r.ena.value == (0x22u | 2u << 16) && r.addr.address == 0x28660 && r.addr.value == 0x22);
  ProgramError e;
  CHECK(build_ps_input_registers(level(GfxLevel::Gfx11), PsInputs{0x22, 0x22}, 1, &r, &e) == ProgramStatus::Register);
  CHECK(e.reg == ShaderReg::SpiPsInputEna && e.field == RegField::CoverageToShaderSelect && e.status == RegStatus::NoField);
  CHECK(build_ps_input_registers(level(GfxLevel::Gfx12), PsInputs{0x22, 0x22}, 4, &r, &e) == ProgramStatus::Register);
  CHECK(e.status == RegStatus::ValueTooLarge);
  CHECK(build_ps_input_registers(level(GfxLevel::Gfx10), PsInputs{0x100, 0x100}, 0, &r) == ProgramStatus::NotAllowed);

  const uint32_t anc = 2u << 2 | 1u << 4 | 5u << 8 | 0x3FFFu << 16;
  const PsAncillary a11 = decode_ps_ancillary(level(GfxLevel::Gfx11), anc);
  const PsAncillary a12 = decode_ps_ancillary(level(GfxLevel::Gfx12), anc);
  CHECK(a11.vrs_rate_x == 2 && a11.vrs_rate_y == 1 && a11.sample_id == 5 && a11.layer == 0x1FFF && a12.layer == 0x3FFF);
  CHECK(decode_ps_fixed_position(0x00200010u).x == 0x10 && decode_ps_fixed_position(0x00200010u).y == 0x20);
  CHECK(ps_front_facing(0x3F800000u) && ps_front_facing(1u) && !ps_front_facing(0) && !ps_front_facing(0x80000000u));
  CHECK(!ps_front_facing(0xBF800000u) && !ps_front_facing(0x7FC00000u) && ps_front_facing(0x7F800000u));
  CHECK(ps_iter_mask(1) == Optional<uint8_t>(uint8_t{0xFF}) && ps_iter_mask(2) == Optional<uint8_t>(uint8_t{0x55}));
  CHECK(ps_iter_mask(4) == Optional<uint8_t>(uint8_t{0x11}) && ps_iter_mask(8) == Optional<uint8_t>(uint8_t{0x01}));
  CHECK(!ps_iter_mask(3) && !ps_iter_mask(16) && !ps_iter_mask(0));
}

void test_ps_outputs() {
  CHECK(cb_shader_mask_nibble(SpiExportFormat::R32) == 1 && cb_shader_mask_nibble(SpiExportFormat::GR32) == 3);
  CHECK(cb_shader_mask_nibble(SpiExportFormat::AR32) == 9 && cb_shader_mask_nibble(SpiExportFormat::Uint16Abgr) == 0xF);
  CHECK(cb_shader_mask_nibble(SpiExportFormat::Abgr32) == 0xF && cb_shader_mask_nibble(SpiExportFormat::Zero) == 0);
  CHECK(export_format_16bit(SpiExportFormat::Fp16Abgr) && export_format_16bit(SpiExportFormat::Sint16Abgr) && !export_format_16bit(SpiExportFormat::Abgr32));
  const IsaTarget tahiti = *target_for_chip(Chip::Tahiti);
  CHECK(export_channel_mask(tahiti, SpiExportFormat::Zero) == 1 && export_channel_mask(level(GfxLevel::Gfx6), SpiExportFormat::Zero) == 0);
  CHECK(export_channel_mask(tahiti, SpiExportFormat::AR32) == 9 && export_channel_mask(level(GfxLevel::Gfx9), SpiExportFormat::GR32) == 3);
  for (uint32_t f = 0; f <= 9; ++f) CHECK(spi_export_format_name(static_cast<SpiExportFormat>(f))[0] != '?');

  CHECK(z_export_format(PsDepthOutputs{}) == SpiExportFormat::Zero);
  CHECK(z_export_format(PsDepthOutputs{true, false, false, false}) == SpiExportFormat::R32);
  CHECK(z_export_format(PsDepthOutputs{true, true, false, false}) == SpiExportFormat::GR32);
  CHECK(z_export_format(PsDepthOutputs{false, true, false, false}) == SpiExportFormat::GR32);
  CHECK(z_export_format(PsDepthOutputs{true, false, false, true}) == SpiExportFormat::AR32);
  CHECK(z_export_format(PsDepthOutputs{false, false, true, false}) == SpiExportFormat::Abgr32);
  CHECK(z_export_format(PsDepthOutputs{false, true, false, true}) == SpiExportFormat::Abgr32);

  SpiExportFormat mrt[8] = {SpiExportFormat::Abgr32, SpiExportFormat::Fp16Abgr, SpiExportFormat::Zero, SpiExportFormat::AR32,
                            SpiExportFormat::Zero,   SpiExportFormat::Zero,     SpiExportFormat::Zero, SpiExportFormat::Zero};
  PsOutputRegisters o;
  CHECK(build_ps_output_registers(level(GfxLevel::Gfx9), SpiExportFormat::R32, mrt, &o) == ProgramStatus::Ok);
  CHECK(o.z_format.address == 0x28710 && o.z_format.value == 1 && o.col_format.address == 0x28714 && o.col_format.value == 0x3049u);
  CHECK(o.cb_shader_mask == 0x90FFu);
  CHECK(build_ps_output_registers(level(GfxLevel::Gfx12), SpiExportFormat::Abgr32, mrt, &o) == ProgramStatus::Ok);
  CHECK(o.z_format.address == 0x28650 && o.z_format.value == 9 && o.col_format.address == 0x28654);
  CHECK(build_ps_output_registers(level(GfxLevel::Gfx9), SpiExportFormat::Fp16Abgr, mrt, &o) == ProgramStatus::NotAllowed);
  mrt[7] = static_cast<SpiExportFormat>(10);
  CHECK(build_ps_output_registers(level(GfxLevel::Gfx9), SpiExportFormat::Zero, mrt, &o) == ProgramStatus::NotAllowed);
  CHECK(build_ps_output_registers(level(GfxLevel::Gfx13), SpiExportFormat::Zero, mrt, &o) == ProgramStatus::NotOnLevel);

  // The empty export.
  PsExportNeeds n;
  Optional<ExportArgs> x = empty_ps_export(level(GfxLevel::Gfx9), n);
  CHECK(x && x->target == 9 && x->enable == 0 && x->done && x->vm);
  CHECK(!empty_ps_export(level(GfxLevel::Gfx10), n) && !empty_ps_export(level(GfxLevel::Gfx11), n));
  n.discard = true;
  x = empty_ps_export(level(GfxLevel::Gfx10_3), n);
  CHECK(x && x->target == 9 && x->vm);
  x = empty_ps_export(level(GfxLevel::Gfx11), n);
  CHECK(x && x->target == 0 && x->enable == 0 && x->done && !x->vm);
  n.discard = false;
  n.dcc_decompress = true;
  CHECK(empty_ps_export(level(GfxLevel::Gfx11), n) && !empty_ps_export(level(GfxLevel::Gfx12), n));
  n.dcc_decompress = false;
  n.dual_source = true;
  CHECK(empty_ps_export(level(GfxLevel::Gfx12), n));
  n.has_color_or_depth = true;
  CHECK(!empty_ps_export(level(GfxLevel::Gfx6), n));
  // The exports encode on their levels.
  const GfxLevel export_levels[] = {GfxLevel::Gfx6, GfxLevel::Gfx9, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx12};
  for (const GfxLevel lv : export_levels) {
    PsExportNeeds need;
    need.pops = true;
    const Optional<ExportArgs> args = empty_ps_export(level(lv), need);
    AmdIsaAssembler a(g_alloc, level(lv));
    CHECK(args.has_value());
    if (args) a.exp(*args);
    CHECK(a.status() == EncodeStatus::Ok && a.size() == 2);
  }
}

void test_ps_control() {
  RegWrite w;
  PsInputControl c;
  c.offset = 5;
  c.flat_shade = true;
  c.fp16_interp_mode = true;
  CHECK(build_ps_input_control(level(GfxLevel::Gfx9), 3, c, &w) == ProgramStatus::Ok);
  CHECK(w.address == 0x28650 && w.value == (5u | 1u << 10 | 1u << 19));
  ProgramError e;
  CHECK(build_ps_input_control(level(GfxLevel::Gfx7), 0, c, &w, &e) == ProgramStatus::Register && e.field == RegField::Fp16InterpMode);
  PsInputControl d;
  d.use_default = true;
  d.default_val = 3;
  d.offset = 40;   // ignored with use_default
  CHECK(build_ps_input_control(level(GfxLevel::Gfx6), 31, d, &w) == ProgramStatus::Ok && w.value == 0x320u && w.address == 0x28644u + 124);
  d.rotate_pc_ptr = true;
  CHECK(build_ps_input_control(level(GfxLevel::Gfx10), 0, d, &w) == ProgramStatus::Register);
  CHECK(build_ps_input_control(level(GfxLevel::Gfx10_3), 0, d, &w) == ProgramStatus::Ok && w.value == (0x320u | 1u << 11));
  d.rotate_pc_ptr = false;
  d.prim_attr = true;
  CHECK(build_ps_input_control(level(GfxLevel::Gfx10_3), 0, d, &w) == ProgramStatus::Register);
  CHECK(build_ps_input_control(level(GfxLevel::Gfx12), 1, d, &w) == ProgramStatus::Ok && w.address == 0x28668 && w.value == (0x320u | 1u << 12));
  CHECK(build_ps_input_control(level(GfxLevel::Gfx12), 32, d, &w) == ProgramStatus::TooMany);
  d.default_val = 4;
  CHECK(build_ps_input_control(level(GfxLevel::Gfx12), 0, d, &w) == ProgramStatus::NotAllowed);
  PsInputControl big;
  big.offset = 32;
  CHECK(build_ps_input_control(level(GfxLevel::Gfx12), 0, big, &w) == ProgramStatus::NotAllowed);
  CHECK(build_ps_input_control(level(GfxLevel::Gfx12_5), 0, PsInputControl{}, &w) == ProgramStatus::NotOnLevel);

  PsInControlRegisters r;
  PsInControl ic;
  ic.num_interp = 4;
  ic.wave32 = true;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx10), ic, &r) == ProgramStatus::Ok);
  CHECK(r.count == 1 && r.writes[0].address == 0x286D8 && r.writes[0].value == (4u | 1u << 15));
  CHECK(build_ps_in_control(level(GfxLevel::Gfx9), ic, &r) == ProgramStatus::NotAllowed);
  ic.wave32 = false;
  ic.param_gen = true;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx10_3), ic, &r) == ProgramStatus::Register);   // GFX10.3 has no PARAM_GEN
  CHECK(build_ps_in_control(level(GfxLevel::Gfx9), ic, &r) == ProgramStatus::Ok && r.writes[0].value == (4u | 1u << 6));
  // GFX11: PARAM_GEN forced on when there are no inputs and the shader uses LDS.
  PsInControl lds;
  lds.uses_lds = true;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx11), lds, &r) == ProgramStatus::Ok && r.writes[0].value == 1u << 6);
  CHECK(build_ps_in_control(level(GfxLevel::Gfx10), lds, &r) == ProgramStatus::Ok && r.writes[0].value == 0);
  lds.num_prim_interp = 2;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx11), lds, &r) == ProgramStatus::Ok && r.writes[0].value == 2u << 9);
  CHECK(build_ps_in_control(level(GfxLevel::Gfx10), lds, &r) == ProgramStatus::Register);
  // GFX12: the counts move to SPI_SHADER_GS_OUT_CONFIG_PS.
  PsInControl g;
  g.num_interp = 4;
  g.num_prim_interp = 1;
  g.vs_export_count = 3;
  g.wave32 = true;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx12), g, &r) == ProgramStatus::Ok && r.count == 2 && r.view().size() == 2);
  CHECK(r.writes[0].address == 0x28640 && r.writes[0].value == 1u << 15);
  CHECK(r.writes[1].address == 0xB0C4 && r.writes[1].value == (3u | 4u << 11 | 1u << 17));
  CHECK(build_ps_in_control(level(GfxLevel::Gfx11), g, &r) == ProgramStatus::NotAllowed);
  g.vs_export_count = 32;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx12), g, &r) == ProgramStatus::Register);
  g.vs_export_count = 0;
  g.num_interp = 33;
  CHECK(build_ps_in_control(level(GfxLevel::Gfx12), g, &r) == ProgramStatus::TooMany);
  CHECK(build_ps_in_control(level(GfxLevel::Gfx13), PsInControl{}, &r) == ProgramStatus::NotOnLevel);
}

// ---------------------------------------------------------------- launch state

void expect_system(const SgprLayout& l, const SysSgpr* values, uint32_t count, uint8_t first) {
  CHECK(l.system_count == count);
  for (uint32_t i = 0; i < count && i < l.system_count; ++i) CHECK(l.system[i].value == values[i] && l.system[i].sgpr == first + i);
}

void test_launch_sgprs() {
  SgprLayout l;
  LaunchOptions o;
  o.user_sgprs = 4;
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::MergedHs, o, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::DriverLo, SysSgpr::DriverHi, SysSgpr::TessOffchipOffset, SysSgpr::MergedWaveInfo, SysSgpr::TessFactorOffset,
                         SysSgpr::ScratchOffset, SysSgpr::Unused, SysSgpr::Unused};
    expect_system(l, v, 8, 0);
    CHECK(l.user_base == 8 && l.total == 12);
  }
  CHECK(launch_sgprs(level(GfxLevel::Gfx11), LaunchStage::MergedHs, o, &l) == ProgramStatus::Ok && l.find(SysSgpr::TcsWaveId) == Optional<uint8_t>(uint8_t{5}));
  CHECK(!l.find(SysSgpr::ScratchOffset));
  CHECK(launch_sgprs(level(GfxLevel::Gfx10), LaunchStage::MergedGs, o, &l) == ProgramStatus::Ok && l.find(SysSgpr::GsVsRingOffset) == Optional<uint8_t>(uint8_t{2}));
  o.ngg = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx10), LaunchStage::MergedGs, o, &l) == ProgramStatus::Ok && l.find(SysSgpr::GsTgInfo) == Optional<uint8_t>(uint8_t{2}));
  CHECK(l.find(SysSgpr::ScratchOffset) == Optional<uint8_t>(uint8_t{5}) && l.find(SysSgpr::TessOffchipOffset) == Optional<uint8_t>(uint8_t{4}));
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::MergedGs, o, &l) == ProgramStatus::NotAllowed);
  o.ngg = false;
  CHECK(launch_sgprs(level(GfxLevel::Gfx11), LaunchStage::MergedGs, o, &l) == ProgramStatus::Ok);
  CHECK(l.find(SysSgpr::GsTgInfo) == Optional<uint8_t>(uint8_t{2}) && l.find(SysSgpr::AttrRingOffset) == Optional<uint8_t>(uint8_t{5}));

  // Legacy VS with streamout buffers 0 and 2 and scratch: config, write index, offset 0, offset 2, scratch offset after s0-s3.
  LaunchOptions vs;
  vs.user_sgprs = 4;
  vs.streamout = true;
  vs.streamout_buffers = 0x5;
  vs.scratch = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx8), LaunchStage::LegacyVs, vs, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::StreamoutConfig, SysSgpr::StreamoutWriteIndex, SysSgpr::StreamoutOffset0, SysSgpr::StreamoutOffset2,
                         SysSgpr::ScratchOffset};
    expect_system(l, v, 5, 4);
    CHECK(l.user_base == 0 && l.total == 9);
  }
  LaunchOptions tes;
  tes.user_sgprs = 2;
  tes.scratch = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx10_3), LaunchStage::TesAsVs, tes, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::Unused, SysSgpr::TessOffchipOffset, SysSgpr::ScratchOffset};
    expect_system(l, v, 3, 2);
  }
  CHECK(launch_sgprs(level(GfxLevel::Gfx7), LaunchStage::TesAsEs, tes, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::TessOffchipOffset, SysSgpr::Unused, SysSgpr::EsGsRingOffset, SysSgpr::ScratchOffset};
    expect_system(l, v, 4, 2);
  }
  LaunchOptions plain;
  plain.user_sgprs = 3;
  CHECK(launch_sgprs(level(GfxLevel::Gfx6), LaunchStage::LegacyGs, plain, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::GsVsRingOffset, SysSgpr::GsWaveId};
    expect_system(l, v, 2, 3);
    CHECK(l.total == 5);
  }
  CHECK(launch_sgprs(level(GfxLevel::Gfx8), LaunchStage::Hs, plain, &l) == ProgramStatus::Ok && l.find(SysSgpr::TessFactorOffset) == Optional<uint8_t>(uint8_t{4}));
  CHECK(launch_sgprs(level(GfxLevel::Gfx8), LaunchStage::Ls, plain, &l) == ProgramStatus::Ok && l.system_count == 0 && l.total == 3);
  CHECK(launch_sgprs(level(GfxLevel::Gfx8), LaunchStage::Es, plain, &l) == ProgramStatus::Ok && l.find(SysSgpr::EsGsRingOffset) == Optional<uint8_t>(uint8_t{3}));

  LaunchOptions ps;
  ps.user_sgprs = 1;
  ps.pops = true;
  ps.provoking_vertex = true;
  ps.scratch = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx10_3), LaunchStage::Ps, ps, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::PrimMask, SysSgpr::PopsCollisionWaveId, SysSgpr::ProvokingVertexInfo, SysSgpr::ScratchOffset};
    expect_system(l, v, 4, 1);
  }
  CHECK(launch_sgprs(level(GfxLevel::Gfx11), LaunchStage::Ps, ps, &l) == ProgramStatus::NotAllowed);
  CHECK(launch_sgprs(level(GfxLevel::Gfx10), LaunchStage::Ps, ps, &l) == ProgramStatus::NotAllowed);   // provoking vertex from GFX10.3
  ps.pops = false;
  CHECK(launch_sgprs(level(GfxLevel::Gfx11), LaunchStage::Ps, ps, &l) == ProgramStatus::Ok && l.system_count == 2 && !l.find(SysSgpr::ScratchOffset));

  LaunchOptions cs;
  cs.user_sgprs = 2;
  cs.tgid_x = cs.tgid_z = cs.tg_size = cs.scratch = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx10), LaunchStage::Cs, cs, &l) == ProgramStatus::Ok);
  {
    const SysSgpr v[] = {SysSgpr::WorkgroupIdX, SysSgpr::WorkgroupIdZ, SysSgpr::ThreadGroupInfo, SysSgpr::ScratchOffset};
    expect_system(l, v, 4, 2);
  }
  CHECK(launch_sgprs(level(GfxLevel::Gfx12), LaunchStage::Cs, cs, &l) == ProgramStatus::Ok && l.system_count == 1 &&
        l.system[0].value == SysSgpr::ThreadGroupInfo && l.total == 3);
  CHECK(launch_sgprs(level(GfxLevel::Gfx12_5), LaunchStage::Cs, cs, &l) == ProgramStatus::Ok);
  CHECK(launch_sgprs(level(GfxLevel::Gfx12_5), LaunchStage::Ps, LaunchOptions{}, &l) == ProgramStatus::NotOnLevel);
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::Es, LaunchOptions{}, &l) == ProgramStatus::NotOnLevel);
  CHECK(launch_sgprs(level(GfxLevel::Gfx11), LaunchStage::LegacyVs, LaunchOptions{}, &l) == ProgramStatus::NotOnLevel);
  CHECK(launch_sgprs(level(GfxLevel::Gfx8), LaunchStage::MergedHs, LaunchOptions{}, &l) == ProgramStatus::NotOnLevel);
  LaunchOptions bad;
  bad.user_sgprs = 33;
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::Ps, bad, &l) == ProgramStatus::TooMany);
  bad.user_sgprs = 0;
  bad.streamout = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::Ps, bad, &l) == ProgramStatus::NotAllowed);
  bad.streamout = false;
  bad.streamout_buffers = 1;
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::LegacyVs, bad, &l) == ProgramStatus::NotAllowed);
  bad.streamout_buffers = 0;
  bad.tgid_x = true;
  CHECK(launch_sgprs(level(GfxLevel::Gfx9), LaunchStage::Ps, bad, &l) == ProgramStatus::NotAllowed);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(LaunchStage::Cs); ++s) CHECK(launch_stage_name(static_cast<LaunchStage>(s))[0] != '?');
  for (uint32_t s = 0; s <= static_cast<uint32_t>(SysSgpr::ThreadGroupInfo); ++s) CHECK(sys_sgpr_name(static_cast<SysSgpr>(s))[0] != '?');

  const Gfx12WorkgroupIds ids = decode_gfx12_workgroup_ids(0x00050003u, 7u << 25 | 1u, 42);
  CHECK(ids.x == 42 && ids.y == 3 && ids.z == 5 && ids.wave_in_group == 7);
}

bool layout_is(const Optional<VgprLayout>& l, uint8_t base, const SysVgpr* v, uint8_t count) {
  if (!l || l->base != base || l->count != count) return false;
  for (uint32_t i = 0; i < count; ++i)
    if (l->v[i] != v[i]) return false;
  return true;
}

void test_launch_vgprs() {
  using S = SysVgpr;
  VgprOptions o;
  o.hw = HwStage::Vs;
  o.comp_cnt = 2;
  {
    const S v[] = {S::VertexId, S::InstanceId, S::PrimitiveId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx8), VgprStage::Vertex, o), 0, v, 3));
  }
  o.comp_cnt = 3;
  CHECK(!launch_vgprs(level(GfxLevel::Gfx8), VgprStage::Vertex, o));   // v3 is unused on GFX6-9
  {
    const S v[] = {S::VertexId, S::User, S::PrimitiveId, S::InstanceId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx10), VgprStage::Vertex, o), 0, v, 4));
  }
  CHECK(!launch_vgprs(level(GfxLevel::Gfx11), VgprStage::Vertex, o));   // no legacy VS
  o.ngg = true;
  {
    const S v[] = {S::VertexId, S::User, S::User, S::InstanceId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx11), VgprStage::Vertex, o), 5, v, 4));
    CHECK(!launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Vertex, o));
  }
  o.ngg = false;
  o.hw = HwStage::Gs;
  o.comp_cnt = 1;
  {
    const S v[] = {S::VertexId, S::InstanceId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Vertex, o), 5, v, 2));
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx12), VgprStage::Vertex, o), 3, v, 2));
    o.comp_cnt = 2;
    CHECK(!launch_vgprs(level(GfxLevel::Gfx12), VgprStage::Vertex, o));
    o.hw = HwStage::Es;
    o.comp_cnt = 1;
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx6), VgprStage::Vertex, o), 0, v, 2));
    CHECK(!launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Vertex, o));
  }
  o.hw = HwStage::Hs;
  o.comp_cnt = 3;
  {
    const S v[] = {S::VertexId, S::User, S::User, S::InstanceId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx11), VgprStage::Vertex, o), 2, v, 4));
    const S v10[] = {S::VertexId, S::RelPatchId, S::User, S::InstanceId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx10_3), VgprStage::Vertex, o), 2, v10, 4));
    CHECK(!launch_vgprs(level(GfxLevel::Gfx8), VgprStage::Vertex, o));
  }
  o.hw = HwStage::Ls;
  o.comp_cnt = 2;
  {
    const S v[] = {S::VertexId, S::RelPatchId, S::InstanceId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx7), VgprStage::Vertex, o), 0, v, 3));
  }
  // TES.
  o.hw = HwStage::Vs;
  o.comp_cnt = 3;
  {
    const S v[] = {S::TessU, S::TessV, S::RelPatchId, S::PatchId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx8), VgprStage::TessEval, o), 0, v, 4));
    o.hw = HwStage::Gs;
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx12), VgprStage::TessEval, o), 3, v, 4));
    o.hw = HwStage::Hs;
    CHECK(!launch_vgprs(level(GfxLevel::Gfx10), VgprStage::TessEval, o));
  }
  // HS and GS inputs.
  o.hw = HwStage::Hs;
  {
    const S v[] = {S::PatchId, S::TcsRelIds};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx6), VgprStage::Hs, o), 0, v, 2));
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx12), VgprStage::Hs, o), 0, v, 2));
  }
  o.hw = HwStage::Gs;
  {
    const S v[] = {S::VtxOffset0, S::VtxOffset1, S::PrimitiveId, S::VtxOffset2, S::VtxOffset3, S::VtxOffset4, S::VtxOffset5, S::GsInvocationId};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx8), VgprStage::Gs, o), 0, v, 8));
    const S v9[] = {S::VtxOffsets01, S::VtxOffsets23, S::PrimitiveId, S::GsInvocationId, S::VtxOffsets45};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Gs, o), 0, v9, 5));
    o.comp_cnt = 1;
    const S v9b[] = {S::VtxOffsets01, S::VtxOffsets23, S::None, S::None, S::VtxOffsets45};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx10), VgprStage::Gs, o), 0, v9b, 5));
    o.ngg_passthrough = true;
    const S pt[] = {S::NggPrimExport, S::VtxOffsets23, S::None, S::None, S::VtxOffsets45};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx11), VgprStage::Gs, o), 0, pt, 5));
    CHECK(!launch_vgprs(level(GfxLevel::Gfx12), VgprStage::Gs, o) && !launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Gs, o));
    o.ngg_passthrough = false;
    o.comp_cnt = 2;
    const S v12[] = {S::VtxOffsets012, S::PrimitiveId, S::VtxOffsets345};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx12), VgprStage::Gs, o), 0, v12, 3));
    o.comp_cnt = 3;
    CHECK(!launch_vgprs(level(GfxLevel::Gfx12), VgprStage::Gs, o));
    o.hw = HwStage::Vs;
    CHECK(!launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Gs, o));
  }
  // Compute.
  o.comp_cnt = 2;
  {
    const S v[] = {S::LocalIdX, S::LocalIdY, S::LocalIdZ};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Cs, o), 0, v, 3));
    const S p[] = {S::LocalIdPacked};
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx11), VgprStage::Cs, o), 0, p, 1));
    CHECK(layout_is(launch_vgprs(cdna_target(Cdna::Gfx90a), VgprStage::Cs, o), 0, p, 1));
    CHECK(layout_is(launch_vgprs(level(GfxLevel::Gfx12_5), VgprStage::Cs, o), 0, p, 1));
    CHECK(!packed_work_item_ids(cdna_target(Cdna::Gfx908)) && !packed_work_item_ids(level(GfxLevel::Gfx10_3)));
    o.comp_cnt = 3;
    CHECK(!launch_vgprs(level(GfxLevel::Gfx9), VgprStage::Cs, o));
  }
  CHECK(!launch_vgprs(level(GfxLevel::Gfx12_5), VgprStage::Hs, o));
  CHECK(merged_hs_ls_vgpr_base(0) == 0 && merged_hs_ls_vgpr_base(5) == 2);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(SysVgpr::LocalIdPacked); ++s) CHECK(sys_vgpr_name(static_cast<SysVgpr>(s))[0] != '?');

  CHECK(pack_work_item_id(WorkItemId{5, 6, 7}) == Optional<uint32_t>(5u | 6u << 10 | 7u << 20));
  CHECK(!pack_work_item_id(WorkItemId{1024, 0, 0}) && !pack_work_item_id(WorkItemId{0, 0, 1024}));
  const WorkItemId back = unpack_work_item_id(1023u | 512u << 10 | 1u << 20 | 3u << 30);
  CHECK(back.x == 1023 && back.y == 512 && back.z == 1);
}

void test_packed_values() {
  const MergedWaveInfo mwi{10, 20, 3, 2, 4};
  CHECK(pack_merged_wave_info(mwi) == Optional<uint32_t>(0x4203140Au));
  const MergedWaveInfo m2 = unpack_merged_wave_info(0x4203140Au);
  CHECK(m2.es_threads == 10 && m2.gs_threads == 20 && m2.gs_wave_id == 3 && m2.wave_index == 2 && m2.waves == 4);
  CHECK(!pack_merged_wave_info(MergedWaveInfo{0, 0, 0, 0, 16}) && !pack_merged_wave_info(MergedWaveInfo{0, 0, 0, 16, 0}));

  CHECK(pack_gs_tg_info(GsTgInfo{5, 100, 200}) == Optional<uint32_t>(5u | 100u << 12 | 200u << 22));
  const GsTgInfo tg = unpack_gs_tg_info(5u | 100u << 12 | 200u << 22 | 1u << 31);
  CHECK(tg.ordered_wave_id == 5 && tg.vertices == 100 && tg.primitives == 200);
  CHECK(!pack_gs_tg_info(GsTgInfo{0, 512, 0}) && !pack_gs_tg_info(GsTgInfo{4096, 0, 0}) && !pack_gs_tg_info(GsTgInfo{0, 0, 512}));

  CHECK(pack_thread_group_info(level(GfxLevel::Gfx10), ThreadGroupInfo{4, 3}) == Optional<uint32_t>(0xC4u));
  CHECK(pack_thread_group_info(level(GfxLevel::Gfx10_3), ThreadGroupInfo{4, 3}) == Optional<uint32_t>(4u | 3u << 20));
  CHECK(pack_thread_group_info(level(GfxLevel::Gfx11_5), ThreadGroupInfo{4, 31}) == Optional<uint32_t>(4u | 31u << 20));
  CHECK(!pack_thread_group_info(level(GfxLevel::Gfx11), ThreadGroupInfo{4, 32}) && pack_thread_group_info(level(GfxLevel::Gfx9), ThreadGroupInfo{4, 63}));
  CHECK(!pack_thread_group_info(level(GfxLevel::Gfx12), ThreadGroupInfo{4, 1}) && pack_thread_group_info(level(GfxLevel::Gfx12), ThreadGroupInfo{4, 0}) == Optional<uint32_t>(4u));
  CHECK(!pack_thread_group_info(level(GfxLevel::Gfx9), ThreadGroupInfo{64, 0}));
  const ThreadGroupInfo ti = unpack_thread_group_info(level(GfxLevel::Gfx10_3), 4u | 3u << 20 | 0x3Fu << 6);
  CHECK(ti.waves == 4 && ti.wave_id == 3);
  CHECK(unpack_thread_group_info(level(GfxLevel::Gfx12), 0xFFFFFFFFu).wave_id == 0);

  CHECK(pack_gs_attr_offset(1024, 7) == Optional<uint32_t>(2u | 7u << 16) && gs_attr_offset_bytes(2u | 7u << 16) == 1024);
  CHECK(!pack_gs_attr_offset(100, 0) && !pack_gs_attr_offset(0x8000u * 512, 0));
  CHECK(tcs_wave_id(0xFFu) == 7 && prim_mask_barycentric_optimisation(1u << 31) && !prim_mask_barycentric_optimisation(0x7FFFFFFFu));

  const uint32_t pops = 5u | 9u << 16 | 3u << 28 | 1u << 31;
  const Optional<PopsCollision> p9 = decode_pops_collision(level(GfxLevel::Gfx9), pops);
  const Optional<PopsCollision> p10 = decode_pops_collision(level(GfxLevel::Gfx10_3), pops);
  CHECK(p9 && p9->current_wave == 5 && p9->newest_overlapped == 9 && p9->packer == 1 && p9->overlapped);
  CHECK(p10 && p10->packer == 3);
  CHECK(!decode_pops_collision(level(GfxLevel::Gfx8), pops) && !decode_pops_collision(level(GfxLevel::Gfx11), pops));

  // GS vertex offsets.
  const uint32_t v10[3] = {0x00020001u, 0x00040003u, 0x00060005u};
  const Optional<GsVertexOffsets> g10 = decode_gs_vertex_offsets(level(GfxLevel::Gfx10), v10, 0x502u);
  CHECK(g10 && g10->offset[0] == 1 && g10->offset[3] == 4 && g10->offset[5] == 6 && g10->invocation_id == 2 && g10->edge_flags == 5);
  uint32_t enc[3] = {};
  CHECK(g10 && encode_gs_vertex_offsets(level(GfxLevel::Gfx10), *g10, enc) && enc[0] == v10[0] && enc[1] == v10[1] && enc[2] == v10[2]);
  const uint32_t v12[3] = {1u | 2u << 9 | 3u << 18 | 4u << 27, 4u | 5u << 9 | 6u << 18, 0};
  const Optional<GsVertexOffsets> g12 = decode_gs_vertex_offsets(level(GfxLevel::Gfx12), v12, 0);
  CHECK(g12 && g12->offset[0] == 1 && g12->offset[2] == 3 && g12->offset[3] == 4 && g12->offset[5] == 6 && g12->invocation_id == 4);
  CHECK(g12 && encode_gs_vertex_offsets(level(GfxLevel::Gfx12), *g12, enc) && enc[0] == v12[0] && enc[1] == v12[1] && enc[2] == 0);
  GsVertexOffsets wide;
  wide.offset[1] = 256;
  CHECK(!encode_gs_vertex_offsets(level(GfxLevel::Gfx12), wide, enc) && encode_gs_vertex_offsets(level(GfxLevel::Gfx11), wide, enc));
  wide.offset[1] = 0;
  wide.invocation_id = 32;
  CHECK(!encode_gs_vertex_offsets(level(GfxLevel::Gfx12), wide, enc));
  CHECK(!decode_gs_vertex_offsets(level(GfxLevel::Gfx8), v10, 0) && !encode_gs_vertex_offsets(level(GfxLevel::Gfx8), wide, enc));

  CHECK(strip_adjacency_vertex(level(GfxLevel::Gfx8), 0, true) == 4 && strip_adjacency_vertex(level(GfxLevel::Gfx8), 1, true) == 5);
  CHECK(strip_adjacency_vertex(level(GfxLevel::Gfx9), 2, true) == 0 && strip_adjacency_vertex(level(GfxLevel::Gfx9), 5, true) == 3);
  CHECK(strip_adjacency_vertex(level(GfxLevel::Gfx8), 2, false) == 2 && strip_adjacency_vertex(level(GfxLevel::Gfx10), 2, true) == 2);
}

void test_ngg() {
  NggPrimitive p;
  p.vertex[0] = 1;
  p.vertex[1] = 2;
  p.vertex[2] = 3;
  p.edge[0] = p.edge[2] = true;
  CHECK(ngg_prim_export(level(GfxLevel::Gfx10), p) == Optional<uint32_t>(1u | 1u << 9 | 2u << 10 | 3u << 20 | 1u << 29));
  CHECK(ngg_prim_export(level(GfxLevel::Gfx11_7), p) == Optional<uint32_t>(1u | 1u << 9 | 2u << 10 | 3u << 20 | 1u << 29));
  CHECK(ngg_prim_export(level(GfxLevel::Gfx12), p) == Optional<uint32_t>(1u | 1u << 8 | 2u << 9 | 3u << 18 | 1u << 26));
  p.null = true;
  const Optional<uint32_t> w = ngg_prim_export(level(GfxLevel::Gfx12), p);
  CHECK(w && (*w >> 31) == 1);
  const Optional<NggPrimitive> d = decode_ngg_prim_export(level(GfxLevel::Gfx12), *w);
  CHECK(d && d->vertex[0] == 1 && d->vertex[1] == 2 && d->vertex[2] == 3 && d->edge[0] && !d->edge[1] && d->edge[2] && d->null);
  const Optional<NggPrimitive> d10 = decode_ngg_prim_export(level(GfxLevel::Gfx11), 511u | 1u << 19 | 300u << 20);
  CHECK(d10 && d10->vertex[0] == 511 && d10->vertex[1] == 0 && d10->edge[1] && d10->vertex[2] == 300 && !d10->null);
  p.vertex[1] = 512;
  CHECK(!ngg_prim_export(level(GfxLevel::Gfx10), p));
  p.vertex[1] = 256;
  CHECK(!ngg_prim_export(level(GfxLevel::Gfx12), p) && ngg_prim_export(level(GfxLevel::Gfx11), p));
  CHECK(!ngg_prim_export(level(GfxLevel::Gfx9), p) && !decode_ngg_prim_export(level(GfxLevel::Gfx13), 0));

  Optional<NggAllocation> a = ngg_allocation(level(GfxLevel::Gfx10), 0, 0);
  CHECK(a && a->vertices == 1 && a->primitives == 1 && a->degenerate && a->m0 == (1u | 1u << 12));
  a = ngg_allocation(level(GfxLevel::Gfx10), 12, 0);
  CHECK(a && a->degenerate && a->vertices == 1);
  a = ngg_allocation(level(GfxLevel::Gfx10_3), 0, 0);
  CHECK(a && a->vertices == 0 && a->primitives == 0 && !a->degenerate && a->m0 == 0);
  a = ngg_allocation(level(GfxLevel::Gfx11), 5, 0);
  CHECK(a && a->vertices == 0 && a->m0 == 0);
  a = ngg_allocation(level(GfxLevel::Gfx11), 64, 32);
  CHECK(a && a->m0 == (64u | 32u << 12) && !a->degenerate);
  CHECK(!ngg_allocation(level(GfxLevel::Gfx9), 1, 1) && !ngg_allocation(level(GfxLevel::Gfx11), 3000, 1));
  CHECK(!ngg_allocation(level(GfxLevel::Gfx11), 0x10000, 1));
  CHECK(kNggWorkaroundPositionNan == 0x7FC00000u);

  CHECK(ngg_max_primitives(level(GfxLevel::Gfx10)) == Optional<uint32_t>(256u) && ngg_max_primitives(level(GfxLevel::Gfx11)) == Optional<uint32_t>(252u));
  CHECK(ngg_max_primitives(level(GfxLevel::Gfx12)) == Optional<uint32_t>(256u) && !ngg_max_primitives(level(GfxLevel::Gfx9)));
  CHECK(!ngg_max_primitives(level(GfxLevel::Gfx11_7)) && !ngg_max_primitives(level(GfxLevel::Gfx13)));

  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Compute, 32, 32, 1, false) == ProgramStatus::Ok);
  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Compute, 32, 32, 2, false) == ProgramStatus::TooMany);
  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Compute, 0, 1, 1, false) == ProgramStatus::NotAllowed);
  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Compute, 65536, 65536, 1, false) == ProgramStatus::TooMany);
  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Compute, 1024, 1024, 1024, false) == ProgramStatus::TooMany);
  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Compute, 64, 1, 1, true) == ProgramStatus::NotAllowed);
  CHECK(check_workgroup(level(GfxLevel::Gfx10), WorkgroupKind::Ngg, 16, 16, 1, true) == ProgramStatus::Ok);
  CHECK(check_workgroup(level(GfxLevel::Gfx10), WorkgroupKind::Ngg, 17, 16, 1, true) == ProgramStatus::TooMany);
  CHECK(check_workgroup(level(GfxLevel::Gfx9), WorkgroupKind::Ngg, 1, 1, 1, false) == ProgramStatus::NotOnLevel);
  CHECK(waves_per_workgroup(100, false) == 2 && waves_per_workgroup(100, true) == 4 && waves_per_workgroup(64, false) == 1);

  ComputeThreadRegisters c;
  CHECK(build_compute_num_threads(level(GfxLevel::Gfx9), 8, 8, 1, &c) == ProgramStatus::Ok);
  CHECK(c.x.address == 0xB81C && c.x.value == 8 && c.y.address == 0xB820 && c.y.value == 8 && c.z.address == 0xB824 && c.z.value == 1);
  ProgramError e;
  CHECK(build_compute_num_threads(level(GfxLevel::Gfx12), 8192, 1, 1, &c, &e) == ProgramStatus::Register && e.reg == ShaderReg::ComputeNumThreadX);
  CHECK(build_compute_num_threads(level(GfxLevel::Gfx11), 8192, 1, 1, &c) == ProgramStatus::Ok && c.x.value == 8192);
  CHECK(build_compute_num_threads(level(GfxLevel::Gfx12_5), 1024, 1, 1, &c) == ProgramStatus::Ok);
  CHECK(build_compute_num_threads(level(GfxLevel::Gfx13), 1, 1, 1, &c) == ProgramStatus::NotOnLevel);
}

}  // namespace

int main() {
  test_scratch_sizes();
  test_scratch_base();
  test_flat_scratch();
  test_ps_inputs();
  test_ps_outputs();
  test_ps_control();
  test_launch_sgprs();
  test_launch_vgprs();
  test_packed_values();
  test_ngg();
  CHECK(g_alloc.live == 0);
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaShaderStateTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaShaderStateTest: all passed\n");
  return 0;
}
