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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCsSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"

namespace hardware::amd_evergreen::shader_state {

namespace st = reg::st;
using surface::ArrayMode;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;

struct StageRow {
  uint32_t start, resources, resources_2;
  bool prime_cache, clamp_consts, float_mode;
};
// 11.6 table, in HwStage order.
constexpr StageRow kStageRows[kHwStages] = {
    {st::kSqPgmStartPs, st::kSqPgmResourcesPs, st::kSqPgmResources2Ps, true, true, true},
    {st::kSqPgmStartVs, st::kSqPgmResourcesVs, st::kSqPgmResources2Vs, false, false, true},
    {st::kSqPgmStartGs, st::kSqPgmResourcesGs, st::kSqPgmResources2Gs, false, false, false},
    {st::kSqPgmStartEs, st::kSqPgmResourcesEs, st::kSqPgmResources2Es, false, false, false},
    {st::kSqPgmStartHs, st::kSqPgmResourcesHs, st::kSqPgmResources2Hs, true, false, false},
    {st::kSqPgmStartLs, st::kSqPgmResourcesLs, st::kSqPgmResources2Ls, true, false, false},
};

// The binding blocks of each Stage (PS, VS, GS, HS, LS, CS, FS). CS takes the LS constant registers (compute runs on LS, 11.9).
struct BindingRow {
  uint32_t const_cache, const_size;   // 0: no constant buffers
  SlotBlock resources, samplers;
  uint32_t border;                    // 0: no border registers
};
constexpr BindingRow kBindingRows[kStages] = {
    {st::kAluConstCachePs0, st::kAluConstBufferSizePs0, {0, 176}, {0, kSamplersPerStage}, st::kTdPsSampler0BorderIndex},
    {st::kAluConstCacheVs0, st::kAluConstBufferSizeVs0, {176, 160}, {18, kSamplersPerStage}, st::kTdVsSampler0BorderIndex},
    {st::kAluConstCacheGs0, st::kAluConstBufferSizeGs0, {336, 160}, {36, kSamplersPerStage}, st::kTdGsSampler0BorderIndex},
    {st::kAluConstCacheHs0, st::kAluConstBufferSizeHs0, {496, 160}, {54, kSamplersPerStage}, st::kTdHsSampler0BorderColorIndex},
    {st::kAluConstCacheLs0, st::kAluConstBufferSizeLs0, {656, 160}, {72, kSamplersPerStage}, st::kTdLsSampler0BorderColorIndex},
    {st::kAluConstCacheLs0, st::kAluConstBufferSizeLs0, {816, 176}, {90, kSamplersPerStage}, st::kTdCsSampler0BorderIndex},
    {0, 0, {992, 32}, {0, 0}, 0},
};
static_assert(st::kTdPsSampler0BorderIndex == 0xA400 && st::kTdVsSampler0BorderIndex == 0xA414 &&
              st::kTdHsSampler0BorderColorIndex == 0xA43C && st::kTdCsSampler0BorderIndex == 0xA464,
              "border blocks are 0x14 apart (11.7)");
static_assert(992 + 32 == kResourceSlots, "the resource split covers the 1024 slots");
static_assert(90 + kSamplersPerStage <= kSamplerSlots, "the sampler split fits the sampler space");

const BindingRow& binding(Stage stage) { return kBindingRows[static_cast<uint32_t>(stage)]; }

bool address_ok(uint64_t address) { return (address & 0xFF) == 0 && address < kAddressLimit; }

bool in_block(const SlotBlock& block, uint32_t index, uint32_t* slot) {
  if (index >= block.count) [[unlikely]] return false;
  *slot = block.first + index;
  return true;
}

uint32_t log2_exact(uint32_t value) { return static_cast<uint32_t>(__builtin_ctz(value)); }

bool swizzle_ok(const uint32_t swizzle[4]) {
  bool ok = true;
  for (uint32_t i = 0; i < 4; ++i) ok &= swizzle[i] <= kSel1;
  return ok;
}

bool is_msaa(TextureDim dim) { return dim == TextureDim::Tex2DMsaa || dim == TextureDim::Tex2DArrayMsaa; }
bool is_1d(TextureDim dim) { return dim == TextureDim::Tex1D || dim == TextureDim::Tex1DArray; }

// The ENDIAN_SWAP, the NUM_FORMAT and the swizzle checks every resource shares.
bool common_codes_ok(uint32_t num_format, uint32_t endian, const uint32_t swizzle[4]) {
  return num_format <= 2 && endian <= 3 && swizzle_ok(swizzle);
}

template <class Writer>
void write_event(Writer& out, uint32_t event, uint32_t index, uint32_t flags) {
  out.write(pm4::type3(st::kPkt3EventWrite, 1) | flags);
  out.write(pm4::event_type(event, index));
}

int32_t clamp_i32(int32_t value, int32_t low, int32_t high) {
  value = value < low ? low : value;
  return value > high ? high : value;
}

}  // namespace

