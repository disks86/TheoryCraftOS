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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a4xx {

namespace sf = emulation::softfloat;
namespace cs = adreno_cs;
using cs::StreamWriter;
using cs::WriterError;
using formats::ApiFormat;

namespace {

namespace sb = cs::enums::a4xx_state_block;
namespace st = cs::enums::a4xx_state_type;

void reject(StreamWriter& out) { out.reject(WriterError::BadArgument); }

void load(StreamWriter& out, uint32_t block, uint32_t type, uint32_t dst, uint32_t units, ArrayView<const uint32_t> data) {
  cs::LoadState state;
  state.block = block;
  state.type = type;
  state.source = cs::LoadStateSource::Direct;
  state.dst_offset = dst;
  state.num_units = units;
  cs::load_state(out, state, data);
}

void load_indirect(StreamWriter& out, uint32_t block, uint32_t type, uint32_t dst, uint32_t units, uint32_t address) {
  cs::LoadState state;
  state.block = block;
  state.type = type;
  state.source = cs::LoadStateSource::Indirect;
  state.dst_offset = dst;
  state.num_units = units;
  state.ext_address = address;
  cs::load_state(out, state, ArrayView<const uint32_t>());
}

constexpr uint32_t kBlendFactors[] = {
    enums::adreno_rb_blend_factor::kFactorZero,          enums::adreno_rb_blend_factor::kFactorOne,
    enums::adreno_rb_blend_factor::kFactorSrcColor,      enums::adreno_rb_blend_factor::kFactorOneMinusSrcColor,
    enums::adreno_rb_blend_factor::kFactorSrcAlpha,      enums::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha,
    enums::adreno_rb_blend_factor::kFactorDstColor,      enums::adreno_rb_blend_factor::kFactorOneMinusDstColor,
    enums::adreno_rb_blend_factor::kFactorDstAlpha,      enums::adreno_rb_blend_factor::kFactorOneMinusDstAlpha,
    enums::adreno_rb_blend_factor::kFactorConstantColor, enums::adreno_rb_blend_factor::kFactorOneMinusConstantColor,
    enums::adreno_rb_blend_factor::kFactorConstantAlpha, enums::adreno_rb_blend_factor::kFactorOneMinusConstantAlpha,
    enums::adreno_rb_blend_factor::kFactorSrcAlphaSaturate,
};
constexpr uint32_t kBlendOps[] = {
    enums::a3xx_rb_blend_opcode::kBlendDstPlusSrc, enums::a3xx_rb_blend_opcode::kBlendSrcMinusDst, enums::a3xx_rb_blend_opcode::kBlendDstMinusSrc,
    enums::a3xx_rb_blend_opcode::kBlendMinDstSrc,  enums::a3xx_rb_blend_opcode::kBlendMaxDstSrc,
};
// LogicOp (the GL order) to a3xx_rop_code by name.
constexpr uint32_t kRopCodes[] = {
    enums::a3xx_rop_code::kRopClear,       enums::a3xx_rop_code::kRopAnd,          enums::a3xx_rop_code::kRopAndReverse,
    enums::a3xx_rop_code::kRopCopy,        enums::a3xx_rop_code::kRopAndInverted,  enums::a3xx_rop_code::kRopNoop,
    enums::a3xx_rop_code::kRopXor,         enums::a3xx_rop_code::kRopOr,           enums::a3xx_rop_code::kRopNor,
    enums::a3xx_rop_code::kRopEquiv,       enums::a3xx_rop_code::kRopInvert,       enums::a3xx_rop_code::kRopOrReverse,
    enums::a3xx_rop_code::kRopCopyInverted, enums::a3xx_rop_code::kRopOrInverted, enums::a3xx_rop_code::kRopNand,
    enums::a3xx_rop_code::kRopSet,
};
static_assert(sizeof(kRopCodes) / sizeof(kRopCodes[0]) == 16);

constexpr uint32_t polygon_mode_code(PolygonMode mode) {
  return mode == PolygonMode::Point  ? enums::adreno_pa_su_sc_draw::kPcDrawPoints
         : mode == PolygonMode::Line ? enums::adreno_pa_su_sc_draw::kPcDrawLines
                                     : enums::adreno_pa_su_sc_draw::kPcDrawTriangles;
}

uint32_t stencil_fields(const StencilFace& f, const driver::RegisterField& func, const driver::RegisterField& fail,
                        const driver::RegisterField& zpass, const driver::RegisterField& zfail) {
  return func.place(static_cast<uint32_t>(f.func)) | fail.place(static_cast<uint32_t>(f.fail)) | zpass.place(static_cast<uint32_t>(f.zpass)) |
         zfail.place(static_cast<uint32_t>(f.zfail));
}

uint32_t refmask(const StencilFace& f) {
  return 0xff000000u | reg::kRbStencilrefmask_Stencilwritemask.place(f.write_mask) | reg::kRbStencilrefmask_Stencilmask.place(f.value_mask) |
         reg::kRbStencilrefmask_Stencilref.place(f.reference);
}

}  // namespace

// --- binary32 helpers ---

uint32_t float_to_half(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::convert(sf::Format::F32, sf::Format::F16, value, env)) & 0xffff;
}

