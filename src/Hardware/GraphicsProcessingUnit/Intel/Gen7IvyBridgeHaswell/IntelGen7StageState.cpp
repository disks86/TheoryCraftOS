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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7StageState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DocTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;
using layout::Field;

namespace {

namespace L = layout::gen7;
namespace H = layout::gen75;

// Fields that the generations share keep one name; the static_asserts pin the ones the encoders take from one generation only.
static_assert(L::gfx3dstate_vs::kDwords == kVsDwords && H::gfx3dstate_vs::kDwords == kVsDwords);
static_assert(L::gfx3dstate_hs::kDwords == kHsDwords && H::gfx3dstate_hs::kDwords == kHsDwords);
static_assert(L::gfx3dstate_te::kDwords == kTeDwords && L::gfx3dstate_ds::kDwords == kDsDwords && H::gfx3dstate_ds::kDwords == kDsDwords);
static_assert(L::gfx3dstate_gs::kDwords == kGsDwords && H::gfx3dstate_gs::kDwords == kGsDwords);
static_assert(L::gfx3dstate_ps::kDwords == kPsDwords && H::gfx3dstate_ps::kDwords == kPsDwords);
static_assert(L::gfx3dstate_streamout::kDwords == kStreamOutDwords && L::gfx3dstate_so_buffer::kDwords == kSoBufferDwords);
static_assert(L::gfx3dstate_clip::kDwords == kClipDwords && L::gfx3dstate_sf::kDwords == kSfDwords && H::gfx3dstate_sf::kDwords == kSfDwords);
static_assert(L::gfx3dstate_sbe::kDwords == kSbeDwords && H::gfx3dstate_sbe::kDwords == kSbeDwords);
static_assert(L::gfx3dstate_wm::kDwords == kWmDwords && H::gfx3dstate_wm::kDwords == kWmDwords);
static_assert(H::gfx3dstate_rast_multisample::kDwords == kRastMultisampleDwords);
static_assert(L::gfx3dstate_constant_vs::kDwords == kConstantDwords && L::sf_clip_viewport::kDwords == kSfClipViewportDwords);
static_assert(L::cc_viewport::kDwords == kCcViewportDwords && L::scissor_rect::kDwords == kScissorDwords);
static_assert(L::blend_state_entry::kDwords == kBlendEntryDwords && L::depth_stencil_state::kDwords == kDepthStencilDwords);
static_assert(L::color_calc_state::kDwords == kColorCalcDwords && L::gfx3dstate_line_stipple::kDwords == kLineStippleDwords);
static_assert(L::gfx3dstate_poly_stipple_pattern::kDwords == kPolyStipplePatternDwords &&
              L::gfx3dstate_poly_stipple_pattern::kGroup0.first_dword == 1 && L::gfx3dstate_poly_stipple_pattern::kGroup0.count == kPolyStippleRows);
static_assert(L::gfx3dstate_chroma_key::kDwords == kChromaKeyDwords && L::gfx3dstate_monofilter_size::kDwords == kMonofilterDwords);
static_assert(L::gfx3dstate_sbe::kGroup0.first_dword == 2 && L::gfx3dstate_sbe::kGroup0.count == kSbeOverrides &&
              L::gfx3dstate_sbe::kGroup0.element_bits == 16 && H::gfx3dstate_sbe::kGroup0.first_dword == 2);
// The SBE fields, the SF fields other than the two Haswell additions, and the WM fields other than the Haswell additions are at the
// same place on both generations (the companion lists the differences): the encoders use the Ivy Bridge names for them.
static_assert(H::gfx3dstate_sbe::kNumberOfSfOutputAttributes.mask() == L::gfx3dstate_sbe::kNumberOfSfOutputAttributes.mask() &&
              H::gfx3dstate_sbe::kAttributeSwizzleControlMode.mask() == L::gfx3dstate_sbe::kAttributeSwizzleControlMode.mask());
static_assert(H::gfx3dstate_sf::kLineWidth.mask() == L::gfx3dstate_sf::kLineWidth.mask() &&
              H::gfx3dstate_sf::kScissorRectangleEnable.mask() == L::gfx3dstate_sf::kScissorRectangleEnable.mask() &&
              H::gfx3dstate_sf::kLastPixelEnable.mask() == L::gfx3dstate_sf::kLastPixelEnable.mask());
static_assert(H::gfx3dstate_wm::kStatisticsEnable.mask() == L::gfx3dstate_wm::kStatisticsEnable.mask() &&
              H::gfx3dstate_wm::kBarycentricInterpolationMode.mask() == L::gfx3dstate_wm::kBarycentricInterpolationMode.mask() &&
              H::gfx3dstate_wm::kMultisampleDispatchMode.mask() == L::gfx3dstate_wm::kMultisampleDispatchMode.mask());
static_assert(H::gfx3dstate_rast_multisample::kSample0YOffset.dword == 2 && H::gfx3dstate_rast_multisample::kSample0YOffset.shift == 0 &&
              H::gfx3dstate_rast_multisample::kSample0XOffset.shift == 4 && H::gfx3dstate_rast_multisample::kSample1YOffset.shift == 8 &&
              H::gfx3dstate_rast_multisample::kSample4YOffset.dword == 3 && H::gfx3dstate_rast_multisample::kSample15XOffset.dword == 5 &&
              H::gfx3dstate_rast_multisample::kSample15XOffset.shift == 28);

constexpr Field kNoField{0xffff, 0, 0};
constexpr bool has(Field f) { return f.dword != 0xffff; }

// Fills one command or structure: every value is checked against its field; the output is zeroed first and again on failure.
class Pack {
 public:
  explicit Pack(ArrayView<uint32_t> out) : out_(out) {
    for (uint32_t& d : out_) d = 0;
  }
  void header(uint32_t header, uint32_t dwords, uint32_t bias) { out_[0] = header | (dwords - bias); }
  void put(Field f, uint32_t value) {
    bad_ |= !f.fits(value);
    out_[f.dword] |= f.place(value);
  }
  void flag(Field f, bool value) { out_[f.dword] |= f.place(value ? 1u : 0u); }
  // An offset or address whose bits below the field are flags or zero: it must be aligned to them.
  void aligned(Field f, uint32_t value) {
    const uint32_t low = f.shift == 0 ? 0u : (1u << f.shift) - 1u;
    bad_ |= (value & low) != 0;
    put(f, value >> f.shift);
  }
  // A field that exists only on Haswell: asking for it elsewhere is Unsupported.
  void haswell_flag(bool hsw, Field f, bool value) {
    if (!value) return;
    if (!hsw || !has(f)) [[unlikely]] {
      unsupported_ = true;
      return;
    }
    flag(f, true);
  }
  void reject() { bad_ = true; }
  void reject_if(bool condition) { bad_ |= condition; }
  [[nodiscard]] MemStatus finish() {
    if (unsupported_ | bad_) [[unlikely]] {
      for (uint32_t& d : out_) d = 0;
      return unsupported_ ? MemStatus::Unsupported : MemStatus::BadArgument;
    }
    return MemStatus::Ok;
  }

