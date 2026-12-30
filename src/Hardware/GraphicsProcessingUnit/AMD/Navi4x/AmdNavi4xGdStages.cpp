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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdStages.hpp"

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"

namespace hardware::amd_navi4x::gd {

namespace e = gfx::enums;
namespace sf = emulation::softfloat;
using namespace gfx;

static_assert(amd_isa::tgsi_abi::kNggVsUserSgprs == kVsUserSgprs && amd_isa::tgsi_abi::kNggPsUserSgprs == kPsUserSgprs,
              "the user SGPRs of the compiler's NGG ABI");
static_assert(amd_isa::tgsi_abi::kMaxParams == kMaxParameters, "the attribute-ring parameters of the compiler's NGG ABI");
static_assert(kNggMaxPrimitives <= 511 && kNggMaxVertices <= 511 && kPrimitiveGroupSize <= 511, "the 9-bit GE_CNTL fields");

namespace {

constexpr uint32_t kShSpaceFirst = 0xB000, kShSpaceEnd = 0xC000;   // byte offsets of the SH registers (Navi4x.Registers.md)
constexpr uint32_t kColorFormatMrt0Mask = 0xF;

StageStatus common_checks(const gpu::ShaderMetadata& m, bool fragment, uint64_t code) {
  if (m.target[amd_isa::kTargetAbi] != amd_isa::kAbiTgsiNgg || m.target[amd_isa::kTargetWaveSize] != 32) [[unlikely]] return StageStatus::kWrongAbi;
  if ((m.stage == gpu::ShaderBackendStage::Fragment) != fragment) [[unlikely]] return StageStatus::kWrongStage;
  if ((code & (amd_isa::kShaderCodeAlignment - 1)) != 0 || m.code_bytes == 0) [[unlikely]] return StageStatus::kProgram;
  return StageStatus::kOk;
}

// build_program_registers' writes, all SH registers, appended to `out`.
StageStatus program_registers(const amd_isa::IsaTarget& target, const amd_isa::ShaderProgram& program, uint64_t code, RegList& out) {
  amd_isa::ProgramRegisters regs;
  amd_isa::ProgramError error;
  // PGM_HI is the preamble's (the high bits of the shader window), so only PGM_LO is written here.
  if (amd_isa::build_program_registers(target, program, code, false, &regs, &error) != amd_isa::ProgramStatus::Ok) [[unlikely]] {
    return StageStatus::kProgram;
  }
  for (const amd_isa::RegWrite& w : regs.view()) {
    if (w.address < kShSpaceFirst || w.address >= kShSpaceEnd || (w.address & 3) != 0) [[unlikely]] return StageStatus::kProgram;
    out.set(GfxReg{w.address, Space::kSh}, w.value);
  }
  return out.ok() ? StageStatus::kOk : StageStatus::kNoMemory;
}

uint16_t register_count(uint32_t value) { return static_cast<uint16_t>(value == 0 ? 1 : value > 0xFFFF ? 0xFFFF : value); }

}  // namespace

uint32_t vertex_parameters(const gpu::ShaderMetadata& vs) { return vs.target[amd_isa::kTargetParamExports]; }

StageStatus vertex_stage_registers(const amd_isa::IsaTarget& target, uint64_t code, const gpu::ShaderMetadata& vs, uint32_t cu_mask, RegList& out) {
  const StageStatus common = common_checks(vs, false, code);
  if (common != StageStatus::kOk) [[unlikely]] return common;
  if ((vs.target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagGsAllocReq) == 0 || vs.target[amd_isa::kTargetUserSgprs] != kVsUserSgprs) [[unlikely]] {
    return StageStatus::kWrongAbi;   // the hardware would wait for a GS_ALLOC_REQ the code never sends
  }
  if (vertex_parameters(vs) > kMaxParameters || vs.target[amd_isa::kTargetVgprCompCnt] > 3) [[unlikely]] return StageStatus::kTooMany;

  amd_isa::ShaderProgram p;
  p.stage = amd_isa::HwStage::Gs;
  p.ngg = true;
  p.wave32 = true;
  p.vgprs = register_count(vs.target[amd_isa::kTargetVgprs]);
  p.sgprs = register_count(vs.target[amd_isa::kTargetSgprs]);
  p.user_sgprs = static_cast<uint8_t>(kVsUserSgprs);
  p.vgpr_comp_cnt = 0;   // GS_VGPR_COMP_CNT: v0 (the GFX12 vertex indices) only, no primitive ID
  p.es_vgpr_comp_cnt = static_cast<uint8_t>(vs.target[amd_isa::kTargetVgprCompCnt]);
  p.lds_bytes = 0;       // a passthrough subgroup keeps nothing in LDS (11.4)
  p.cu_mask = cu_mask;
  p.code_bytes = vs.code_bytes;
  const StageStatus program = program_registers(target, p, code, out);
  if (program != StageStatus::kOk) [[unlikely]] return program;

  // Navi1x.md 11.1 as GFX12 lays it out: a vertex shader alone is the NGG GS stage in wave32; no HS, no real GS, no fast launch.
  out.set(kVgtShaderStagesEn, kVgtShaderStagesEn_GsW32En.place(1));
  out.set(kSpiShaderIdxFormat, kSpiShaderIdxFormat_Idx0ExportFormat.place(e::kSpiShaderFormat_SpiShader1comp));
  out.set(kSpiShaderPosFormat, kSpiShaderPosFormat_Pos0ExportFormat.place(e::kSpiShaderFormat_SpiShader4comp));
  out.set(kPaClVsOutCntl, 0);   // no point size, clip or cull distances exported
  out.set(kVgtPrimitiveidEn, 0);
  out.set(kVgtReuseOff, 0);
  out.set(kVgtDrawPayloadCntl, 0);
  // 11.3 / 11.4: the subgroup of a passthrough VS.
  out.set(kGeMaxOutputPerSubgroup, kGeMaxOutputPerSubgroup_MaxVertsPerSubgroup.place(kNggMaxVertices));
  out.set(kGeNggSubgrpCntl, kGeNggSubgrpCntl_PrimAmpFactor.place(1) | kGeNggSubgrpCntl_ThdsPerSubgrp.place(0));
  out.set(kVgtGsInstanceCnt, kVgtGsInstanceCnt_Cnt.place(1) | kVgtGsInstanceCnt_Enable.place(0));
  out.set(kVgtGsMaxVertOut, 0);
  out.set(kGeCntl, kGeCntl_PrimsPerSubgrp.place(kNggMaxPrimitives) | kGeCntl_VertsPerSubgrp.place(kNggMaxVertices) |
                       kGeCntl_PrimGrpSize.place(kPrimitiveGroupSize) | kGeCntl_DisPgSizeAdjustForStrip.place(1));
  out.set(kPaClNggCntl, kPaClNggCntl_VertexReuseDepth.place(kVertexReuseDepth));
  return out.ok() ? StageStatus::kOk : StageStatus::kNoMemory;
}

StageStatus pixel_stage_registers(const amd_isa::IsaTarget& target, uint64_t code, const gpu::ShaderMetadata& ps, uint32_t cu_mask, RegList& out) {
  const StageStatus common = common_checks(ps, true, code);
  if (common != StageStatus::kOk) [[unlikely]] return common;
  if (ps.target[amd_isa::kTargetUserSgprs] != kPsUserSgprs) [[unlikely]] return StageStatus::kWrongAbi;
  if (ps.target[amd_isa::kTargetPsInputs] > kMaxParameters) [[unlikely]] return StageStatus::kTooMany;
  const uint32_t col_format = ps.target[amd_isa::kTargetColorFormat];
  const uint32_t z_format = ps.target[amd_isa::kTargetZFormat];
  const uint32_t flags = ps.target[amd_isa::kTargetFlags];
  const bool writes_depth = (flags & amd_isa::kTargetFlagWritesDepth) != 0, kills = (flags & amd_isa::kTargetFlagKills) != 0;
  // One colour target, an 8-bit UNORM one (CB_COLOR0_INFO): MRT0 as FP16_ABGR or nothing; depth as 32_R or nothing.
  const uint32_t mrt0 = col_format & kColorFormatMrt0Mask;
  if ((col_format & ~kColorFormatMrt0Mask) != 0 || (mrt0 != 0 && mrt0 != e::kSpiShaderExFormat_SpiShaderFp16Abgr) ||
      (z_format != 0 && z_format != e::kSpiShaderExFormat_SpiShader32R) || writes_depth != (z_format != 0)) [[unlikely]] {
    return StageStatus::kFormat;
  }
  // SPI_PS_INPUT_ENA must enable at least one perspective or linear barycentric (Navi1x.md 11.5); the compiler always takes PERSP_CENTER.
  const uint32_t ena = ps.target[amd_isa::kTargetPsInputEna];
  if ((ena & 0x7Fu) == 0) [[unlikely]] return StageStatus::kWrongAbi;

  amd_isa::ShaderProgram p;
  p.stage = amd_isa::HwStage::Ps;
  p.wave32 = true;
  p.vgprs = register_count(ps.target[amd_isa::kTargetVgprs]);
  p.sgprs = register_count(ps.target[amd_isa::kTargetSgprs]);
  p.user_sgprs = static_cast<uint8_t>(kPsUserSgprs);
  p.cu_mask = cu_mask;
  p.code_bytes = ps.code_bytes;
  const StageStatus program = program_registers(target, p, code, out);
  if (program != StageStatus::kOk) [[unlikely]] return program;

  out.set(kSpiPsInputEna, ena);
  out.set(kSpiPsInputAddr, ena);
  out.set(kSpiPsInControl, kSpiPsInControl_PsW32En.place(1));
  // Position at the pixel centre; the front-face VGPR as all ones / zero (FRONT_FACE_ALL_BITS), as the compiler reads it.
  out.set(kSpiBarycCntl, kSpiBarycCntl_FrontFaceAllBits.place(1) | kSpiBarycCntl_PosFloatLocation.place(0));
  out.set(kSpiInterpControl0, 0);
  out.set(kSpiShaderZFormat, kSpiShaderZFormat_ZExportFormat.place(z_format));
  out.set(kSpiShaderColFormat, col_format);
  out.set(kCbShaderMask, mrt0 != 0 ? 0xFu : 0u);
  // A shader that kills or writes depth tests depth after it runs.
  const bool late = kills || writes_depth;
  out.set(kDbShaderControl, kDbShaderControl_ZOrder.place(late ? e::kZOrder_LateZ : e::kZOrder_EarlyZThenLateZ) |
                                kDbShaderControl_ZExportEnable.place(writes_depth) | kDbShaderControl_KillEnable.place(kills));
  return out.ok() ? StageStatus::kOk : StageStatus::kNoMemory;
}

StageStatus link_registers(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& ps, RegList& out) {
  const uint32_t params = vertex_parameters(vs), interp = ps.target[amd_isa::kTargetPsInputs];
  if (params > kMaxParameters || interp > kMaxParameters || vs.output_count > gpu::ShaderMetadata::kMaxOutputs ||
      ps.input_count > gpu::ShaderMetadata::kMaxInputs) [[unlikely]] {
    return StageStatus::kTooMany;
  }
  // VS_EXPORT_COUNT is the parameter count minus one; a shader without parameters exports none (NO_PC_EXPORT).
  out.set(kSpiShaderGsOutConfigPs, kSpiShaderGsOutConfigPs_VsExportCount.place(params == 0 ? 0 : params - 1) |
                                       kSpiShaderGsOutConfigPs_PrimExportCount.place(0) | kSpiShaderGsOutConfigPs_NoPcExport.place(params == 0) |
                                       kSpiShaderGsOutConfigPs_NumInterp.place(interp) | kSpiShaderGsOutConfigPs_NumPrimInterp.place(0));
  uint32_t cntl[kMaxParameters];
  for (uint32_t& c : cntl) c = kSpiPsInputCntl0_Offset.place(kParamDefault) | kSpiPsInputCntl0_DefaultVal.place(0);
  for (uint32_t i = 0; i < ps.input_count; ++i) {
    const gpu::ShaderLink& in = ps.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;   // a system value or an unused input
    if (in.location >= interp) [[unlikely]] return StageStatus::kTooMany;
    uint32_t offset = kParamDefault;
    for (uint32_t k = 0; k < vs.output_count; ++k) {
      const gpu::ShaderLink& o = vs.outputs[k];
      if (o.location != gpu::ShaderLink::kNoLocation && o.semantic == in.semantic && o.semantic_index == in.semantic_index) {
        if (o.location >= params) [[unlikely]] return StageStatus::kTooMany;
        offset = o.location;
        break;
      }
    }
    cntl[in.location] = kSpiPsInputCntl0_Offset.place(offset) | kSpiPsInputCntl0_DefaultVal.place(0) | kSpiPsInputCntl0_FlatShade.place(in.flat);
  }
  if (interp != 0) out.set_run(kSpiPsInputCntl0, ArrayView<const uint32_t>(cntl, interp));
  return out.ok() ? StageStatus::kOk : StageStatus::kNoMemory;
}

void point_line_registers(RegList& out) {
  out.set(kPaSuPointSize, kPaSuPointSize_Height.place(kOnePixelHalf12_4) | kPaSuPointSize_Width.place(kOnePixelHalf12_4));
  out.set(kPaSuPointMinmax, kPaSuPointMinmax_MinSize.place(kOnePixelHalf12_4) | kPaSuPointMinmax_MaxSize.place(kOnePixelHalf12_4));
  out.set(kPaSuLineCntl, kPaSuLineCntl_Width.place(kOnePixelHalf12_4));
  out.set(kPaScLineCntl, kPaScLineCntl_Dx10DiamondTestEna.place(1));
}

namespace {
constexpr uint32_t kHalf = 0x3F000000u, kOne = 0x3F800000u, kZero = 0;
constexpr uint32_t kLimit = 0x47000000u;   // 32768.0

// |a| <= limit and finite (a NaN compares unordered).
bool within(uint32_t a, uint32_t limit, sf::Env& env) {
  const sf::Order o = sf::compare(sf::Format::F32, sf::absolute(sf::Format::F32, a), limit, false, env);
  return o == sf::Order::Less || o == sf::Order::Equal;
}
bool depth_ok(uint32_t a, sf::Env& env) {
  const sf::Order low = sf::compare(sf::Format::F32, a, kZero, false, env), high = sf::compare(sf::Format::F32, a, kOne, false, env);
  return (low == sf::Order::Greater || low == sf::Order::Equal) && (high == sf::Order::Less || high == sf::Order::Equal);
}
uint32_t f32(uint64_t bits) { return static_cast<uint32_t>(bits); }
}  // namespace

Optional<ViewportWords> viewport_words(const ViewportBits& v) {
  sf::Env env;
  if (!within(v.x, kLimit, env) || !within(v.y, kLimit, env) || !within(v.width, kLimit, env) || !within(v.height, kLimit, env) ||
      !depth_ok(v.min_depth, env) || !depth_ok(v.max_depth, env)) [[unlikely]] {
    return {};
  }
  ViewportWords w;
  const uint32_t sx = f32(sf::mul(sf::Format::F32, v.width, kHalf, env)), sy = f32(sf::mul(sf::Format::F32, v.height, kHalf, env));
  w.vport[0] = sx;
  w.vport[1] = f32(sf::add(sf::Format::F32, v.x, sx, env));
  w.vport[2] = sy;
  w.vport[3] = f32(sf::add(sf::Format::F32, v.y, sy, env));
  w.vport[4] = f32(sf::sub(sf::Format::F32, v.max_depth, v.min_depth, env));
  w.vport[5] = v.min_depth;
  const bool ordered = sf::compare(sf::Format::F32, v.min_depth, v.max_depth, false, env) != sf::Order::Greater;
  w.zmin = ordered ? v.min_depth : v.max_depth;
  w.zmax = ordered ? v.max_depth : v.min_depth;
  return w;
}

bool viewport_float_registers(const ViewportBits& v, const Rect& scissor, RegList& out) {
  const Optional<ViewportWords> words = viewport_words(v);
  if (!words) [[unlikely]] return false;
  if (!viewport_registers(scissor, scissor, out)) [[unlikely]] return false;
  out.set_run(kPaClVportXscale, ArrayView<const uint32_t>(words->vport, 6));
  out.set(kPaScVportZmin0, words->zmin);
  out.set(kPaScVportZmax0, words->zmax);
  return out.ok();
}

}  // namespace hardware::amd_navi4x::gd