uint32_t float_to_fixed(uint32_t value, uint32_t bits, uint32_t fraction, bool is_signed) {
  sf::Env env;
  const uint64_t r = sf::to_integer_saturating(sf::Format::F32, value, sf::Rounding::TowardZero, bits, !is_signed, fraction, env);
  return bits >= 32 ? static_cast<uint32_t>(r) : static_cast<uint32_t>(r) & ((uint32_t{1} << bits) - 1);
}

uint32_t float_to_scaled(uint32_t value, int32_t lo, int32_t hi, uint32_t scale, uint32_t bits, bool is_signed) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) [[unlikely]] return 0;
  const uint64_t lo_f = sf::from_int(sf::Format::F32, lo, env);
  const uint64_t hi_f = sf::from_int(sf::Format::F32, hi, env);
  uint64_t v = value;
  if (sf::compare(sf::Format::F32, v, lo_f, false, env) == sf::Order::Less) v = lo_f;
  if (sf::compare(sf::Format::F32, v, hi_f, false, env) == sf::Order::Greater) v = hi_f;
  const uint64_t scaled = sf::mul(sf::Format::F32, v, sf::from_int(sf::Format::F32, scale, env), env);
  return float_to_fixed(static_cast<uint32_t>(scaled), bits, 0, is_signed);
}

// --- blocks ---

uint32_t texture_block(Stage stage) {
  constexpr uint32_t kBlocks[] = {sb::kSb4VsTex, sb::kSb4HsTex, sb::kSb4DsTex, sb::kSb4GsTex, sb::kSb4FsTex, sb::kSb4CsTex};
  return kBlocks[static_cast<uint32_t>(stage) % 6];
}

uint32_t shader_block(Stage stage) {
  constexpr uint32_t kBlocks[] = {sb::kSb4VsShader, sb::kSb4HsShader, sb::kSb4DsShader, sb::kSb4GsShader, sb::kSb4FsShader, sb::kSb4CsShader};
  return kBlocks[static_cast<uint32_t>(stage) % 6];
}

Optional<uint32_t> ssbo_block(Stage stage) {
  if (stage == Stage::Fragment) return sb::kSb4Ssbo;
  if (stage == Stage::Compute) return sb::kSb4CsSsbo;
  return Optional<uint32_t>();
}

// --- Batch start ---

void emit_uche_invalidate(StreamWriter& out) {
  const uint32_t values[] = {0, 0x12};
  out.write_registers(reg::kUcheInvalidate0, ArrayView<const uint32_t>(values, 2));
}

void emit_batch_start(StreamWriter& out) {
  out.write_register(reg::kRbbmPerfctrCtl, 1);
  out.write_register(reg::kGrasDebugEcoControl, 0);
  out.write_register(reg::kSpModeControl, 0x1e);
  out.write_register(reg::kTpl1TpModeControl, 0x3a);
  out.write_register(reg::kUnknown0d01, 1);
  out.write_register(reg::kUnknown0e42, 0);
  out.write_register(reg::kUcheCacheWaysVfd, 7);
  out.write_register(reg::kUcheCacheModeControl, 0);
  emit_uche_invalidate(out);
  out.write_register(reg::kHlsqModeControl, 3);
  out.write_register(reg::kUnknown0cc5, 6);
  out.write_register(reg::kUnknown0cc6, 0);
  out.write_register(reg::kUnknown0ec2, 0x40000);
  out.write_register(reg::kUnknown2001, 0);
  out.invalidate_state(0x1000);
  out.write_register(reg::kUnknown20ef, 0);
  const uint32_t zero[4] = {0, 0, 0, 0};
  emit_blend_color(out, zero);
  const uint32_t unknown_2152[6] = {0, 0, 0, 0, 0, 0};
  out.write_registers(reg::kUnknown2152, ArrayView<const uint32_t>(unknown_2152, 6));
  out.write_register(reg::kUnknown21c3, 0x1d);
  out.write_register(reg::kPcGsParam, 0);
  out.write_register(reg::kUnknown21e6, 1);
  out.write_register(reg::kPcHsParam, 0);
  out.write_register(reg::kUnknown22d7, 0);
  out.write_register(reg::kTpl1TpTexOffset, 0);
  out.write_register(reg::kTpl1TpTexCount, reg::kTpl1TpTexCount_Vs.place(16));
  out.write_register(reg::kTpl1TpFsTexCount, 16);
  cs::disable_all_draw_state_groups(out);
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbRenderingPass) |
                                              reg::kGrasScControl_MsaaDisable.place(1) |
                                              reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne));
  out.write_register(reg::kRbMsaaControl, reg::kRbMsaaControl_Disable.place(1) | reg::kRbMsaaControl_Samples.place(enums::a3xx_msaa_samples::kMsaaOne));
  out.write_register(reg::kGrasClGbClipAdj, 0);
  out.write_register(reg::kRbAlphaControl, reg::kRbAlphaControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncAlways));
  out.write_register(reg::kRbFsOutput, reg::kRbFsOutput_SampleMask.place(0xffff));
  out.write_register(reg::kGrasAlphaControl, 0);
}