 private:
  ArrayView<uint32_t> out_;
  bool bad_ = false;
  bool unsupported_ = false;
};

// Where a stage's StageProgram fields are, per stage and generation (kNoField: the stage has no such field).
struct ProgramFields {
  Field kernel, binding_entries, sampler_count, alternate_float, vector_mask, single_flow, software_exception, illegal_opcode,
      mask_stack, scratch, scratch_base, max_threads, statistics, uav, priority;
};

template <typename N>
constexpr ProgramFields common_fields() {
  return {N::kKernelStartPointer, N::kBindingTableEntryCount, N::kSamplerCount, N::kFloatingPointMode, N::kVectorMaskEnable, kNoField,
          N::kSoftwareExceptionEnable, N::kIllegalOpcodeExceptionEnable, kNoField, N::kPerThreadScratchSpace, N::kScratchSpaceBasePointer,
          N::kMaximumNumberOfThreads, N::kStatisticsEnable, kNoField, kNoField};
}
// Namespaces cannot be template arguments: a small wrapper type per stage and generation names the fields common_fields() reads.
#define TCOS_GEN7_LAYOUT_TYPE(name, ns)                                                                                                \
  struct name {                                                                                                                       \
    static constexpr Field kKernelStartPointer = ns::kKernelStartPointer, kBindingTableEntryCount = ns::kBindingTableEntryCount,     \
                           kSamplerCount = ns::kSamplerCount, kFloatingPointMode = ns::kFloatingPointMode,                          \
                           kVectorMaskEnable = ns::kVectorMaskEnable, kSoftwareExceptionEnable = ns::kSoftwareExceptionEnable,      \
                           kIllegalOpcodeExceptionEnable = ns::kIllegalOpcodeExceptionEnable,                                       \
                           kPerThreadScratchSpace = ns::kPerThreadScratchSpace, kScratchSpaceBasePointer = ns::kScratchSpaceBasePointer, \
                           kMaximumNumberOfThreads = ns::kMaximumNumberOfThreads, kStatisticsEnable = ns::kStatisticsEnable;         \
  }
TCOS_GEN7_LAYOUT_TYPE(VsIvb, L::gfx3dstate_vs);
TCOS_GEN7_LAYOUT_TYPE(VsHsw, H::gfx3dstate_vs);
TCOS_GEN7_LAYOUT_TYPE(HsIvb, L::gfx3dstate_hs);
TCOS_GEN7_LAYOUT_TYPE(HsHsw, H::gfx3dstate_hs);
TCOS_GEN7_LAYOUT_TYPE(DsIvb, L::gfx3dstate_ds);
TCOS_GEN7_LAYOUT_TYPE(DsHsw, H::gfx3dstate_ds);
TCOS_GEN7_LAYOUT_TYPE(GsIvb, L::gfx3dstate_gs);
TCOS_GEN7_LAYOUT_TYPE(GsHsw, H::gfx3dstate_gs);
#undef TCOS_GEN7_LAYOUT_TYPE

ProgramFields vs_fields(bool hsw) {
  ProgramFields f = hsw ? common_fields<VsHsw>() : common_fields<VsIvb>();
  f.single_flow = L::gfx3dstate_vs::kSingleVertexDispatch;
  if (hsw) {
    f.uav = H::gfx3dstate_vs::kVsAccessesUav;
    f.priority = H::gfx3dstate_vs::kThreadPriority;
  }
  return f;
}
ProgramFields hs_fields(bool hsw) {
  ProgramFields f = hsw ? common_fields<HsHsw>() : common_fields<HsIvb>();
  f.single_flow = L::gfx3dstate_hs::kSingleProgramFlow;
  if (hsw) {
    f.uav = H::gfx3dstate_hs::kHsAccessesUav;
    f.priority = H::gfx3dstate_hs::kThreadDispatchPriority;
  }
  return f;
}
ProgramFields ds_fields(bool hsw) {
  ProgramFields f = hsw ? common_fields<DsHsw>() : common_fields<DsIvb>();
  f.single_flow = L::gfx3dstate_ds::kSingleDomainPointDispatch;
  if (hsw) {
    f.uav = H::gfx3dstate_ds::kAccessesUav;
    f.priority = H::gfx3dstate_ds::kThreadDispatchPriority;
  }
  return f;
}
ProgramFields gs_fields(bool hsw) {
  ProgramFields f = hsw ? common_fields<GsHsw>() : common_fields<GsIvb>();
  f.single_flow = L::gfx3dstate_gs::kSingleProgramFlow;
  f.mask_stack = L::gfx3dstate_gs::kMaskStackExceptionEnable;
  f.priority = L::gfx3dstate_gs::kThreadPriority;   // on both generations
  if (hsw) f.uav = H::gfx3dstate_gs::kGsAccessesUav;
  return f;
}
static_assert(H::gfx3dstate_vs::kSingleVertexDispatch.mask() == L::gfx3dstate_vs::kSingleVertexDispatch.mask() &&
              H::gfx3dstate_hs::kSingleProgramFlow.mask() == L::gfx3dstate_hs::kSingleProgramFlow.mask() &&
              H::gfx3dstate_ds::kSingleDomainPointDispatch.mask() == L::gfx3dstate_ds::kSingleDomainPointDispatch.mask() &&
              H::gfx3dstate_gs::kSingleProgramFlow.mask() == L::gfx3dstate_gs::kSingleProgramFlow.mask() &&
              H::gfx3dstate_gs::kMaskStackExceptionEnable.mask() == L::gfx3dstate_gs::kMaskStackExceptionEnable.mask() &&
              H::gfx3dstate_gs::kThreadPriority.mask() == L::gfx3dstate_gs::kThreadPriority.mask());

void pack_program(Pack& p, const Gen7Variant& variant, Stage stage, const ProgramFields& f, const StageProgram& prog) {
  const bool hsw = variant.hsw();
  p.aligned(f.kernel, prog.kernel);
  p.put(f.binding_entries, prog.binding_table_entries);
  uint32_t samplers = 0;
  if (!sampler_count_field(prog.samplers, &samplers)) [[unlikely]] p.reject();
  p.put(f.sampler_count, samplers);
  p.flag(f.alternate_float, prog.alternate_float);
  p.flag(f.vector_mask, prog.vector_mask);
  if (has(f.single_flow)) p.flag(f.single_flow, prog.single_program_flow);
  else p.reject_if(prog.single_program_flow);
  p.flag(f.software_exception, prog.software_exception);
  p.flag(f.illegal_opcode, prog.illegal_opcode_exception);
  if (has(f.mask_stack)) p.flag(f.mask_stack, prog.mask_stack_exception);
  else p.reject_if(prog.mask_stack_exception);
  if (prog.scratch_bytes != 0) {
    uint32_t scratch = 0;
    if (!stage_scratch_field(prog.scratch_bytes, &scratch)) [[unlikely]] p.reject();
    p.put(f.scratch, scratch);
    p.aligned(f.scratch_base, prog.scratch_base);
  } else {
    p.reject_if(prog.scratch_base != 0);
  }
  const uint32_t limit = max_stage_threads(variant, stage);
  const uint32_t threads = prog.max_threads == 0 ? limit : prog.max_threads;
  p.reject_if(threads > limit);
  p.put(f.max_threads, threads - 1u);
  if (has(f.statistics)) p.flag(f.statistics, prog.statistics);
  p.haswell_flag(hsw, f.uav, prog.accesses_uav);
  if (stage == Stage::Gs) p.flag(f.priority, prog.high_priority);
  else p.haswell_flag(hsw, f.priority, prog.high_priority);
}

uint32_t depth_format_field(DepthFormat format) { return static_cast<uint32_t>(format); }

void pack_provoking(Pack& p, Field fan, Field line, Field tri, const ProvokingVertex& pv) {
  p.reject_if(pv.triangle_fan > 2 || pv.line > 1 || pv.triangle > 2);
  p.put(fan, pv.triangle_fan);
  p.put(line, pv.line);
  p.put(tri, pv.triangle);
}

}  // namespace

uint32_t max_stage_threads(const Gen7Variant& variant, Stage stage) {
  const doc::Resources& r = resources(variant);
  switch (stage) {
    case Stage::Vs: return r.max_vs_threads;
    case Stage::Hs: return r.max_hs_threads;
    case Stage::Ds: return r.max_ds_threads;
    case Stage::Gs: return r.max_gs_threads;
    case Stage::Ps: return r.max_ps_threads;
  }
  return 0;
}

bool stage_scratch_field(uint32_t bytes, uint32_t* field) {
  if (bytes < 1024u || bytes > (2u << 20) || (bytes & (bytes - 1u)) != 0) [[unlikely]] return false;
  *field = static_cast<uint32_t>(__builtin_ctz(bytes)) - 10u;   // bytes != 0
  return true;
}