const char* state_error_name(StateError error) {
  switch (error) {
    case StateError::Ok: return "ok";
    case StateError::BadIndex: return "bad index";
    case StateError::BadArgument: return "bad argument";
    case StateError::Misaligned: return "misaligned";
    case StateError::FieldOverflow: return "field overflow";
    case StateError::BadSamples: return "bad samples";
    case StateError::NoRoom: return "no room";
  }
  return "unknown";
}

// --- 11.6 --------------------------------------------------------------------------------------------------------------------

ProgramRegisters program_registers(HwStage stage) {
  const StageRow& row = kStageRows[static_cast<uint32_t>(stage)];
  return ProgramRegisters{row.start, row.resources, row.resources_2};
}

StateError build_shader_program(HwStage stage, const ShaderProgram& program, StateWrites* out) {
  if (static_cast<uint32_t>(stage) >= kHwStages) [[unlikely]] return StateError::BadArgument;
  const StageRow& row = kStageRows[static_cast<uint32_t>(stage)];
  if (!address_ok(program.address)) [[unlikely]] return StateError::Misaligned;
  if (program.num_gprs > 0xFF || program.stack_size > 0xFF) [[unlikely]] return StateError::FieldOverflow;
  if ((program.prime_cache_on_draw && !row.prime_cache) || (program.clamp_consts && !row.clamp_consts)) [[unlikely]] {
    return StateError::BadArgument;
  }
  const FloatMode& fm = program.float_mode;
  if (fm.single_round > 3 || fm.double_round > 3) [[unlikely]] return StateError::FieldOverflow;
  const uint32_t float_bits = st::kSqPgmResources2Vs_SingleRound.place(fm.single_round) |
                              st::kSqPgmResources2Vs_DoubleRound.place(fm.double_round) |
                              st::kSqPgmResources2Vs_AllowSingleDenormIn.place(fm.allow_single_denorm_in) |
                              st::kSqPgmResources2Vs_AllowSingleDenormOut.place(fm.allow_single_denorm_out) |
                              st::kSqPgmResources2Vs_AllowDoubleDenormIn.place(fm.allow_double_denorm_in) |
                              st::kSqPgmResources2Vs_AllowDoubleDenormOut.place(fm.allow_double_denorm_out);
  if (float_bits != 0 && !row.float_mode) [[unlikely]] return StateError::BadArgument;
  if (out->count() + 3 > StateWrites::kCapacity) [[unlikely]] return StateError::NoRoom;

  // Every stage's resources word has the same layout (StateRegisters companion); PRIME_CACHE_ON_DRAW and CLAMP_CONSTS were
  // checked against the stage above.
  const uint32_t resources = st::kSqPgmResourcesPs_NumGprs.place(program.num_gprs) |
                             st::kSqPgmResourcesPs_StackSize.place(program.stack_size) |
                             st::kSqPgmResourcesPs_Dx10Clamp.place(program.dx10_clamp) |
                             st::kSqPgmResourcesPs_PrimeCacheOnDraw.place(program.prime_cache_on_draw) |
                             st::kSqPgmResourcesPs_UncachedFirstInst.place(program.uncached_first_inst) |
                             st::kSqPgmResourcesPs_ClampConsts.place(program.clamp_consts);
  out->add(row.start, static_cast<uint32_t>(program.address >> 8));
  out->add(row.resources, resources);
  out->add(row.resources_2, float_bits);
  return StateError::Ok;
}