// --- CP_LOAD_STATE4 ---

void emit_shader_load(StreamWriter& out, Stage stage, uint32_t address, uint32_t units) {
  if (units == 0 || address == 0 || (address & 3) != 0) [[unlikely]] return reject(out);
  load_indirect(out, shader_block(stage), st::kSt4Shader, 0, units, address);
}

void emit_shader_inline(StreamWriter& out, Stage stage, ArrayView<const uint32_t> code) {
  constexpr uint32_t kUnitDwords = kShaderUnitBytes / 4;
  if (code.empty() || code.size() % kUnitDwords != 0) [[unlikely]] return reject(out);
  load(out, shader_block(stage), st::kSt4Shader, 0, static_cast<uint32_t>(code.size() / kUnitDwords), code);
}

void emit_constants(StreamWriter& out, Stage stage, uint32_t first, ArrayView<const uint32_t> values) {
  if (values.empty() || values.size() % 4 != 0) [[unlikely]] return reject(out);
  load(out, shader_block(stage), st::kSt4Constants, first, static_cast<uint32_t>(values.size() / 4), values);
}

void emit_constants_indirect(StreamWriter& out, Stage stage, uint32_t first, uint32_t vec4_count, uint32_t address) {
  if (vec4_count == 0 || first % kConstantUnitVec4 != 0 || vec4_count % kConstantUnitVec4 != 0) [[unlikely]] return reject(out);
  load_indirect(out, shader_block(stage), st::kSt4Constants, first, vec4_count, address);
}

void emit_buffer_addresses(StreamWriter& out, Stage stage, uint32_t first, ArrayView<const uint32_t> addresses) {
  if (addresses.empty() || addresses.size() > kMaxAddressConstants) [[unlikely]] return reject(out);
  uint32_t values[kMaxAddressConstants];
  const uint32_t n = static_cast<uint32_t>(addresses.size());
  const uint32_t padded = (n + 3) & ~3u;
  for (uint32_t i = 0; i < padded; ++i) values[i] = i < n ? addresses[i] : 0xffffffffu;
  load(out, shader_block(stage), st::kSt4Constants, first, padded / 4, ArrayView<const uint32_t>(values, padded));
}

void emit_samplers(StreamWriter& out, Stage stage, ArrayView<const uint32_t> samplers, bool textures_used) {
  if (samplers.size() % reg::kTexSampDwords != 0 || samplers.size() > kMaxSamplers * reg::kTexSampDwords) [[unlikely]] return reject(out);
  uint32_t count = static_cast<uint32_t>(samplers.size() / reg::kTexSampDwords);
  if (count == 0 && !textures_used) return;
  if (count == 0) count = 1;
  const uint32_t padded = (count + 1) & ~1u;   // pairs (section 16)
  uint32_t values[(kMaxSamplers + 1) * reg::kTexSampDwords];
  for (uint32_t i = 0; i < padded * reg::kTexSampDwords; ++i) values[i] = i < samplers.size() ? samplers[i] : 0;
  load(out, texture_block(stage), st::kSt4Shader, 0, padded, ArrayView<const uint32_t>(values, padded * reg::kTexSampDwords));
}

void emit_textures(StreamWriter& out, Stage stage, ArrayView<const uint32_t> descriptors) {
  if (descriptors.empty() || descriptors.size() % reg::kTexConstDwords != 0 || descriptors.size() > kMaxTextureSlots * reg::kTexConstDwords)
      [[unlikely]]
    return reject(out);
  load(out, texture_block(stage), st::kSt4Constants, 0, static_cast<uint32_t>(descriptors.size() / reg::kTexConstDwords), descriptors);
}

void emit_border_color_base(StreamWriter& out, Stage stage, uint32_t address) {
  constexpr uint32_t kRegisters[] = {reg::kTpl1TpVsBorderColorBaseAddr, reg::kTpl1TpHsBorderColorBaseAddr, reg::kTpl1TpDsBorderColorBaseAddr,
                                     reg::kTpl1TpGsBorderColorBaseAddr, reg::kTpl1TpFsBorderColorBaseAddr, reg::kTpl1TpCsBorderColorBaseAddr};
  if (address == 0 || (address & 3) != 0) [[unlikely]] return reject(out);
  out.write_register(kRegisters[static_cast<uint32_t>(stage) % 6], address);
}

void emit_texture_counts(StreamWriter& out, const TextureCounts& c) {
  out.write_register(reg::kTpl1TpTexCount, reg::kTpl1TpTexCount_Vs.place(c.vs) | reg::kTpl1TpTexCount_Hs.place(c.hs) |
                                               reg::kTpl1TpTexCount_Ds.place(c.ds) | reg::kTpl1TpTexCount_Gs.place(c.gs));
  out.write_register(reg::kTpl1TpFsTexCount, reg::kTpl1TpFsTexCount_Fs.place(c.fs) | reg::kTpl1TpFsTexCount_Cs.place(c.cs_images ? 0x80 : c.cs));
}