bool sampler_count_field(uint32_t samplers, uint32_t* field) {
  if (samplers > 16) [[unlikely]] return false;
  *field = (samplers + 3u) / 4u;
  return true;
}

// --- Shader stages ----------------------------------------------------------------------------------------------------------------

MemStatus encode_vs(const Gen7Variant& variant, const VsState& s, uint32_t (&out)[kVsDwords]) {
  namespace vs = L::gfx3dstate_vs;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(vs::kHeader, vs::kDwords, vs::kBias);
  if (!s.enable) return p.finish();
  pack_program(p, variant, Stage::Vs, vs_fields(variant.hsw()), s.program);
  p.put(vs::kDispatchGrfStartRegisterForUrbData, s.urb.grf_start);
  p.put(vs::kVertexUrbEntryReadOffset, s.urb.offset);
  p.put(vs::kVertexUrbEntryReadLength, s.urb.length);
  p.flag(vs::kEnable, true);
  p.flag(vs::kVertexCacheDisable, s.vertex_cache_disable);
  return p.finish();
}

MemStatus encode_hs(const Gen7Variant& variant, const HsState& s, uint32_t (&out)[kHsDwords]) {
  namespace hs = L::gfx3dstate_hs;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(hs::kHeader, hs::kDwords, hs::kBias);
  if (!s.enable) return p.finish();
  pack_program(p, variant, Stage::Hs, hs_fields(variant.hsw()), s.program);
  p.reject_if(s.instances == 0);
  p.put(hs::kInstanceCount, s.instances - 1u);
  p.put(hs::kDispatchGrfStartRegisterForUrbData, s.urb.grf_start);
  p.put(hs::kVertexUrbEntryReadOffset, s.urb.offset);
  p.put(hs::kVertexUrbEntryReadLength, s.urb.length);
  p.flag(hs::kIncludeVertexHandles, s.include_vertex_handles);
  p.put(variant.hsw() ? H::gfx3dstate_hs::kSemaphoreHandle : hs::kSemaphoreHandle, s.semaphore_handle);
  p.flag(hs::kEnable, true);
  return p.finish();
}

MemStatus encode_te(const TeState& s, uint32_t (&out)[kTeDwords]) {
  namespace te = L::gfx3dstate_te;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(te::kHeader, te::kDwords, te::kBias);
  if (!s.enable) return p.finish();
  p.reject_if(static_cast<uint32_t>(s.domain) > te::kTeDomain_Isoline || static_cast<uint32_t>(s.topology) > te::kOutputTopology_TriCcw ||
              static_cast<uint32_t>(s.partitioning) > te::kPartitioning_EvenFractional);
  p.flag(te::kTeEnable, true);
  p.put(te::kTeMode, s.software_tessellation ? te::kTeMode_SwTess : te::kTeMode_HwTess);
  p.put(te::kTeDomain, static_cast<uint32_t>(s.domain));
  p.put(te::kOutputTopology, static_cast<uint32_t>(s.topology));
  p.put(te::kPartitioning, static_cast<uint32_t>(s.partitioning));
  p.put(te::kMaximumTessellationFactorOdd, s.max_factor_odd);
  p.put(te::kMaximumTessellationFactorNotOdd, s.max_factor_not_odd);
  return p.finish();
}

MemStatus encode_ds(const Gen7Variant& variant, const DsState& s, uint32_t (&out)[kDsDwords]) {
  namespace ds = L::gfx3dstate_ds;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(ds::kHeader, ds::kDwords, ds::kBias);
  if (!s.enable) return p.finish();
  pack_program(p, variant, Stage::Ds, ds_fields(variant.hsw()), s.program);
  p.put(ds::kDispatchGrfStartRegisterForUrbData, s.urb.grf_start);
  p.put(ds::kPatchUrbEntryReadOffset, s.urb.offset);
  p.put(ds::kPatchUrbEntryReadLength, s.urb.length);
  p.flag(ds::kEnable, true);
  p.flag(ds::kDsCacheDisable, s.cache_disable);
  p.flag(ds::kComputeWCoordinateEnable, s.compute_w);
  return p.finish();
}

MemStatus encode_gs(const Gen7Variant& variant, const GsState& s, uint32_t (&out)[kGsDwords]) {
  namespace gs = L::gfx3dstate_gs;
  namespace gh = H::gfx3dstate_gs;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(gs::kHeader, gs::kDwords, gs::kBias);
  if (!s.enable) return p.finish();
  const bool hsw = variant.hsw();
  pack_program(p, variant, Stage::Gs, gs_fields(hsw), s.program);
  p.put(gs::kDispatchGrfStartRegisterForUrbData, s.urb.grf_start);
  p.put(gs::kVertexUrbEntryReadOffset, s.urb.offset);
  p.put(gs::kVertexUrbEntryReadLength, s.urb.length);
  p.flag(gs::kIncludeVertexHandles, s.include_vertex_handles);
  p.put(gs::kOutputTopology, s.output_topology);
  p.put(gs::kOutputVertexSize, s.output_vertex_size);
  p.flag(gs::kEnable, true);
  p.flag(gs::kDiscardAdjacency, s.discard_adjacency);
  p.put(gs::kReorderMode, gs::kReorderMode_Trailing);   // section 11: set on both generations
  p.flag(gs::kHint, s.hint);
  p.flag(gs::kIncludePrimitiveId, s.include_primitive_id);
  p.put(gs::kGsInvocationsIncrementValue, s.invocations_increment);
  p.reject_if(static_cast<uint32_t>(s.dispatch) > gs::kDispatchMode_DualObject);
  p.put(gs::kDispatchMode, static_cast<uint32_t>(s.dispatch));
  p.put(gs::kDefaultStreamid, s.default_stream);
  p.put(gs::kInstanceControl, s.instance_control);
  p.put(gs::kControlDataHeaderSize, s.control_data_header_size);
  p.put(hsw ? gh::kControlDataFormat : gs::kControlDataFormat, s.control_data_sid ? gs::kControlDataFormat_GsctlSid : gs::kControlDataFormat_GsctlCut);
  p.put(hsw ? gh::kSemaphoreHandle : gs::kSemaphoreHandle, s.semaphore_handle);
  return p.finish();
}