StateError build_fetch_shader(uint64_t address, StateWrites* out) {
  if (!address_ok(address)) [[unlikely]] return StateError::Misaligned;
  if (out->count() + 1 > StateWrites::kCapacity) [[unlikely]] return StateError::NoRoom;
  out->add(st::kSqPgmStartFs, static_cast<uint32_t>(address >> 8));
  return StateError::Ok;
}

bool shader_stages_en(const PipelineShape& shape, uint32_t* out) {
  if (shape.compute) {
    if (shape.tessellation || shape.geometry) [[unlikely]] return false;
    *out = st::kVgtShaderStagesEn_LsEn.place(st::kVgtShaderStagesEn_CsStageOn);
    return true;
  }
  uint32_t value = 0;
  if (shape.tessellation) {
    value |= st::kVgtShaderStagesEn_LsEn.place(st::kVgtShaderStagesEn_LsStageOn) | st::kVgtShaderStagesEn_HsEn.place(1);
  }
  if (shape.geometry) {
    const uint32_t es = shape.tessellation ? st::kVgtShaderStagesEn_EsStageDs : st::kVgtShaderStagesEn_EsStageReal;
    value |= st::kVgtShaderStagesEn_EsEn.place(es) | st::kVgtShaderStagesEn_GsEn.place(1) |
             st::kVgtShaderStagesEn_VsEn.place(st::kVgtShaderStagesEn_VsStageCopyShader);
  } else if (shape.tessellation) {
    value |= st::kVgtShaderStagesEn_VsEn.place(st::kVgtShaderStagesEn_VsStageDs);
  }
  *out = value;
  return true;
}

// --- binding blocks ----------------------------------------------------------------------------------------------------------

StateError build_constant_buffer(Stage stage, uint32_t index, uint64_t address, uint64_t bytes, StateWrites* out) {
  if (static_cast<uint32_t>(stage) >= kStages) [[unlikely]] return StateError::BadArgument;
  const BindingRow& row = binding(stage);
  if (row.const_cache == 0 || index >= kConstantBuffersPerStage) [[unlikely]] return StateError::BadIndex;
  if (!address_ok(address)) [[unlikely]] return StateError::Misaligned;
  if (bytes == 0 || bytes > kAddressLimit) [[unlikely]] return StateError::BadArgument;
  if (out->count() + 2 > StateWrites::kCapacity) [[unlikely]] return StateError::NoRoom;
  const uint64_t units = (bytes + kConstantBufferUnitBytes - 1) / kConstantBufferUnitBytes;
  out->add(row.const_size + 4 * index, static_cast<uint32_t>(units));
  out->add(row.const_cache + 4 * index, static_cast<uint32_t>(address >> 8));
  return StateError::Ok;
}

SlotBlock resource_block(Stage stage) {
  return static_cast<uint32_t>(stage) < kStages ? binding(stage).resources : SlotBlock{};
}
bool resource_slot(Stage stage, uint32_t index, uint32_t* slot) { return in_block(resource_block(stage), index, slot); }
SlotBlock sampler_block(Stage stage) {
  return static_cast<uint32_t>(stage) < kStages ? binding(stage).samplers : SlotBlock{};
}
bool sampler_slot(Stage stage, uint32_t index, uint32_t* slot) { return in_block(sampler_block(stage), index, slot); }
uint32_t border_color_register(Stage stage) { return static_cast<uint32_t>(stage) < kStages ? binding(stage).border : 0; }

// --- 11.7 texture resources --------------------------------------------------------------------------------------------------