void emit_ssbos(StreamWriter& out, Stage stage, ArrayView<const uint32_t> part0, ArrayView<const uint32_t> part1) {
  const Optional<uint32_t> block = ssbo_block(stage);
  if (!block) [[unlikely]] return reject(out);
  if (part0.empty() || part0.size() % reg::kSsbo0Dwords != 0 || part1.size() % reg::kSsbo1Dwords != 0) [[unlikely]] return reject(out);
  const uint64_t n = part0.size() / reg::kSsbo0Dwords;
  if (n != part1.size() / reg::kSsbo1Dwords || n > kMaxSsboSlots) [[unlikely]] return reject(out);
  load(out, *block, st::kSt4Shader, 0, static_cast<uint32_t>(n), part0);
  load(out, *block, st::kSt4Constants, 0, static_cast<uint32_t>(n), part1);
}

// --- Vertex input ---

uint32_t vertex_input_components(const VertexInputs& inputs) {
  uint32_t total = 0;
  for (const VertexAttribute& a : inputs.attributes) total += static_cast<uint32_t>(__builtin_popcount(a.write_mask & 0xfu));
  return total;
}

void emit_vertex_fetch(StreamWriter& out, const VertexInputs& inputs) {
  const uint64_t n = inputs.attributes.size();
  if (n > kMaxVertexSlots) [[unlikely]] return reject(out);
  const bool sysvals = inputs.vertex_id_regid != kRegidNone || inputs.instance_id_regid != kRegidNone || inputs.vertex_count_regid != kRegidNone;
  // Check everything before the first packet, so a refused input appends nothing.
  for (const VertexAttribute& a : inputs.attributes) {
    const Optional<VertexFetch> fetch = vertex_format(a.format);
    if (!fetch || a.stride >= (1u << reg::kVfdFetchInstr0_Bufstride.bits) || (a.write_mask & 0xf) == 0 || a.size == 0 || a.address == 0) [[unlikely]]
      return reject(out);
    const uint32_t bytes = format_block(a.format).bytes;
    if (bytes == 0 || bytes > 16 || a.divisor >= (1u << reg::kVfdFetchInstr3_Steprate.bits)) [[unlikely]] return reject(out);
  }
  if (n == 0 && inputs.dummy_address == 0) [[unlikely]] return reject(out);

  uint32_t slots = 0;
  for (uint64_t i = 0; i < n; ++i) {
    const VertexAttribute& a = inputs.attributes[i];
    const VertexFetch fetch = *vertex_format(a.format);
    const uint32_t bytes = format_block(a.format).bytes;
    const bool switch_next = i + 1 < n || sysvals;
    const uint32_t fetch_regs[4] = {
        reg::kVfdFetchInstr0_Fetchsize.place(bytes - 1) | reg::kVfdFetchInstr0_Bufstride.place(a.stride) |
            reg::kVfdFetchInstr0_Instanced.place(a.instanced) | reg::kVfdFetchInstr0_Switchnext.place(switch_next),
        a.address,
        a.size,
        reg::kVfdFetchInstr3_Steprate.place(a.divisor ? a.divisor : 1),
    };
    out.write_registers(reg::kVfdFetchInstr0(slots), ArrayView<const uint32_t>(fetch_regs, 4));
    out.write_register(reg::kVfdDecodeInstr(slots),
                       reg::kVfdDecodeInstr_Constfill.place(1) | reg::kVfdDecodeInstr_Writemask.place(a.write_mask) |
                           reg::kVfdDecodeInstr_Format.place(fetch.format) | reg::kVfdDecodeInstr_Swap.place(fetch.swap) |
                           reg::kVfdDecodeInstr_Regid.place(a.regid) | reg::kVfdDecodeInstr_Shiftcnt.place(bytes) |
                           reg::kVfdDecodeInstr_Lastcompvalid.place(1) | reg::kVfdDecodeInstr_Int.place(fetch.integer) |
                           reg::kVfdDecodeInstr_Switchnext.place(switch_next));
    ++slots;
  }
  if (n == 0) {
    // The hardware misbehaves with no fetch at all: one byte from any valid address, written as a constant fill.
    const uint32_t fetch_regs[4] = {reg::kVfdFetchInstr0_Switchnext.place(sysvals), inputs.dummy_address, 1, reg::kVfdFetchInstr3_Steprate.place(1)};
    out.write_registers(reg::kVfdFetchInstr0(0), ArrayView<const uint32_t>(fetch_regs, 4));
    out.write_register(reg::kVfdDecodeInstr(0),
                       reg::kVfdDecodeInstr_Constfill.place(1) | reg::kVfdDecodeInstr_Writemask.place(1) |
                           reg::kVfdDecodeInstr_Format.place(enums::a4xx_vtx_fmt::kVfmt48Unorm) |
                           reg::kVfdDecodeInstr_Swap.place(enums::a3xx_color_swap::kXyzw) | reg::kVfdDecodeInstr_Regid.place(regid(0, 0)) |
                           reg::kVfdDecodeInstr_Shiftcnt.place(1) | reg::kVfdDecodeInstr_Lastcompvalid.place(1) |
                           reg::kVfdDecodeInstr_Switchnext.place(sysvals));
    slots = 1;
  }
  const uint32_t control[5] = {
      reg::kVfdControl0_Totalattrtovs.place(vertex_input_components(inputs)) | 0xa0000u | reg::kVfdControl0_Strmdecinstrcnt.place(slots) |
          reg::kVfdControl0_Strmfetchinstrcnt.place(slots),
      reg::kVfdControl1_Maxstorage.place(129) | reg::kVfdControl1_Regid4vtx.place(inputs.vertex_id_regid) |
          reg::kVfdControl1_Regid4inst.place(inputs.instance_id_regid),
      0,
      reg::kVfdControl3_RegidVtxcnt.place(inputs.vertex_count_regid),
      0,
  };
  out.write_registers(reg::kVfdControl0, ArrayView<const uint32_t>(control, 5));
  emit_uche_invalidate(out);
}