MemStatus encode_ps(const Gen7Variant& variant, const PsState& s, uint32_t (&out)[kPsDwords]) {
  namespace ps = L::gfx3dstate_ps;
  namespace ph = H::gfx3dstate_ps;
  const bool hsw = variant.hsw();
  const StageProgram& prog = s.program;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(ps::kHeader, ps::kDwords, ps::kBias);
  p.aligned(ps::kKernelStartPointer0, prog.kernel);
  p.aligned(ps::kKernelStartPointer1, s.kernel1);
  p.aligned(ps::kKernelStartPointer2, s.kernel2);
  p.put(ps::kBindingTableEntryCount, prog.binding_table_entries);
  uint32_t samplers = 0;
  if (!sampler_count_field(prog.samplers, &samplers)) [[unlikely]] p.reject();
  p.put(ps::kSamplerCount, samplers);
  p.flag(ps::kFloatingPointMode, prog.alternate_float);
  p.flag(ps::kVectorMaskEnable, prog.vector_mask);
  p.flag(ps::kSingleProgramFlow, prog.single_program_flow);
  p.flag(ps::kSoftwareExceptionEnable, prog.software_exception);
  p.flag(ps::kIllegalOpcodeExceptionEnable, prog.illegal_opcode_exception);
  p.flag(ps::kMaskStackExceptionEnable, prog.mask_stack_exception);
  p.reject_if(static_cast<uint32_t>(s.rounding) > ps::kRoundingMode_Rtz);
  p.put(ps::kRoundingMode, static_cast<uint32_t>(s.rounding));
  p.put(ps::kDenormalMode, s.denormals_retained ? ps::kDenormalMode_Ret : ps::kDenormalMode_Ftz);
  if (prog.scratch_bytes != 0) {
    uint32_t scratch = 0;
    if (!stage_scratch_field(prog.scratch_bytes, &scratch)) [[unlikely]] p.reject();
    p.put(ps::kPerThreadScratchSpace, scratch);
    p.aligned(ps::kScratchSpaceBasePointer, prog.scratch_base);
  } else {
    p.reject_if(prog.scratch_base != 0);
  }
  // The hardware needs one dispatch mode even with thread dispatch off in 3DSTATE_WM (section 11).
  p.reject_if(!(s.dispatch8 | s.dispatch16 | s.dispatch32));
  p.flag(ps::kF8PixelDispatchEnable, s.dispatch8);
  p.flag(ps::kF16PixelDispatchEnable, s.dispatch16);
  p.flag(ps::kF32PixelDispatchEnable, s.dispatch32);
  const uint32_t offset = static_cast<uint32_t>(s.position_offset);
  p.reject_if(offset == 1 || offset > ps::kPositionXyOffsetSelect_PosoffsetSample);
  p.put(ps::kPositionXyOffsetSelect, offset);
  p.reject_if(s.render_target_resolve & s.render_target_fast_clear);
  p.flag(ps::kRenderTargetResolveEnable, s.render_target_resolve);
  p.flag(ps::kRenderTargetFastClearEnable, s.render_target_fast_clear);
  p.flag(ps::kDualSourceBlendEnable, s.dual_source_blend);
  p.flag(ps::kOmaskPresentToRendertarget, s.omask_to_render_target);
  p.flag(ps::kAttributeEnable, s.attributes);
  p.flag(ps::kPushConstantEnable, s.push_constants);
  const uint32_t limit = max_stage_threads(variant, Stage::Ps);
  const uint32_t threads = prog.max_threads == 0 ? limit : prog.max_threads;
  p.reject_if(threads > limit);
  p.put(hsw ? ph::kMaximumNumberOfThreads : ps::kMaximumNumberOfThreads, threads - 1u);
  p.put(ps::kDispatchGrfStartRegisterForConstantSetupData0, s.grf_start[0]);
  p.put(ps::kDispatchGrfStartRegisterForConstantSetupData1, s.grf_start[1]);
  p.put(ps::kDispatchGrfStartRegisterForConstantSetupData2, s.grf_start[2]);
  p.haswell_flag(hsw, ph::kPsAccessesUav, prog.accesses_uav);
  p.haswell_flag(hsw, ph::kThreadPriority, prog.high_priority);
  if (hsw) p.put(ph::kSampleMask, s.sample_mask);
  else if (s.sample_mask != 0xff) [[unlikely]] p.haswell_flag(false, ph::kSampleMask, true);
  return p.finish();
}

// --- Stream output ----------------------------------------------------------------------------------------------------------------

MemStatus encode_streamout(const StreamOutState& s, uint32_t (&out)[kStreamOutDwords]) {
  namespace so = L::gfx3dstate_streamout;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(so::kHeader, so::kDwords, so::kBias);
  p.flag(so::kSoFunctionEnable, s.enable);
  p.flag(so::kRenderingDisable, s.rendering_disable);
  p.put(so::kRenderStreamSelect, s.render_stream);
  p.flag(so::kReorderMode, s.reorder_trailing);
  p.flag(so::kSoStatisticsEnable, s.statistics);
  p.reject_if(s.buffer_mask > 0xfu);
  p.flag(so::kSoBufferEnable0, (s.buffer_mask & 1u) != 0);
  p.flag(so::kSoBufferEnable1, (s.buffer_mask & 2u) != 0);
  p.flag(so::kSoBufferEnable2, (s.buffer_mask & 4u) != 0);
  p.flag(so::kSoBufferEnable3, (s.buffer_mask & 8u) != 0);
  const Field offsets[4] = {so::kStream0VertexReadOffset, so::kStream1VertexReadOffset, so::kStream2VertexReadOffset, so::kStream3VertexReadOffset};
  const Field lengths[4] = {so::kStream0VertexReadLength, so::kStream1VertexReadLength, so::kStream2VertexReadLength, so::kStream3VertexReadLength};
  for (uint32_t i = 0; i < 4; ++i) {
    p.put(offsets[i], s.read_offset[i]);
    p.put(lengths[i], s.read_length[i]);
  }
  return p.finish();
}

MemStatus encode_so_buffer(const SoBuffer& b, uint32_t (&out)[kSoBufferDwords]) {
  namespace sob = L::gfx3dstate_so_buffer;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(sob::kHeader, sob::kDwords, sob::kBias);
  p.put(sob::kSoBufferIndex, b.index);
  p.put(sob::kSurfacePitch, b.pitch);
  p.put(sob::kMocs, b.mocs);
  p.aligned(sob::kSurfaceBaseAddress, b.address);
  // The end is exclusive, rounded up to a dword; it must not wrap the 4 GiB space.
  const uint64_t end = (static_cast<uint64_t>(b.address) + b.bytes + 3u) & ~uint64_t{3};
  p.reject_if(b.bytes == 0 || end > 0xffffffffull);
  p.aligned(sob::kSurfaceEndAddress, static_cast<uint32_t>(end));
  return p.finish();
}

// --- Fixed-function setup ---------------------------------------------------------------------------------------------------------

MemStatus encode_clip(const ClipState& s, uint32_t (&out)[kClipDwords]) {
  namespace clip = L::gfx3dstate_clip;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(clip::kHeader, clip::kDwords, clip::kBias);
  p.put(clip::kUserClipDistanceCullTestEnableBitmask, s.user_clip_cull_mask);
  p.flag(clip::kStatisticsEnable, s.statistics);
  p.put(clip::kCullMode, static_cast<uint32_t>(s.cull));
  p.flag(clip::kEarlyCullEnable, s.early_cull);
  p.flag(clip::kVertexSubPixelPrecisionSelect, s.subpixel_4bit);
  p.flag(clip::kFrontWinding, s.front_ccw);
  pack_provoking(p, clip::kTriangleFanProvokingVertexSelect, clip::kLineStripListProvokingVertexSelect,
                 clip::kTriangleStripListProvokingVertexSelect, s.provoking);
  p.flag(clip::kNonPerspectiveBarycentricEnable, s.non_perspective_barycentric);
  p.flag(clip::kPerspectiveDivideDisable, s.perspective_divide_disable);
  const uint32_t mode = static_cast<uint32_t>(s.mode);
  p.reject_if(mode != clip::kClipMode_ClipmodeNormal && mode != clip::kClipMode_ClipmodeRejectAll && mode != clip::kClipMode_ClipmodeAcceptAll);
  p.put(clip::kClipMode, mode);
  p.put(clip::kUserClipDistanceClipTestEnableBitmask, s.user_clip_test_mask);
  p.flag(clip::kGuardbandClipTestEnable, s.guardband_test);
  p.flag(clip::kViewportZClipTestEnable, s.viewport_z_test);
  p.flag(clip::kViewportXyClipTestEnable, s.viewport_xy_test);
  p.put(clip::kApiMode, s.api_d3d ? clip::kApiMode_ApimodeD3d : clip::kApiMode_ApimodeOgl);
  p.flag(clip::kClipEnable, s.enable);
  p.reject_if(s.max_viewport_index >= kMaxViewports);
  p.put(clip::kMaximumVpIndex, s.max_viewport_index);
  p.flag(clip::kForceZeroRtaIndexEnable, s.force_zero_rta_index);
  p.reject_if(s.min_point_width > s.max_point_width);
  p.put(clip::kMinimumPointWidth, s.min_point_width);
  p.put(clip::kMaximumPointWidth, s.max_point_width);
  return p.finish();
}