StateError texture_resource(const AmdEvergreenChip& chip, const surface::TilingConfig& config, const TextureView& view,
                            ResourceWords* out) {
  const surface::SurfaceLayout* layout = view.layout;
  if (layout == nullptr || layout->levels == 0 || layout->levels > surface::kMaxLevels) [[unlikely]] {
    return StateError::BadArgument;
  }
  if (static_cast<uint32_t>(view.dim) > static_cast<uint32_t>(TextureDim::Tex2DArrayMsaa)) [[unlikely]] {
    return StateError::BadArgument;
  }
  const CsFormat* format = cs_format(view.data_format);
  if (format == nullptr || format->bytes == 0 || view.data_format > 0x3F) [[unlikely]] return StateError::BadArgument;
  if (!common_codes_ok(view.num_format, view.endian, view.swizzle) || view.perf_modulation > 7) [[unlikely]] {
    return StateError::BadArgument;
  }
  bool comps_ok = true;
  for (uint32_t comp : view.format_comp) comps_ok &= comp <= 2;
  if (!comps_ok) [[unlikely]] return StateError::BadArgument;

  // Address rules (CommandChecker 2): the base at the base alignment, every address within 40 bits.
  const uint64_t alignment = layout->base_alignment > 256 ? layout->base_alignment : 256;
  if (!address_ok(view.base) || view.base % alignment != 0 || layout->total_bytes > kAddressLimit - view.base) [[unlikely]] {
    return StateError::Misaligned;
  }

  const bool msaa = is_msaa(view.dim);
  if (msaa) {
    const bool power = view.samples >= 2 && view.samples <= 8 && (view.samples & (view.samples - 1)) == 0;
    if (!power) [[unlikely]] return StateError::BadSamples;
    if (view.base_level != 0 || view.last_level != 0) [[unlikely]] return StateError::BadArgument;
    if (!view.msaa_depth && (view.fmask_address == 0 || !address_ok(view.fmask_address))) [[unlikely]] {
      return StateError::Misaligned;
    }
  } else if (view.samples != 1) [[unlikely]] {
    return StateError::BadSamples;
  }
  if (view.base_level > view.last_level || view.last_level >= layout->levels) [[unlikely]] return StateError::BadArgument;

  const surface::SurfaceLevel& level0 = layout->level[0];
  const uint32_t layers = level0.layers == 0 ? 1 : level0.layers;
  if (view.base_array > view.last_array || view.last_array >= layers) [[unlikely]] return StateError::BadArgument;

  // Word 0: pitch in pixels / 8 - 1, width - 1.
  const uint64_t pitch = uint64_t{level0.nblk_x} * format->block_width;
  if (pitch == 0 || pitch % 8 != 0 || level0.width == 0 || level0.height == 0) [[unlikely]] return StateError::BadArgument;
  if (pitch / 8 - 1 > 0xFFF || level0.width - 1 > 0x3FFF || level0.height - 1 > 0x3FFF) [[unlikely]] {
    return StateError::FieldOverflow;
  }
  if (is_1d(view.dim) && level0.height != 1) [[unlikely]] return StateError::BadArgument;

  // Word 1: TEX_DEPTH by dimension (3D: depth - 1; arrays: layers - 1; cube: layers / 6 - 1).
  uint32_t depth_field = 0;
  switch (view.dim) {
    case TextureDim::Tex3D:
      depth_field = (level0.depth == 0 ? 1 : level0.depth) - 1;
      break;
    case TextureDim::Cube:
      if (layers % 6 != 0) [[unlikely]] return StateError::BadArgument;
      depth_field = layers / 6 - 1;
      break;
    case TextureDim::Tex1DArray:
    case TextureDim::Tex2DArray:
    case TextureDim::Tex2DArrayMsaa:
      depth_field = layers - 1;
      break;
    default:
      depth_field = 0;
      break;
  }
  if (depth_field > 0x1FFF || view.last_array > 0x1FFF) [[unlikely]] return StateError::FieldOverflow;

  // 2D parameters of words 6 and 7.
  uint32_t banks = 0, split = 0, width = 0, height = 0, aspect = 0, fmask_height = 0;
  if (!surface::num_banks_code(config.banks, &banks) || !surface::tile_split_code(layout->tiling.tile_split, &split) ||
      !surface::dimension_code(layout->tiling.bank_width, &width) ||
      !surface::dimension_code(layout->tiling.bank_height, &height) ||
      !surface::dimension_code(layout->tiling.macro_aspect, &aspect)) [[unlikely]] {
    return StateError::BadArgument;
  }
  if (msaa && !view.msaa_depth && !surface::dimension_code(view.fmask_bank_height, &fmask_height)) [[unlikely]] {
    return StateError::BadArgument;
  }

  // Word 3: the mip chain starts at level 1; MSAA colour points at the FMASK, MSAA depth has 0.
  uint64_t mip = view.base;
  if (msaa) {
    mip = view.msaa_depth ? 0 : view.fmask_address;
  } else if (view.last_level > 0) {
    mip = view.base + layout->level[1].offset;
    if ((mip & 0xFF) != 0) [[unlikely]] return StateError::Misaligned;
  }

  const bool linear = level0.mode == ArrayMode::LinearGeneral || level0.mode == ArrayMode::LinearAligned;
  const uint32_t non_disp = (view.non_displayable && !linear) ? 1 : 0;
  const uint32_t log2_samples = msaa ? log2_exact(view.samples) : 0;
  const bool cayman = chip.cayman_path();

  ResourceWords w;
  // Evergreen keeps NON_DISP_TILING_ORDER in bit 5; Cayman has a 2-bit field at bits 5:4 (CM_S_030000_NON_DISP_TILING_ORDER).
  w.word[0] = st::kSqTexResourceWord00_Dim.place(static_cast<uint32_t>(view.dim)) |
              (cayman ? ((non_disp & 0x3) << 4) : st::kSqTexResourceWord00_NonDispTilingOrder.place(non_disp)) |
              st::kSqTexResourceWord00_Pitch.place(static_cast<uint32_t>(pitch / 8 - 1)) |
              st::kSqTexResourceWord00_TexWidth.place(level0.width - 1);
  w.word[1] = st::kSqTexResourceWord10_TexHeight.place(level0.height - 1) | st::kSqTexResourceWord10_TexDepth.place(depth_field) |
              st::kSqTexResourceWord10_ArrayMode.place(static_cast<uint32_t>(level0.mode));
  w.word[2] = static_cast<uint32_t>(view.base >> 8);
  w.word[3] = static_cast<uint32_t>(mip >> 8);
  w.word[4] = st::kSqTexResourceWord40_FormatCompX.place(view.format_comp[0]) |
              st::kSqTexResourceWord40_FormatCompY.place(view.format_comp[1]) |
              st::kSqTexResourceWord40_FormatCompZ.place(view.format_comp[2]) |
              st::kSqTexResourceWord40_FormatCompW.place(view.format_comp[3]) |
              st::kSqTexResourceWord40_NumFormatAll.place(view.num_format) |
              st::kSqTexResourceWord40_SrfModeAll.place(view.srf_mode_no_zero) |
              st::kSqTexResourceWord40_ForceDegamma.place(view.force_degamma) |
              st::kSqTexResourceWord40_EndianSwap.place(view.endian) |
              st::kSqTexResourceWord40_Log2NumFragments.place(cayman ? log2_samples : 0) |
              st::kSqTexResourceWord40_DstSelX.place(view.swizzle[0]) | st::kSqTexResourceWord40_DstSelY.place(view.swizzle[1]) |
              st::kSqTexResourceWord40_DstSelZ.place(view.swizzle[2]) | st::kSqTexResourceWord40_DstSelW.place(view.swizzle[3]) |
              st::kSqTexResourceWord40_BaseLevel.place(view.base_level);
  w.word[5] = st::kSqTexResourceWord50_LastLevel.place(msaa ? log2_samples : view.last_level) |
              st::kSqTexResourceWord50_BaseArray.place(view.base_array) |
              st::kSqTexResourceWord50_LastArray.place(view.last_array);
  const uint32_t aniso_or_fmask = msaa ? st::kSqTexResourceWord60_FmaskBankHeight.place(fmask_height)
                                       : st::kSqTexResourceWord60_MaxAnisoRatio.place(view.last_level > view.base_level ? 4 : 0);
  w.word[6] = aniso_or_fmask | st::kSqTexResourceWord60_PerfModulation.place(view.perf_modulation) |
              st::kSqTexResourceWord60_Interlaced.place(view.interlaced) | st::kSqTexResourceWord60_TileSplit.place(split);
  w.word[7] = st::kSqTexResourceWord70_DataFormat.place(view.data_format) |
              st::kSqTexResourceWord70_MacroTileAspect.place(aspect) | st::kSqTexResourceWord70_BankWidth.place(width) |
              st::kSqTexResourceWord70_BankHeight.place(height) |
              st::kSqTexResourceWord70_DepthSampleOrder.place(view.depth_sample_order) |
              st::kSqTexResourceWord70_NumBanks.place(banks) |
              st::kSqTexResourceWord70_Type.place(st::kSqTexResourceWord70_SqTexVtxValidTexture);
  *out = w;
  return StateError::Ok;
}