// --- Render targets and blending ---

uint32_t logic_op_code(LogicOp op) { return kRopCodes[static_cast<uint32_t>(op) & 15]; }

bool logic_op_reads_destination(LogicOp op) {
  return op != LogicOp::Clear && op != LogicOp::Copy && op != LogicOp::CopyInverted && op != LogicOp::Set;
}

bool format_has_alpha(ApiFormat format) {
  const StringView name(format_entry(format).name);
  for (uint64_t i = 0; i < name.size() && name[i] != '_'; ++i) {
    if (name[i] == 'A' || name[i] == 'I') return true;
  }
  return false;
}

void emit_blend(StreamWriter& out, const BlendState& state, const TargetFormats& targets) {
  uint32_t enable_blend = 0;
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) {
    const BlendTarget& t = state.targets[state.independent ? i : 0];
    uint32_t control = 0, blend_control = 0;
    if (targets.formats[i]) {
      const ApiFormat format = *targets.formats[i];
      const bool integer = format_entry(format).pure_integer;
      control = reg::kRbMrtControl_ComponentEnable.place(t.write_mask);
      if (integer) {
        control |= reg::kRbMrtControl_RopCode.place(enums::a3xx_rop_code::kRopCopy);
      } else {
        control |= reg::kRbMrtControl_RopCode.place(state.logic_op_enable ? logic_op_code(state.logic_op) : enums::a3xx_rop_code::kRopCopy);
        if (state.logic_op_enable) {
          control |= reg::kRbMrtControl_RopEnable.place(1);
          if (logic_op_reads_destination(state.logic_op)) control |= reg::kRbMrtControl_ReadDestEnable.place(1);
        }
        if (t.blend) {
          control |= reg::kRbMrtControl_ReadDestEnable.place(1) | reg::kRbMrtControl_Blend.place(1);
          if (format_has_alpha(format)) control |= reg::kRbMrtControl_Blend2.place(1);
          enable_blend |= 1u << i;
        }
        blend_control = reg::kRbMrtBlendControl_RgbSrcFactor.place(kBlendFactors[static_cast<uint32_t>(t.rgb_src) % 15]) |
                        reg::kRbMrtBlendControl_RgbBlendOpcode.place(kBlendOps[static_cast<uint32_t>(t.rgb_op) % 5]) |
                        reg::kRbMrtBlendControl_RgbDestFactor.place(kBlendFactors[static_cast<uint32_t>(t.rgb_dst) % 15]) |
                        reg::kRbMrtBlendControl_AlphaSrcFactor.place(kBlendFactors[static_cast<uint32_t>(t.alpha_src) % 15]) |
                        reg::kRbMrtBlendControl_AlphaBlendOpcode.place(kBlendOps[static_cast<uint32_t>(t.alpha_op) % 5]) |
                        reg::kRbMrtBlendControl_AlphaDestFactor.place(kBlendFactors[static_cast<uint32_t>(t.alpha_dst) % 15]);
      }
    }
    out.write_register(reg::kRbMrtControl(i), control);
    out.write_register(reg::kRbMrtBlendControl(i), blend_control);
  }
  out.write_register(reg::kRbFsOutput, reg::kRbFsOutput_EnableBlend.place(enable_blend) | reg::kRbFsOutput_IndependentBlend.place(state.independent) |
                                           reg::kRbFsOutput_SampleMask.place(0xffff));
}

void emit_blend_color(StreamWriter& out, const uint32_t (&rgba)[4]) {
  uint32_t values[8];
  for (uint32_t c = 0; c < 4; ++c) {
    values[2 * c] = reg::kRbBlendRed_Uint.place(float_to_scaled(rgba[c], 0, 1, 0xff, 8, false)) |
                    reg::kRbBlendRed_Sint.place(float_to_scaled(rgba[c], -1, 1, 0x7f, 8, true)) |
                    reg::kRbBlendRed_Float.place(float_to_half(rgba[c]));
    values[2 * c + 1] = rgba[c];
  }
  out.write_registers(reg::kRbBlendRed, ArrayView<const uint32_t>(values, 8));
}