MemStatus encode_sf(const Gen7Variant& variant, const SfState& s, uint32_t (&out)[kSfDwords]) {
  namespace sf = L::gfx3dstate_sf;
  namespace sh = H::gfx3dstate_sf;
  const bool hsw = variant.hsw();
  Pack p{ArrayView<uint32_t>(out)};
  p.header(sf::kHeader, sf::kDwords, sf::kBias);
  p.flag(sf::kFrontWinding, s.front_ccw);
  p.flag(sf::kViewportTransformEnable, s.viewport_transform);
  p.reject_if(static_cast<uint32_t>(s.front_fill) > sf::kFrontfaceFillMode_Point || static_cast<uint32_t>(s.back_fill) > sf::kBackfaceFillMode_Point);
  p.put(sf::kFrontfaceFillMode, static_cast<uint32_t>(s.front_fill));
  p.put(sf::kBackfaceFillMode, static_cast<uint32_t>(s.back_fill));
  p.flag(sf::kGlobalDepthOffsetEnablePoint, s.depth_offset_point);
  p.flag(sf::kGlobalDepthOffsetEnableWireframe, s.depth_offset_wireframe);
  p.flag(sf::kGlobalDepthOffsetEnableSolid, s.depth_offset_solid);
  p.flag(sf::kStatisticsEnable, s.statistics);
  p.flag(sf::kLegacyGlobalDepthBiasEnable, s.legacy_depth_bias);
  const uint32_t depth = depth_format_field(s.depth_format);
  p.reject_if(depth != sf::kDepthBufferSurfaceFormat_D32Float && depth != sf::kDepthBufferSurfaceFormat_D24UnormX8Uint &&
              depth != sf::kDepthBufferSurfaceFormat_D16Unorm);
  p.put(sf::kDepthBufferSurfaceFormat, depth);
  p.put(sf::kMultisampleRasterizationMode, s.msaa_raster_mode);
  p.flag(sf::kScissorRectangleEnable, s.scissor);
  p.put(sf::kLineEndCapAntialiasingRegionWidth, s.line_end_cap_width);
  p.put(sf::kLineWidth, s.line_width);
  p.put(sf::kCullMode, static_cast<uint32_t>(s.cull));
  p.flag(sf::kAntialiasingEnable, s.antialiasing);
  p.put(sf::kPointWidth, s.point_width);
  p.put(sf::kPointWidthSource, s.point_width_from_state ? sf::kPointWidthSource_State : sf::kPointWidthSource_Vertex);
  p.put(sf::kVertexSubPixelPrecisionSelect, s.subpixel_4bit ? sf::kVertexSubPixelPrecisionSelect_4Bit : sf::kVertexSubPixelPrecisionSelect_8Bit);
  p.flag(sf::kAaLineDistanceMode, s.aa_line_distance_true);
  pack_provoking(p, sf::kTriangleFanProvokingVertexSelect, sf::kLineStripListProvokingVertexSelect,
                 sf::kTriangleStripListProvokingVertexSelect, s.provoking);
  p.flag(sf::kLastPixelEnable, s.last_pixel);
  p.put(sf::kGlobalDepthOffsetConstant, s.depth_offset_constant);
  p.put(sf::kGlobalDepthOffsetScale, s.depth_offset_scale);
  p.put(sf::kGlobalDepthOffsetClamp, s.depth_offset_clamp);
  p.haswell_flag(hsw, sh::kRtIndependentRasterizationEnable, s.rt_independent_rasterization);
  p.haswell_flag(hsw, sh::kLineStippleEnable, s.line_stipple);
  return p.finish();
}

MemStatus encode_sbe(const SbeState& s, uint32_t (&out)[kSbeDwords]) {
  namespace sbe = L::gfx3dstate_sbe;
  namespace attr = L::sf_output_attribute_detail;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(sbe::kHeader, sbe::kDwords, sbe::kBias);
  p.reject_if(s.attributes > kMaxSbeAttributes);
  p.put(sbe::kNumberOfSfOutputAttributes, s.attributes);
  p.put(sbe::kVertexUrbEntryReadOffset, s.urb.offset);
  p.put(sbe::kVertexUrbEntryReadLength, s.urb.length);
  p.flag(sbe::kAttributeSwizzleEnable, s.swizzle_enable);
  p.put(sbe::kAttributeSwizzleControlMode, s.swizzle_high ? sbe::kAttributeSwizzleControlMode_Swiz1631 : sbe::kAttributeSwizzleControlMode_Swiz015);
  p.put(sbe::kPointSpriteTextureCoordinateOrigin,
        s.point_origin_lower_left ? sbe::kPointSpriteTextureCoordinateOrigin_Lowerleft : sbe::kPointSpriteTextureCoordinateOrigin_Upperleft);
  for (uint32_t i = 0; i < kSbeOverrides; ++i) {
    const SbeAttribute& a = s.overrides[i];
    // One SF_OUTPUT_ATTRIBUTE_DETAIL: packed alone, then placed in its half of the group's dword.
    uint32_t detail[attr::kDwords] = {};
    Pack d{ArrayView<uint32_t>(detail)};
    d.put(attr::kSourceAttribute, a.source);
    d.put(attr::kSwizzleSelect, a.swizzle_select);
    d.put(attr::kConstantSource, a.constant_source);
    d.flag(attr::kSwizzleControlMode, a.swizzle_control);
    p.reject_if(a.override_mask > 0xfu);
    d.flag(attr::kComponentOverrideX, (a.override_mask & 1u) != 0);
    d.flag(attr::kComponentOverrideY, (a.override_mask & 2u) != 0);
    d.flag(attr::kComponentOverrideZ, (a.override_mask & 4u) != 0);
    d.flag(attr::kComponentOverrideW, (a.override_mask & 8u) != 0);
    if (d.finish() != MemStatus::Ok) [[unlikely]] p.reject();
    const uint32_t bit = i * sbe::kGroup0.element_bits;
    const Field slot{static_cast<uint16_t>(sbe::kGroup0.first_dword + bit / 32), static_cast<uint8_t>(bit % 32), 16};
    p.put(slot, detail[0]);
  }
  p.put(sbe::kPointSpriteTextureCoordinateEnable, s.point_sprite_enables);
  p.put(sbe::kConstantInterpolationEnable, s.constant_interpolation);
  const Field wraps[kSbeOverrides] = {
      sbe::kAttribute0WrapshortestEnables,  sbe::kAttribute1WrapshortestEnables,  sbe::kAttribute2WrapshortestEnables,
      sbe::kAttribute3WrapshortestEnables,  sbe::kAttribute4WrapshortestEnables,  sbe::kAttribute5WrapshortestEnables,
      sbe::kAttribute6WrapshortestEnables,  sbe::kAttribute7WrapshortestEnables,  sbe::kAttribute8WrapshortestEnables,
      sbe::kAttribute9WrapshortestEnables,  sbe::kAttribute10WrapshortestEnables, sbe::kAttribute11WrapshortestEnables,
      sbe::kAttribute12WrapshortestEnables, sbe::kAttribute13WrapshortestEnables, sbe::kAttribute14WrapshortestEnables,
      sbe::kAttribute15WrapshortestEnables};
  for (uint32_t i = 0; i < kSbeOverrides; ++i) p.put(wraps[i], s.wrap_shortest[i]);
  return p.finish();
}