StateError buffer_resource(const BufferView& view, ResourceWords* out) {
  if (view.address >= kAddressLimit) [[unlikely]] return StateError::Misaligned;
  if (view.bytes == 0 || view.bytes > (uint64_t{1} << 32) || view.bytes > kAddressLimit - view.address) [[unlikely]] {
    return StateError::BadArgument;
  }
  if (view.stride > 0x7FF) [[unlikely]] return StateError::FieldOverflow;
  if (cs_format(view.data_format) == nullptr || view.data_format > 0x3F) [[unlikely]] return StateError::BadArgument;
  if (!common_codes_ok(view.num_format, view.endian, view.swizzle)) [[unlikely]] return StateError::BadArgument;

  ResourceWords w;
  w.word[0] = static_cast<uint32_t>(view.address);
  w.word[1] = static_cast<uint32_t>(view.bytes - 1);
  w.word[2] = st::kSqVtxConstantWord20_BaseAddressHi.place(static_cast<uint32_t>(view.address >> 32)) |
              st::kSqVtxConstantWord20_Stride.place(view.stride) | st::kSqVtxConstantWord20_ClampX.place(view.clamp_x) |
              st::kSqVtxConstantWord20_DataFormat.place(view.data_format) |
              st::kSqVtxConstantWord20_NumFormatAll.place(view.num_format) |
              st::kSqVtxConstantWord20_FormatCompAll.place(view.format_comp_signed) |
              st::kSqVtxConstantWord20_SrfModeAll.place(view.srf_mode_no_zero) |
              st::kSqVtxConstantWord20_EndianSwap.place(view.endian);
  w.word[3] = st::kSqVtxConstantWord30_Uncached.place(view.uncached) | st::kSqVtxConstantWord30_DstSelX.place(view.swizzle[0]) |
              st::kSqVtxConstantWord30_DstSelY.place(view.swizzle[1]) | st::kSqVtxConstantWord30_DstSelZ.place(view.swizzle[2]) |
              st::kSqVtxConstantWord30_DstSelW.place(view.swizzle[3]);
  w.word[4] = view.elements;
  w.word[7] = st::kSqTexResourceWord70_Type.place(st::kSqTexResourceWord70_SqTexVtxValidBuffer);
  *out = w;
  return StateError::Ok;
}