uint32_t render_components(uint32_t bound_targets) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < bound_targets && i < kMaxRenderTargets; ++i) value |= 0xfu << (4 * i);
  return value;
}

void emit_mrt(StreamWriter& out, const MrtState& state) {
  const uint64_t n = state.targets.size();
  if (n > kMaxRenderTargets) [[unlikely]] return reject(out);
  uint32_t regs[kMaxRenderTargets][3];
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) {
    uint32_t buf_info = reg::kRbMrtBufInfo_ColorSwap.place(enums::a3xx_color_swap::kWzyx);
    uint32_t base = state.gmem ? state.unused_gmem_base[i] : 0;
    uint32_t stride = 0;
    if (i < n) {
      const RenderTarget& t = state.targets[i];
      const ApiFormat format = t.stencil_plane ? ApiFormat::S8_UINT : t.format;
      const Optional<ColorFormat> color = color_format(format);
      if (!color) [[unlikely]] return reject(out);
      const uint32_t cpp = format_block(format).bytes;
      uint32_t pitch = 0;
      if (state.gmem) {
        pitch = state.bin_width * cpp;
        stride = pitch;
        base = t.gmem_base;
      } else {
        pitch = t.pitch;
        base = t.address;
      }
      if ((pitch & 15) != 0 || (pitch >> reg::kRbMrtBufInfo_ColorBufPitchShift) >= (1u << reg::kRbMrtBufInfo_ColorBufPitch.bits) ||
          stride >= (1u << reg::kRbMrtControl3_Stride.bits)) [[unlikely]]
        return reject(out);
      buf_info = reg::kRbMrtBufInfo_ColorFormat.place(color->format) |
                 reg::kRbMrtBufInfo_ColorTileMode.place(state.gmem ? enums::a4xx_tile_mode::kTile42 : enums::a4xx_tile_mode::kTile4Linear) |
                 reg::kRbMrtBufInfo_DitherMode.place(state.dither ? enums::adreno_rb_dither_mode::kDitherAlways : 0) |
                 reg::kRbMrtBufInfo_ColorSwap.place(color->swap) | reg::kRbMrtBufInfo_ColorSrgb.place(color->srgb && t.srgb) |
                 reg::kRbMrtBufInfo_ColorBufPitch.place(pitch >> reg::kRbMrtBufInfo_ColorBufPitchShift);
    }
    regs[i][0] = buf_info;
    regs[i][1] = base;
    regs[i][2] = reg::kRbMrtControl3_Stride.place(stride);
  }
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) out.write_registers(reg::kRbMrtBufInfo(i), ArrayView<const uint32_t>(regs[i], 3));
  out.write_register(reg::kRbRenderComponents, render_components(static_cast<uint32_t>(n)));
}

// --- Depth, stencil, alpha ---

void emit_depth_stencil_alpha(StreamWriter& out, const DepthStencilAlpha& s, const FragmentDepthUse& fs, bool rt0_integer) {
  const bool alpha_test = s.alpha_test && !rt0_integer;
  const bool shader_late_z = (fs.kills || fs.writes_depth || fs.no_early_z) && !fs.early_fragment_tests;
  const bool force_fragz = shader_late_z && fs.reads_frag_coord;
  uint32_t depth = reg::kRbDepthControl_Zfunc.place(static_cast<uint32_t>(s.depth_func));
  if (s.depth_test) {
    depth |= reg::kRbDepthControl_ZTestEnable.place(1) | reg::kRbDepthControl_ZReadEnable.place(1) |
             reg::kRbDepthControl_ZWriteEnable.place(s.depth_write);
  }
  depth |= reg::kRbDepthControl_ZClampEnable.place(!s.depth_clip) | reg::kRbDepthControl_FragWritesZ.place(fs.writes_depth) |
           reg::kRbDepthControl_EarlyZDisable.place(alpha_test || shader_late_z) | reg::kRbDepthControl_ForceFragzToFs.place(force_fragz);
  out.write_register(reg::kRbDepthControl, depth);
  out.write_register(reg::kGrasAlphaControl, reg::kGrasAlphaControl_AlphaTestEnable.place(alpha_test || shader_late_z) |
                                                 reg::kGrasAlphaControl_ForceFragzToFs.place(force_fragz));
  const uint32_t alpha = alpha_test ? reg::kRbAlphaControl_AlphaRef.place(float_to_scaled(s.alpha_ref, 0, 1, 255, 8, false)) |
                                          reg::kRbAlphaControl_AlphaTest.place(1) |
                                          reg::kRbAlphaControl_AlphaTestFunc.place(static_cast<uint32_t>(s.alpha_func))
                                    : reg::kRbAlphaControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncAlways);
  out.write_register(reg::kRbAlphaControl, alpha);
  uint32_t stencil = 0, stencil2 = 0;
  if (s.stencil) {
    stencil = reg::kRbStencilControl_StencilRead.place(1) | reg::kRbStencilControl_StencilEnable.place(1) |
              stencil_fields(s.front, reg::kRbStencilControl_Func, reg::kRbStencilControl_Fail, reg::kRbStencilControl_Zpass,
                             reg::kRbStencilControl_Zfail);
    if (s.two_sided) {
      stencil |= reg::kRbStencilControl_StencilEnableBf.place(1) |
                 stencil_fields(s.back, reg::kRbStencilControl_FuncBf, reg::kRbStencilControl_FailBf, reg::kRbStencilControl_ZpassBf,
                                reg::kRbStencilControl_ZfailBf);
    }
    stencil2 = reg::kRbStencilControl2_StencilBuffer.place(1);
  }
  const uint32_t control[2] = {stencil, stencil2};
  out.write_registers(reg::kRbStencilControl, ArrayView<const uint32_t>(control, 2));
  const uint32_t masks[2] = {refmask(s.front), refmask(s.two_sided ? s.back : s.front)};
  out.write_registers(reg::kRbStencilrefmask, ArrayView<const uint32_t>(masks, 2));
}