MemStatus encode_wm(const Gen7Variant& variant, const WmState& s, uint32_t (&out)[kWmDwords]) {
  namespace wm = L::gfx3dstate_wm;
  namespace wh = H::gfx3dstate_wm;
  const bool hsw = variant.hsw();
  Pack p{ArrayView<uint32_t>(out)};
  p.header(wm::kHeader, wm::kDwords, wm::kBias);
  p.flag(wm::kStatisticsEnable, s.statistics);
  p.flag(wm::kThreadDispatchEnable, s.thread_dispatch);
  p.put(wm::kMultisampleRasterizationMode, s.msaa_raster_mode);
  p.put(wm::kMultisampleDispatchMode,
        s.per_pixel_dispatch ? wm::kMultisampleDispatchMode_MsdispmodePerpixel : wm::kMultisampleDispatchMode_MsdispmodePersample);
  p.put(wm::kPointRasterizationRule,
        s.point_rule_upper_right ? wm::kPointRasterizationRule_RastruleUpperRight : wm::kPointRasterizationRule_RastruleUpperLeft);
  p.flag(wm::kLineStippleEnable, s.line_stipple);
  p.flag(wm::kPolygonStippleEnable, s.polygon_stipple);
  p.put(wm::kLineAntialiasingRegionWidth, s.line_aa_width);
  p.put(wm::kLineEndCapAntialiasingRegionWidth, s.line_end_cap_width);
  p.flag(wm::kPixelShaderUsesInputCoverageMask, s.uses_input_coverage);
  p.put(wm::kBarycentricInterpolationMode, s.barycentric_modes);
  const uint32_t zw = static_cast<uint32_t>(s.position_zw);
  p.reject_if(zw == 1 || zw > wm::kPositionZwInterpolationMode_InterpSample);
  p.put(wm::kPositionZwInterpolationMode, zw);
  p.flag(wm::kPixelShaderUsesSourceW, s.uses_source_w);
  p.flag(wm::kPixelShaderUsesSourceDepth, s.uses_source_depth);
  p.reject_if(static_cast<uint32_t>(s.early_depth) > wm::kEarlyDepthStencilControl_EdscPreps);
  p.put(wm::kEarlyDepthStencilControl, static_cast<uint32_t>(s.early_depth));
  p.put(wm::kPixelShaderComputedDepthMode, static_cast<uint32_t>(s.computed_depth));
  p.flag(wm::kPixelShaderKillsPixel, s.kills_pixel);
  p.flag(wm::kLegacyDiamondLineRasterization, s.legacy_diamond_line);
  p.reject_if(static_cast<uint32_t>(s.depth_clear) + s.depth_resolve + s.hiz_resolve > 1u);
  p.flag(wm::kDepthBufferClear, s.depth_clear);
  p.flag(wm::kDepthBufferResolveEnable, s.depth_resolve);
  p.flag(wm::kHierarchicalDepthBufferResolveEnable, s.hiz_resolve);
  p.haswell_flag(hsw, wh::kRtIndependentRasterizationEnable, s.rt_independent_rasterization);
  p.haswell_flag(hsw, wh::kPsUavOnly, s.ps_uav_only);
  return p.finish();
}

MemStatus encode_rast_multisample(const Gen7Variant& variant, ArrayView<const SamplePosition> positions, uint32_t (&out)[kRastMultisampleDwords]) {
  namespace rm = H::gfx3dstate_rast_multisample;
  Pack p{ArrayView<uint32_t>(out)};
  if (!variant.hsw()) [[unlikely]] {
    p.haswell_flag(false, rm::kNumberOfRasterizationMultisamples, true);
    return p.finish();
  }
  p.header(rm::kHeader, rm::kDwords, rm::kBias);
  const uint64_t n = positions.size();
  // NUMRASTSAMPLES_1, _2, _4, _8, _16: log2 of the count.
  p.reject_if(n == 0 || n > kRastSamples || (n & (n - 1)) != 0);
  p.put(rm::kNumberOfRasterizationMultisamples, n == 0 ? 0u : static_cast<uint32_t>(__builtin_ctzll(n)));
  for (uint32_t i = 0; i < n && i < kRastSamples; ++i) {
    // Sample i: y in bits 8(i%4) + 3:8(i%4), x in the next four, of DW 2 + i/4 (the static_asserts above pin the layout).
    const uint16_t dword = static_cast<uint16_t>(rm::kSample0YOffset.dword + i / 4);
    const uint8_t shift = static_cast<uint8_t>(8 * (i % 4));
    p.put(Field{dword, shift, 4}, positions[i].y16);
    p.put(Field{dword, static_cast<uint8_t>(shift + 4), 4}, positions[i].x16);
  }
  return p.finish();
}

// --- Pointer and constant commands --------------------------------------------------------------------------------------------------

namespace {

struct PointerCommand {
  uint32_t header;
  Field pointer;
};
PointerCommand binding_table_command(Stage stage) {
  switch (stage) {
    case Stage::Vs: return {L::gfx3dstate_binding_table_pointers_vs::kHeader, L::gfx3dstate_binding_table_pointers_vs::kPointerToVsBindingTable};
    case Stage::Hs: return {L::gfx3dstate_binding_table_pointers_hs::kHeader, L::gfx3dstate_binding_table_pointers_hs::kPointerToHsBindingTable};
    case Stage::Ds: return {L::gfx3dstate_binding_table_pointers_ds::kHeader, L::gfx3dstate_binding_table_pointers_ds::kPointerToDsBindingTable};
    case Stage::Gs: return {L::gfx3dstate_binding_table_pointers_gs::kHeader, L::gfx3dstate_binding_table_pointers_gs::kPointerToGsBindingTable};
    case Stage::Ps: return {L::gfx3dstate_binding_table_pointers_ps::kHeader, L::gfx3dstate_binding_table_pointers_ps::kPointerToPsBindingTable};
  }
  return {0, kNoField};
}
PointerCommand sampler_command(Stage stage) {
  switch (stage) {
    case Stage::Vs: return {L::gfx3dstate_sampler_state_pointers_vs::kHeader, L::gfx3dstate_sampler_state_pointers_vs::kPointerToVsSamplerState};
    case Stage::Hs: return {L::gfx3dstate_sampler_state_pointers_hs::kHeader, L::gfx3dstate_sampler_state_pointers_hs::kPointerToHsSamplerState};
    case Stage::Ds: return {L::gfx3dstate_sampler_state_pointers_ds::kHeader, L::gfx3dstate_sampler_state_pointers_ds::kPointerToDsSamplerState};
    case Stage::Gs: return {L::gfx3dstate_sampler_state_pointers_gs::kHeader, L::gfx3dstate_sampler_state_pointers_gs::kPointerToGsSamplerState};
    case Stage::Ps: return {L::gfx3dstate_sampler_state_pointers_ps::kHeader, L::gfx3dstate_sampler_state_pointers_ps::kPointerToPsSamplerState};
  }
  return {0, kNoField};
}
uint32_t constant_header(Stage stage) {
  switch (stage) {
    case Stage::Vs: return L::gfx3dstate_constant_vs::kHeader;
    case Stage::Hs: return L::gfx3dstate_constant_hs::kHeader;
    case Stage::Ds: return L::gfx3dstate_constant_ds::kHeader;
    case Stage::Gs: return L::gfx3dstate_constant_gs::kHeader;
    case Stage::Ps: return L::gfx3dstate_constant_ps::kHeader;
  }
  return 0;
}

MemStatus pointer(const PointerCommand& cmd, uint32_t offset, Field must_be_one, uint32_t (&out)[kPointerDwords]) {
  Pack p{ArrayView<uint32_t>(out)};
  if (!has(cmd.pointer)) [[unlikely]] {
    p.reject();
    return p.finish();
  }
  p.header(cmd.header, kPointerDwords, 2);
  p.aligned(cmd.pointer, offset);
  if (has(must_be_one)) p.flag(must_be_one, true);
  return p.finish();
}

}  // namespace

MemStatus encode_binding_table_pointer(Stage stage, uint32_t offset, uint32_t (&out)[kPointerDwords]) {
  return pointer(binding_table_command(stage), offset, kNoField, out);
}

MemStatus encode_sampler_state_pointer(Stage stage, uint32_t offset, uint32_t (&out)[kPointerDwords]) {
  return pointer(sampler_command(stage), offset, kNoField, out);
}