StateError emit_resource(AmdEvergreenWordWriter& out, uint32_t slot, const ResourceWords& words, bool compute) {
  if (slot >= kResourceSlots) [[unlikely]] return StateError::BadIndex;
  if (out.room() < kSetResourceWords) [[unlikely]] return StateError::NoRoom;
  out.write(pm4::type3(st::kPkt3SetResource, 1 + kResourceDwords) | (compute ? kPacketComputeBit : 0));
  out.write(slot * kResourceDwords);
  for (uint32_t word : words.word) out.write(word);
  return StateError::Ok;
}

// --- samplers ----------------------------------------------------------------------------------------------------------------

StateError sampler_words(const SamplerState& s, SamplerWords* out) {
  const bool codes_ok = s.clamp_x <= 7 && s.clamp_y <= 7 && s.clamp_z <= 7 && s.mag_filter <= 3 && s.min_filter <= 3 &&
                        s.z_filter <= 2 && s.mip_filter <= 2 && s.border_type <= kBorderRegister && s.compare_function <= 7 &&
                        s.chroma_key <= 2;
  if (!codes_ok) [[unlikely]] return StateError::BadArgument;
  const uint32_t aniso = s.max_anisotropy;
  if (aniso == 0 || aniso > 16 || (aniso & (aniso - 1)) != 0) [[unlikely]] return StateError::BadArgument;
  if (s.perf_mip > 15 || s.perf_z > 15 || s.lod_bias_sec > 0x3F || s.aniso_bias > 0x3F) [[unlikely]] {
    return StateError::FieldOverflow;
  }
  // 4.8 fixed point: LOD 0..15 unsigned, bias -16..16 signed in 14 bits.
  const uint32_t min_lod = static_cast<uint32_t>(clamp_i32(s.min_lod, 0, 15 * 256));
  const uint32_t max_lod = static_cast<uint32_t>(clamp_i32(s.max_lod, 0, 15 * 256));
  const uint32_t bias = static_cast<uint32_t>(clamp_i32(s.lod_bias, -16 * 256, 16 * 256)) & 0x3FFF;

  SamplerWords w;
  w.word[0] = st::kSqTexSamplerWord00_ClampX.place(s.clamp_x) | st::kSqTexSamplerWord00_ClampY.place(s.clamp_y) |
              st::kSqTexSamplerWord00_ClampZ.place(s.clamp_z) | st::kSqTexSamplerWord00_XyMagFilter.place(s.mag_filter) |
              st::kSqTexSamplerWord00_XyMinFilter.place(s.min_filter) | st::kSqTexSamplerWord00_ZFilter.place(s.z_filter) |
              st::kSqTexSamplerWord00_MipFilter.place(s.mip_filter) |
              st::kSqTexSamplerWord00_MaxAnisoRatio.place(log2_exact(aniso)) |
              st::kSqTexSamplerWord00_BorderColorType.place(s.border_type) |
              st::kSqTexSamplerWord00_DepthCompareFunction.place(s.compare_function) |
              st::kSqTexSamplerWord00_ChromaKey.place(s.chroma_key);
  w.word[1] = st::kSqTexSamplerWord10_MinLod.place(min_lod) | st::kSqTexSamplerWord10_MaxLod.place(max_lod) |
              st::kSqTexSamplerWord10_PerfMip.place(s.perf_mip) | st::kSqTexSamplerWord10_PerfZ.place(s.perf_z);
  w.word[2] = st::kSqTexSamplerWord20_LodBias.place(bias) | st::kSqTexSamplerWord20_LodBiasSec.place(s.lod_bias_sec) |
              st::kSqTexSamplerWord20_McCoordTruncate.place(s.mc_coord_truncate) |
              st::kSqTexSamplerWord20_ForceDegamma.place(s.force_degamma) |
              st::kSqTexSamplerWord20_AnisoBias.place(s.aniso_bias) |
              st::kSqTexSamplerWord20_TruncateCoord.place(s.truncate_coord) |
              st::kSqTexSamplerWord20_DisableCubeWrap.place(s.disable_cube_wrap) | st::kSqTexSamplerWord20_Type.place(1);
  *out = w;
  return StateError::Ok;
}