void emit_depth_buffer(StreamWriter& out, const DepthBuffer& buffer) {
  uint32_t info[3] = {0, 0, 0}, stencil[2] = {0, 0}, gras = 0;
  if (buffer.format) {
    const Optional<DepthFormat> depth = depth_format(StringView(format_entry(*buffer.format).name));
    if (!depth) [[unlikely]] return reject(out);
    if ((buffer.gmem_base & 0xfff) != 0 || (buffer.stencil_gmem_base & 0xfff) != 0) [[unlikely]] return reject(out);
    const uint32_t cpp = depth->depth == enums::a4xx_depth_format::kDepth416 ? 2 : 4;
    const uint32_t pitch = cpp * buffer.bin_width;
    if (buffer.bin_width == 0 || (pitch & 31) != 0) [[unlikely]] return reject(out);
    info[0] = reg::kRbDepthInfo_DepthFormat.place(depth->depth) | (buffer.gmem_base & reg::kRbDepthInfo_DepthBase.mask());
    info[1] = pitch >> 5;
    info[2] = pitch >> 5;
    if (depth->separate_stencil) {
      stencil[0] = reg::kRbStencilInfo_SeparateStencil.place(1) | (buffer.stencil_gmem_base & reg::kRbStencilInfo_StencilBase.mask());
      stencil[1] = buffer.bin_width >> 5;
    }
    gras = reg::kGrasDepthControl_Format.place(depth->depth);
  }
  out.write_registers(reg::kRbDepthInfo, ArrayView<const uint32_t>(info, 3));
  out.write_registers(reg::kRbStencilInfo, ArrayView<const uint32_t>(stencil, 2));
  out.write_register(reg::kGrasDepthControl, gras);
}

// --- Viewport, scissor, rasterizer ---

void emit_viewport(StreamWriter& out, const Viewport& v, Optional<ApiFormat> depth_format_api) {
  out.wait_for_idle();
  const uint32_t regs[6] = {v.x_offset, v.x_scale, v.y_offset, v.y_scale, v.z_offset, v.z_scale};
  out.write_registers(reg::kGrasClVportXoffset0, ArrayView<const uint32_t>(regs, 6));
  uint32_t lo = 0, hi = 0;
  uint32_t code = enums::a4xx_depth_format::kDepth4None;
  if (depth_format_api) {
    const Optional<DepthFormat> depth = depth_format(StringView(format_entry(*depth_format_api).name));
    if (!depth) [[unlikely]] return reject(out);
    code = depth->depth;
  }
  if (code == enums::a4xx_depth_format::kDepth432) {
    lo = v.depth_min;
    hi = v.depth_max;
  } else {
    const uint32_t scale = code == enums::a4xx_depth_format::kDepth416 ? 0xffffu : 0xffffffu;
    lo = float_to_scaled(v.depth_min, 0, 1, scale, 32, false);
    hi = float_to_scaled(v.depth_max, 0, 1, scale, 32, false);
  }
  const uint32_t clamp[2] = {lo, hi};
  out.write_registers(reg::kRbVportZClampMin(0), ArrayView<const uint32_t>(clamp, 2));
}

void emit_scissor(StreamWriter& out, const Rect& r) {
  uint32_t tl = reg::kGrasScWindowScissorTl_X.place(1) | reg::kGrasScWindowScissorTl_Y.place(1), br = 0;
  if (r.width != 0 && r.height != 0) {
    const uint64_t x2 = uint64_t{r.x} + r.width - 1, y2 = uint64_t{r.y} + r.height - 1;
    if (x2 > 0x7fff || y2 > 0x7fff) [[unlikely]] return reject(out);
    tl = reg::kGrasScWindowScissorTl_X.place(r.x) | reg::kGrasScWindowScissorTl_Y.place(r.y);
    br = reg::kGrasScWindowScissorBr_X.place(static_cast<uint32_t>(x2)) | reg::kGrasScWindowScissorBr_Y.place(static_cast<uint32_t>(y2));
  }
  const uint32_t regs[2] = {br, tl};
  out.write_registers(reg::kGrasScWindowScissorBr, ArrayView<const uint32_t>(regs, 2));
}