MemStatus encode_state_pointer(StatePointer which, uint32_t offset, uint32_t (&out)[kPointerDwords]) {
  switch (which) {
    case StatePointer::SfClipViewport:
      return pointer({L::gfx3dstate_viewport_state_pointers_sf_clip::kHeader, L::gfx3dstate_viewport_state_pointers_sf_clip::kSfClipViewportPointer},
                     offset, kNoField, out);
    case StatePointer::CcViewport:
      return pointer({L::gfx3dstate_viewport_state_pointers_cc::kHeader, L::gfx3dstate_viewport_state_pointers_cc::kCcViewportPointer}, offset,
                     kNoField, out);
    case StatePointer::Scissor:
      return pointer({L::gfx3dstate_scissor_state_pointers::kHeader, L::gfx3dstate_scissor_state_pointers::kScissorRectPointer}, offset, kNoField, out);
    case StatePointer::Blend:
      return pointer({L::gfx3dstate_blend_state_pointers::kHeader, L::gfx3dstate_blend_state_pointers::kBlendStatePointer}, offset,
                     L::gfx3dstate_blend_state_pointers::kMustBeOne, out);
    case StatePointer::DepthStencil:
      return pointer({L::gfx3dstate_depth_stencil_state_pointers::kHeader, L::gfx3dstate_depth_stencil_state_pointers::kPointerToDepthStencilState},
                     offset, L::gfx3dstate_depth_stencil_state_pointers::kMustBeOne, out);
    case StatePointer::ColorCalc:
      return pointer({L::gfx3dstate_cc_state_pointers::kHeader, L::gfx3dstate_cc_state_pointers::kColorCalcStatePointer}, offset,
                     L::gfx3dstate_cc_state_pointers::kMustBeOne, out);
  }
  return pointer({0, kNoField}, offset, kNoField, out);
}

MemStatus encode_constant_command(const Gen7Variant& variant, Stage stage, ArrayView<const ConstantRange> ranges, uint8_t mocs,
                                  uint32_t (&out)[kConstantDwords]) {
  for (uint32_t& d : out) d = 0;
  uint32_t body[6] = {};
  const MemStatus status = encode_constants(variant, ranges, mocs, body);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  out[0] = constant_header(stage) | (kConstantDwords - L::gfx3dstate_constant_vs::kBias);
  for (uint32_t i = 0; i < 6; ++i) out[1 + i] = body[i];
  return MemStatus::Ok;
}

// --- Dynamic state structures -----------------------------------------------------------------------------------------------------

void encode_sf_clip_viewport(const SfClipViewport& v, uint32_t (&out)[kSfClipViewportDwords]) {
  namespace vp = L::sf_clip_viewport;
  Pack p{ArrayView<uint32_t>(out)};
  p.put(vp::kViewportMatrixElementM00, v.m00);
  p.put(vp::kViewportMatrixElementM11, v.m11);
  p.put(vp::kViewportMatrixElementM22, v.m22);
  p.put(vp::kViewportMatrixElementM30, v.m30);
  p.put(vp::kViewportMatrixElementM31, v.m31);
  p.put(vp::kViewportMatrixElementM32, v.m32);
  p.put(vp::kXMinClipGuardband, v.guardband_x_min);
  p.put(vp::kXMaxClipGuardband, v.guardband_x_max);
  p.put(vp::kYMinClipGuardband, v.guardband_y_min);
  p.put(vp::kYMaxClipGuardband, v.guardband_y_max);
  (void)p.finish();   // 32-bit fields: nothing can fail
}

void encode_cc_viewport(uint32_t min_depth, uint32_t max_depth, uint32_t (&out)[kCcViewportDwords]) {
  namespace cc = L::cc_viewport;
  Pack p{ArrayView<uint32_t>(out)};
  p.put(cc::kMinimumDepth, min_depth);
  p.put(cc::kMaximumDepth, max_depth);
  (void)p.finish();
}

MemStatus encode_scissor(uint32_t x_min, uint32_t y_min, uint32_t x_max, uint32_t y_max, uint32_t (&out)[kScissorDwords]) {
  namespace sc = L::scissor_rect;
  Pack p{ArrayView<uint32_t>(out)};
  p.put(sc::kScissorRectangleXMin, x_min);
  p.put(sc::kScissorRectangleYMin, y_min);
  p.put(sc::kScissorRectangleXMax, x_max);
  p.put(sc::kScissorRectangleYMax, y_max);
  return p.finish();
}

MemStatus encode_blend_entry(const BlendEntry& e, uint32_t (&out)[kBlendEntryDwords]) {
  namespace b = L::blend_state_entry;
  Pack p{ArrayView<uint32_t>(out)};
  p.flag(b::kColorBufferBlendEnable, e.blend);
  p.flag(b::kIndependentAlphaBlendEnable, e.independent_alpha);
  p.put(b::kSourceBlendFactor, e.src_color);
  p.put(b::kDestinationBlendFactor, e.dst_color);
  p.put(b::kColorBlendFunction, e.color_function);
  p.put(b::kSourceAlphaBlendFactor, e.src_alpha);
  p.put(b::kDestinationAlphaBlendFactor, e.dst_alpha);
  p.put(b::kAlphaBlendFunction, e.alpha_function);
  p.flag(b::kPreBlendColorClampEnable, e.pre_blend_clamp);
  p.flag(b::kPostBlendColorClampEnable, e.post_blend_clamp);
  p.reject_if(e.clamp_range > 2);
  p.put(b::kColorClampRange, e.clamp_range);
  p.flag(b::kColorDitherEnable, e.dither);
  p.put(b::kXDitherOffset, e.dither_x);
  p.put(b::kYDitherOffset, e.dither_y);
  p.flag(b::kAlphaTestEnable, e.alpha_test);
  p.put(b::kAlphaTestFunction, e.alpha_test_function);
  p.flag(b::kLogicOpEnable, e.logic_op);
  p.put(b::kLogicOpFunction, e.logic_op_function);
  p.reject_if(e.write_disable > 0xfu);
  p.flag(b::kWriteDisableRed, (e.write_disable & 1u) != 0);
  p.flag(b::kWriteDisableGreen, (e.write_disable & 2u) != 0);
  p.flag(b::kWriteDisableBlue, (e.write_disable & 4u) != 0);
  p.flag(b::kWriteDisableAlpha, (e.write_disable & 8u) != 0);
  p.flag(b::kAlphatocoverageEnable, e.alpha_to_coverage);
  p.flag(b::kAlphatocoverageDitherEnable, e.alpha_to_coverage_dither);
  p.flag(b::kAlphatooneEnable, e.alpha_to_one);
  // Blend factors are the values of 3D_Color_Buffer_Blend_Factor (1 to 26, with gaps at 11 to 16 and 22).
  const auto factor_ok = [](uint32_t f) { return (f >= 1 && f <= 10) | (f >= 17 && f <= 26 && f != 22); };
  p.reject_if(!factor_ok(e.src_color) || !factor_ok(e.dst_color) || !factor_ok(e.src_alpha) || !factor_ok(e.dst_alpha));
  p.reject_if(e.color_function > 4 || e.alpha_function > 4);
  return p.finish();
}