uint32_t sampler_emit_words(const SamplerState& state) {
  return 2 + kSamplerDwords + (state.border_type == kBorderRegister ? 2 + 5 : 0);
}

StateError emit_sampler(AmdEvergreenWordWriter& out, Stage stage, uint32_t index, const SamplerState& state) {
  uint32_t slot = 0;
  if (!sampler_slot(stage, index, &slot)) [[unlikely]] return StateError::BadIndex;
  SamplerWords words;
  const StateError error = sampler_words(state, &words);
  if (error != StateError::Ok) [[unlikely]] return error;
  if (out.room() < sampler_emit_words(state)) [[unlikely]] return StateError::NoRoom;
  const uint32_t flags = stage == Stage::CS ? kPacketComputeBit : 0;
  out.write(pm4::type3(st::kPkt3SetSampler, 1 + kSamplerDwords) | flags);
  out.write(slot * kSamplerDwords);
  for (uint32_t word : words.word) out.write(word);
  if (state.border_type == kBorderRegister) {
    out.write(pm4::type3(st::kPkt3SetConfigReg, 1 + 5) | flags);
    out.write((border_color_register(stage) - st::kEvergreenConfigRegOffset) >> 2);
    out.write(index);
    for (uint32_t channel : state.border_color) out.write(channel);
  }
  return StateError::Ok;
}

// --- 11.8 cache flushes ------------------------------------------------------------------------------------------------------