void emit_screen_scissor(StreamWriter& out, const Rect& r) {
  if (r.width == 0 || r.height == 0) [[unlikely]] return reject(out);
  const uint64_t x2 = uint64_t{r.x} + r.width - 1, y2 = uint64_t{r.y} + r.height - 1;
  if (x2 > 0x7fff || y2 > 0x7fff) [[unlikely]] return reject(out);
  const uint32_t regs[2] = {
      reg::kGrasScScreenScissorTl_X.place(r.x) | reg::kGrasScScreenScissorTl_Y.place(r.y),
      reg::kGrasScScreenScissorBr_X.place(static_cast<uint32_t>(x2)) | reg::kGrasScScreenScissorBr_Y.place(static_cast<uint32_t>(y2)),
  };
  out.write_registers(reg::kGrasScScreenScissorTl, ArrayView<const uint32_t>(regs, 2));
}

uint32_t varying_out_count(uint32_t components) {
  uint32_t n = (components + 15) / 16;
  if (n > 1) n = (n + 1) & ~1u;
  return n;
}

void emit_rasterizer(StreamWriter& out, const Rasterizer& s, uint32_t fs_input_components, bool vs_writes_point_size, bool restart) {
  const uint32_t varout = varying_out_count(fs_input_components);
  if (varout >= (1u << reg::kPcPrimVtxCntl_Varout.bits)) [[unlikely]] return reject(out);
  sf::Env env;
  const uint32_t clip = 0x80000u | reg::kGrasClClipCntl_ZnearClipDisable.place(!s.depth_clip) | reg::kGrasClClipCntl_ZfarClipDisable.place(!s.depth_clip) |
                        reg::kGrasClClipCntl_ZeroGbScaleZ.place(s.zero_to_one_depth);
  out.write_register(reg::kGrasClClipCntl, clip);
  // LINEHALFWIDTH: width / 2 with 2 fraction bits, that is the width with one.
  const uint32_t mode = reg::kGrasSuModeControl_CullFront.place(s.cull_front) | reg::kGrasSuModeControl_CullBack.place(s.cull_back) |
                        reg::kGrasSuModeControl_FrontCw.place(s.front_cw) |
                        reg::kGrasSuModeControl_Linehalfwidth.place(float_to_fixed(s.line_width, reg::kGrasSuModeControl_Linehalfwidth.bits, 1, true)) |
                        reg::kGrasSuModeControl_PolyOffset.place(s.polygon_offset) | reg::kGrasSuModeControl_RenderingPass.place(1);
  out.write_register(reg::kGrasSuModeControl, mode);
  constexpr uint32_t kMaxPointSize = 0x457fc000u;   // 4092.0
  const uint32_t min_size = s.per_vertex_point_size ? s.point_size_min : s.point_size;
  const uint32_t max_size = s.per_vertex_point_size ? kMaxPointSize : s.point_size;
  const uint32_t points[2] = {
      reg::kGrasSuPointMinmax_Min.place(float_to_fixed(min_size, 16, 4, false)) | reg::kGrasSuPointMinmax_Max.place(float_to_fixed(max_size, 16, 4, false)),
      float_to_fixed(s.point_size, 32, 4, true),
  };
  out.write_registers(reg::kGrasSuPointMinmax, ArrayView<const uint32_t>(points, 2));
  const uint32_t two = 0x40000000u;
  const uint32_t offset[3] = {s.offset_scale, static_cast<uint32_t>(sf::mul(sf::Format::F32, s.offset_units, two, env)), s.offset_clamp};
  out.write_registers(reg::kGrasSuPolyOffsetScale, ArrayView<const uint32_t>(offset, 3));
  const bool polymode = s.front_mode != PolygonMode::Fill || s.back_mode != PolygonMode::Fill;
  const uint32_t prim[2] = {
      reg::kPcPrimVtxCntl_Varout.place(varout) | reg::kPcPrimVtxCntl_PrimitiveRestart.place(restart) |
          reg::kPcPrimVtxCntl_ProvokingVtxLast.place(!s.flat_first_vertex) | reg::kPcPrimVtxCntl_Psize.place(vs_writes_point_size),
      reg::kPcPrimVtxCntl2_PolymodeFrontPtype.place(polygon_mode_code(s.front_mode)) |
          reg::kPcPrimVtxCntl2_PolymodeBackPtype.place(polygon_mode_code(s.back_mode)) | reg::kPcPrimVtxCntl2_PolymodeEnable.place(polymode),
  };
  out.write_registers(reg::kPcPrimVtxCntl, ArrayView<const uint32_t>(prim, 2));
}

void emit_rasterizer_discard_begin(StreamWriter& out) {
  out.wait_for_idle();
  out.reg_rmw(reg::kRbRenderControl, ~reg::kRbRenderControl_DisableColorPipe.mask(), reg::kRbRenderControl_DisableColorPipe.mask());
}

void emit_rasterizer_discard_end(StreamWriter& out) {
  out.reg_rmw(reg::kRbRenderControl, ~reg::kRbRenderControl_DisableColorPipe.mask(), 0);
}

}  // namespace hardware::adreno_a4xx