MemStatus encode_depth_stencil(const DepthStencil& s, uint32_t (&out)[kDepthStencilDwords]) {
  namespace ds = L::depth_stencil_state;
  Pack p{ArrayView<uint32_t>(out)};
  p.flag(ds::kDepthTestEnable, s.depth_test);
  p.put(ds::kDepthTestFunction, s.depth_function);
  p.flag(ds::kDepthBufferWriteEnable, s.depth_write);
  p.flag(ds::kStencilTestEnable, s.stencil_test);
  p.flag(ds::kStencilBufferWriteEnable, s.stencil_write);
  p.flag(ds::kDoubleSidedStencilEnable, s.double_sided);
  p.put(ds::kStencilTestFunction, s.front.function);
  p.put(ds::kStencilFailOp, s.front.fail);
  p.put(ds::kStencilPassDepthFailOp, s.front.depth_fail);
  p.put(ds::kStencilPassDepthPassOp, s.front.pass);
  p.put(ds::kStencilTestMask, s.front.test_mask);
  p.put(ds::kStencilWriteMask, s.front.write_mask);
  p.put(ds::kBackfaceStencilTestFunction, s.back.function);
  p.put(ds::kBackfaceStencilFailOp, s.back.fail);
  p.put(ds::kBackfaceStencilPassDepthFailOp, s.back.depth_fail);
  p.put(ds::kBackfaceStencilPassDepthPassOp, s.back.pass);
  p.put(ds::kBackfaceStencilTestMask, s.back.test_mask);
  p.put(ds::kBackfaceStencilWriteMask, s.back.write_mask);
  return p.finish();
}

MemStatus encode_color_calc(const ColorCalc& s, uint32_t (&out)[kColorCalcDwords]) {
  namespace cc = L::color_calc_state;
  Pack p{ArrayView<uint32_t>(out)};
  p.put(cc::kStencilReferenceValue, s.stencil_reference);
  p.put(cc::kBackfaceStencilReferenceValue, s.back_stencil_reference);
  p.flag(cc::kAlphaTestFormat, s.alpha_reference_float);
  p.flag(cc::kRoundDisableFunctionDisable, s.round_disable);
  // UNORM8 references are 0..255 in the low byte; the float form takes the whole dword.
  p.reject_if(!s.alpha_reference_float && s.alpha_reference > 0xffu);
  p.put(s.alpha_reference_float ? cc::kAlphaReferenceValueAsFloat32 : cc::kAlphaReferenceValueAsUnorm8, s.alpha_reference);
  p.put(cc::kBlendConstantColorRed, s.blend_constant[0]);
  p.put(cc::kBlendConstantColorGreen, s.blend_constant[1]);
  p.put(cc::kBlendConstantColorBlue, s.blend_constant[2]);
  p.put(cc::kBlendConstantColorAlpha, s.blend_constant[3]);
  return p.finish();
}

// --- Small commands ---------------------------------------------------------------------------------------------------------------

MemStatus encode_line_stipple(const LineStipple& s, uint32_t (&out)[kLineStippleDwords]) {
  namespace ls = L::gfx3dstate_line_stipple;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(ls::kHeader, ls::kDwords, ls::kBias);
  p.put(ls::kLineStipplePattern, s.pattern);
  p.flag(ls::kModifyEnableCurrentRepeatCounterCurrentStippleIndex, s.modify_current);
  p.put(ls::kCurrentStippleIndex, s.current_index);
  p.put(ls::kCurrentRepeatCounter, s.current_repeat);
  p.reject_if(s.repeat == 0);
  p.put(ls::kLineStippleRepeatCount, s.repeat);
  // u1.16: 1/repeat rounded to nearest (repeat 1 gives 1.0 = 0x10000, which fits the 17-bit field).
  const uint32_t inverse = s.repeat == 0 ? 0u : (65536u + s.repeat / 2u) / s.repeat;
  p.put(ls::kLineStippleInverseRepeatCount, inverse);
  return p.finish();
}

void encode_poly_stipple_pattern(const uint32_t (&rows)[kPolyStippleRows], uint32_t (&out)[kPolyStipplePatternDwords]) {
  namespace ps = L::gfx3dstate_poly_stipple_pattern;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(ps::kHeader, ps::kDwords, ps::kBias);
  for (uint32_t i = 0; i < kPolyStippleRows; ++i) p.put(Field{static_cast<uint16_t>(ps::kGroup0.first_dword + i), 0, 32}, rows[i]);
  (void)p.finish();
}

MemStatus encode_chroma_key(uint32_t table_index, uint32_t low, uint32_t high, uint32_t (&out)[kChromaKeyDwords]) {
  namespace ck = L::gfx3dstate_chroma_key;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(ck::kHeader, ck::kDwords, ck::kBias);
  p.put(ck::kChromakeyTableIndex, table_index);
  p.put(ck::kChromakeyLowValue, low);
  p.put(ck::kChromakeyHighValue, high);
  return p.finish();
}

MemStatus encode_monofilter_size(uint32_t width, uint32_t height, uint32_t (&out)[kMonofilterDwords]) {
  namespace mf = L::gfx3dstate_monofilter_size;
  Pack p{ArrayView<uint32_t>(out)};
  p.header(mf::kHeader, mf::kDwords, mf::kBias);
  p.put(mf::kMonochromeFilterWidth, width);
  p.put(mf::kMonochromeFilterHeight, height);
  return p.finish();
}

uint32_t encode_vf_statistics(bool enable) {
  namespace vf = L::gfx3dstate_vf_statistics;
  return vf::kHeader | vf::kStatisticsEnable.place(enable ? 1u : 0u);
}

// --- Re-emission after a state change -----------------------------------------------------------------------------------------------

MemStatus emit_pipeline_pointers(intel_mem::IntelMemCommandWriter& writer, IntelGen7StateEmitter& emitter, const PipelinePointers& set, bool all) {
  constexpr uint32_t kStageMask = (1u << kStages) - 1u, kStateMask = (1u << kStatePointers) - 1u;
  if ((set.binding_table_stages | set.sampler_stages | set.constant_stages) > kStageMask || set.state_mask > kStateMask) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t dirty = emitter.dirty();
  const bool tables = all || (dirty & dirty::kBindingTables) != 0;
  const bool dynamic = all || (dirty & dirty::kDynamicPointers) != 0;
  const bool constants = all || (dirty & dirty::kConstants) != 0;
  // Everything is encoded first, so that a value that does not encode leaves nothing behind.
  uint32_t buffer[kPipelinePointersMaxDwords] = {};
  uint32_t used = 0;
  const auto append = [&](ArrayView<const uint32_t> words) {
    for (uint32_t w : words) buffer[used++] = w;
  };
  for (uint32_t i = 0; i < kStages; ++i) {
    const Stage stage = static_cast<Stage>(i);
    if (tables && (set.binding_table_stages >> i) & 1u) {
      uint32_t cmd[kPointerDwords];
      const MemStatus st = encode_binding_table_pointer(stage, set.binding_table[i], cmd);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      append(ArrayView<const uint32_t>(cmd));
    }
    if (dynamic && (set.sampler_stages >> i) & 1u) {
      uint32_t cmd[kPointerDwords];
      const MemStatus st = encode_sampler_state_pointer(stage, set.sampler_state[i], cmd);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      append(ArrayView<const uint32_t>(cmd));
    }
  }
  if (dynamic) {
    for (uint32_t i = 0; i < kStatePointers; ++i) {
      if (((set.state_mask >> i) & 1u) == 0) continue;
      uint32_t cmd[kPointerDwords];
      const MemStatus st = encode_state_pointer(static_cast<StatePointer>(i), set.state[i], cmd);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      append(ArrayView<const uint32_t>(cmd));
    }
  }
  if (constants) {
    for (uint32_t i = 0; i < kStages; ++i) {
      if (((set.constant_stages >> i) & 1u) == 0) continue;
      if (set.constant_count[i] > kConstantSlots) [[unlikely]] return MemStatus::BadArgument;
      uint32_t cmd[kConstantDwords];
      const MemStatus st = encode_constant_command(emitter.variant(), static_cast<Stage>(i),
                                                   ArrayView<const ConstantRange>(set.constants[i], set.constant_count[i]), set.constant_mocs, cmd);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      append(ArrayView<const uint32_t>(cmd));
    }
  }
  if (!writer.room(used)) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(buffer, used))) [[unlikely]] return MemStatus::NoSpace;
  emitter.clean((tables ? dirty::kBindingTables : 0u) | (dynamic ? dirty::kDynamicPointers : 0u) | (constants ? dirty::kConstants : 0u));
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