bool AmdEvergreenCacheFlusher::coher_cntl(const FlushRequest& r, uint32_t* out) const {
  if (r.color_targets >= (1u << 12) || r.streamout_buffers >= (1u << 4)) [[unlikely]] return false;
  // Without a vertex cache (Cedar, Palm, Sumo, Sumo2, Caicos) the vertex-cache work goes through the texture cache.
  const uint32_t vc = vertex_cache_ ? st::kCpCoherCntl_VcActionEna.mask() : st::kCpCoherCntl_TcActionEna.mask();
  const uint32_t tc = st::kCpCoherCntl_TcActionEna.mask();
  const uint32_t sh = st::kCpCoherCntl_ShActionEna.mask();
  const uint32_t smx = st::kCpCoherCntl_SmxActionEna.mask();
  uint32_t cntl = 0;
  if (r.constants || r.streamout_buffers != 0) cntl |= sh | vc;
  if (r.vertex_buffers || r.streamout_buffers != 0) cntl |= vc;
  if (r.textures || r.streamout_buffers != 0) cntl |= tc | (vertex_cache_ ? st::kCpCoherCntl_VcActionEna.mask() : 0);
  if (r.color_targets != 0) {
    // CB0-7 dest bases are bits 6-13, CB8-11 bits 15-18 (bit 14 is the DB's).
    const uint32_t low = (r.color_targets & 0xFF) << 6;
    const uint32_t high = (r.color_targets >> 8) << 15;
    cntl |= st::kCpCoherCntl_CbActionEna.mask() | low | high | smx;
  }
  if (r.streamout_buffers != 0) cntl |= (r.streamout_buffers << 2) | smx;
  if (r.depth) cntl |= st::kCpCoherCntl_DbActionEna.mask() | st::kCpCoherCntl_DbDestBaseEna.mask() | smx;
  if (r.depth_meta) cntl |= pm4::kCoherFullCache;
  *out = cntl;
  return true;
}

uint32_t AmdEvergreenCacheFlusher::flush_words(const FlushRequest& r) const {
  uint32_t cntl = 0;
  if (!coher_cntl(r, &cntl)) [[unlikely]] return 0;
  uint32_t words = 0;
  if (dispatch_pending_ && cntl != 0) words += 2 + 2;   // CS_PARTIAL_FLUSH, DEALLOC_STATE
  words += r.ps_partial_flush ? 2 : 0;
  words += r.cs_partial_flush ? 2 : 0;
  words += (r.wait_3d_idle || r.wait_cp_dma_idle) ? pm4::kSetConfigRegWords : 0;
  words += r.depth_meta ? 2 : 0;
  words += (r.color_targets != 0 || r.depth || r.streamout_buffers != 0) ? 2 : 0;
  words += cntl != 0 ? 5 : 0;
  return words;
}

bool AmdEvergreenCacheFlusher::emit_flush(AmdEvergreenWordWriter& out, const FlushRequest& r, bool compute) {
  uint32_t cntl = 0;
  if (!coher_cntl(r, &cntl)) [[unlikely]] return false;
  const uint32_t words = flush_words(r);
  if (words == 0 || out.room() < words) [[unlikely]] return false;
  const uint32_t flags = compute ? kPacketComputeBit : 0;
  if (dispatch_pending_ && cntl != 0) {
    // 11.8 Cayman rule: a SURFACE_SYNC after a dispatch without these hangs the GPU.
    write_event(out, st::kEventTypeCsPartialFlush, 4, flags);
    out.write(pm4::type3(st::kPkt3DeallocState, 1) | flags);
    out.write(0);
    dispatch_pending_ = false;
  }
  if (r.ps_partial_flush) write_event(out, st::kEventTypePsPartialFlush, 4, flags);
  if (r.cs_partial_flush) write_event(out, st::kEventTypeCsPartialFlush, 4, flags);
  if (r.wait_3d_idle || r.wait_cp_dma_idle) {
    out.write(pm4::type3(st::kPkt3SetConfigReg, 2) | flags);
    out.write((st::kWaitUntil - st::kEvergreenConfigRegOffset) >> 2);
    out.write(st::kWaitUntil_Wait3dIdle.place(r.wait_3d_idle) | st::kWaitUntil_WaitCpDmaIdle.place(r.wait_cp_dma_idle));
  }
  if (r.depth_meta) write_event(out, st::kEventTypeFlushAndInvDbMeta, 0, flags);
  if (r.color_targets != 0 || r.depth || r.streamout_buffers != 0) {
    write_event(out, st::kEventTypeCacheFlushAndInvEvent, 0, flags);
  }
  if (cntl != 0) {
    out.write(pm4::type3(st::kPkt3SurfaceSync, 4) | flags);
    out.write(cntl);
    out.write(0xFFFFFFFFu);
    out.write(0);
    out.write(kSurfaceSyncPollInterval);
  }
  return true;
}

}  // namespace hardware::amd_evergreen::shader_state
