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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Linkage.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
namespace ir3 = adreno_ir3;
namespace interp = enums::a5xx_varying_interp_mode;

const char* program_error_name(ProgramError error) {
  switch (error) {
    case ProgramError::None: return "none";
    case ProgramError::BadArgument: return "bad argument";
    case ProgramError::TooLarge: return "too large";
    case ProgramError::Compile: return "shader compiler";
    case ProgramError::Stream: return "command stream";
  }
  return "?";
}

namespace {

ProgramError finish(const StreamWriter& out) { return out.ok() ? ProgramError::None : ProgramError::Stream; }

// The registers of one stage. HS, DS and GS are only ever written disabled.
struct StageRegisters {
  uint32_t hlsq_config, hlsq_cntl, hlsq_constlen, hlsq_instrlen, sp_config, ctrl_reg0, obj_start, pvt_param, pvt_addr, pvt_size;
  ir3::Stage stage;
};
constexpr StageRegisters kVs{reg::kHlsqVsConfig, reg::kHlsqVsCntl, reg::kHlsqVsConstlen, reg::kHlsqVsInstrlen, reg::kSpVsConfig,
                             reg::kSpVsCtrlReg0, reg::kSpVsObjStart, reg::kSpVsPvtMemParam, reg::kSpVsPvtMemAddr, reg::kSpVsPvtMemSize,
                             ir3::Stage::Vertex};
constexpr StageRegisters kFs{reg::kHlsqFsConfig, reg::kHlsqFsCntl, reg::kHlsqFsConstlen, reg::kHlsqFsInstrlen, reg::kSpFsConfig,
                             reg::kSpFsCtrlReg0, reg::kSpFsObjStart, reg::kSpFsPvtMemParam, reg::kSpFsPvtMemAddr, reg::kSpFsPvtMemSize,
                             ir3::Stage::Fragment};
constexpr StageRegisters kCs{reg::kHlsqCsConfig, reg::kHlsqCsCntl, reg::kHlsqCsConstlen, reg::kHlsqCsInstrlen, reg::kSpCsConfig,
                             reg::kSpCsCtrlReg0, reg::kSpCsObjStart, reg::kSpCsPvtMemParam, reg::kSpCsPvtMemAddr, reg::kSpCsPvtMemSize,
                             ir3::Stage::Compute};
constexpr StageRegisters kDisabled[] = {
    {reg::kHlsqHsConfig, reg::kHlsqHsCntl, reg::kHlsqHsConstlen, reg::kHlsqHsInstrlen, reg::kSpHsConfig, reg::kSpHsCtrlReg0, reg::kSpHsObjStart,
     reg::kSpHsPvtMemParam, reg::kSpHsPvtMemAddr, reg::kSpHsPvtMemSize, ir3::Stage::Hull},
    {reg::kHlsqDsConfig, reg::kHlsqDsCntl, reg::kHlsqDsConstlen, reg::kHlsqDsInstrlen, reg::kSpDsConfig, reg::kSpDsCtrlReg0, reg::kSpDsObjStart,
     reg::kSpDsPvtMemParam, reg::kSpDsPvtMemAddr, reg::kSpDsPvtMemSize, ir3::Stage::Domain},
    {reg::kHlsqGsConfig, reg::kHlsqGsCntl, reg::kHlsqGsConstlen, reg::kHlsqGsInstrlen, reg::kSpGsConfig, reg::kSpGsCtrlReg0, reg::kSpGsObjStart,
     reg::kSpGsPvtMemParam, reg::kSpGsPvtMemAddr, reg::kSpGsPvtMemSize, ir3::Stage::Geometry},
};

// A GPR component (r0.x-r47.w) or "not used".
constexpr bool regid_or_unused(uint8_t id) { return id < ir3::kRegSharedFirst || id == kNoRegister; }
// A GPR component with `count` components after it inside the general registers.
constexpr bool gpr_span(uint8_t id, uint32_t count) { return uint32_t{id} + count <= ir3::kRegSharedFirst; }

// The facts of one present stage that the registers can hold; `max_const` is the stage's constant limit.
ProgramError check_stage(const StageState& s, uint32_t max_const) {
  if (!s.present || s.address == 0 || (s.address & 31) != 0 || s.instrlen == 0) [[unlikely]] return ProgramError::BadArgument;
  if (s.instrlen > kLoadStateMaxUnits) [[unlikely]] return ProgramError::TooLarge;
  if (s.full_footprint > 63 || s.half_footprint > 63 || s.branch_stack > 255) [[unlikely]] return ProgramError::BadArgument;
  if ((s.constlen & 3) != 0) [[unlikely]] return ProgramError::BadArgument;
  if (s.constlen > max_const) [[unlikely]] return ProgramError::TooLarge;
  if (s.private_bytes_per_fiber != 0 && (s.private_address == 0 || (s.private_address & 31) != 0)) [[unlikely]] return ProgramError::BadArgument;
  if (!s.inline_code.empty() && s.inline_code.size() != uint64_t{s.instrlen} * 16 * 2) [[unlikely]] return ProgramError::BadArgument;
  return ProgramError::None;
}

// Private memory register values (section 11: MEMSIZEPERITEM per fiber, HWSTACKOFFSET the per-SP size, TOTALPVTMEMSIZE per SP; sized
// for the chip's fibers per SP by the ir3 rules).
struct PrivateRegisters {
  uint32_t param = 0, size = 0;
};
Optional<PrivateRegisters> private_registers(const ir3::ChipInfo& chip, const StageState& s) {
  PrivateRegisters r;
  if (s.private_bytes_per_fiber == 0) return r;
  const Optional<ir3::PrivateMemory> pm = ir3::private_memory(chip, s.private_bytes_per_fiber, false);
  if (!pm.has_value()) [[unlikely]] return {};
  if (pm->stack_offset > 0xFFFF) [[unlikely]] return {};
  r.param = reg::kSpVsPvtMemParam_Memsizeperitem.place(pm->mem_size_per_item) | reg::kSpVsPvtMemParam_Hwstackoffset.place(pm->stack_offset);
  r.size = reg::kSpVsPvtMemSize_Totalpvtmemsize.place(pm->total_pvt_mem_size);
  return r;
}

void write_stage(StreamWriter& out, const StageRegisters& r, const StageState& s, bool preloaded, uint32_t instr_offset, uint32_t const_offset_vec4,
                 uint32_t ctrl, const PrivateRegisters& pvt) {
  const uint32_t config = reg::kHlsqVsConfig_Shaderobjoffset.place(preloaded ? instr_offset : 0) |
                          reg::kHlsqVsConfig_Constobjectoffset.place(const_offset_vec4 / 4) | reg::kHlsqVsConfig_Enabled.place(1);
  const uint32_t instrlen = preloaded ? s.instrlen : 0;
  out.write_register(r.hlsq_config, config);
  out.write_register(r.hlsq_cntl, reg::kHlsqVsCntl_Instrlen.place(instrlen) | reg::kHlsqVsCntl_SsboEnable.place(s.ssbo ? 1 : 0));
  out.write_register(r.hlsq_constlen, s.constlen / 4);
  out.write_register(r.hlsq_instrlen, instrlen);
  out.write_register(r.sp_config, config);
  out.write_register(r.ctrl_reg0, ctrl);
  out.write_register64(r.obj_start, s.address);
  out.write_register(r.pvt_param, pvt.param);
  out.write_register64(r.pvt_addr, s.private_bytes_per_fiber != 0 ? s.private_address : 0);
  out.write_register(r.pvt_size, pvt.size);
}

void write_disabled(StreamWriter& out, const StageRegisters& r) {
  out.write_register(r.hlsq_config, 0);
  out.write_register(r.hlsq_cntl, 0);
  out.write_register(r.hlsq_constlen, 0);
  out.write_register(r.hlsq_instrlen, 0);
  out.write_register(r.sp_config, 0);
  out.write_register(r.ctrl_reg0, 0);
}

// The ir3 load-state sink over the stream: ir3 builds the CP_LOAD_STATE4 body, this unit frames it.
class WriterSink final : public ir3::AdrenoIr3StateSink {
 public:
  explicit WriterSink(StreamWriter& out) : out_(out) {}
  bool write_register(uint32_t offset, uint32_t value, uint32_t mask) override {
    if (mask != 0xFFFFFFFFu) [[unlikely]] return false;   // nothing of A5xx is merged field by field
    out_.write_register(offset, value);
    return out_.ok();
  }
  bool load_state(uint8_t opcode, ArrayView<const uint32_t> payload) override {
    out_.packet(opcode, payload);
    return out_.ok();
  }

 private:
  StreamWriter& out_;
};

ProgramError preload(const ir3::ChipInfo& chip, StreamWriter& out, ir3::Stage stage, uint32_t block, const StageState& s) {
  if (!s.inline_code.empty()) {
    const DescriptorError d = emit_load_state4(out, block, penum::a4xx_state_type::kSt4Shader, 0, s.instrlen, s.inline_code);
    return d == DescriptorError::None ? ProgramError::None : d == DescriptorError::Stream ? ProgramError::Stream : ProgramError::BadArgument;
  }
  WriterSink sink(out);
  const ir3::ProgramStatus status = ir3::write_legacy_shader_load(chip, stage, s.address, s.instrlen, sink);
  if (status == ir3::ProgramStatus::SinkRefused) [[unlikely]] return ProgramError::Stream;
  if (status != ir3::ProgramStatus::Ok) [[unlikely]] return ProgramError::BadArgument;
  return ProgramError::None;
}

bool is_pure_integer_name(StringView name) { return name.ends_with(StringView("_UINT")) || name.ends_with(StringView("_SINT")); }

bool find_output(ArrayView<const VertexOutput> vs, OutputKind kind, gcn::TgsiSemantic semantic, uint8_t index, uint32_t* found) {
  for (uint32_t o = 0; o < vs.size(); ++o) {
    const VertexOutput& v = vs[o];
    const bool match = v.kind == kind && (kind != OutputKind::Varying || (v.semantic == semantic && v.index == index)) &&
                       (kind != OutputKind::ClipDistance || v.index == index);
    if (match && v.mask != 0) {
      *found = o;
      return true;
    }
  }
  return false;
}

// Adds a map entry; false when the map is full or the register span leaves the GPRs.
bool add_entry(Linkage& l, uint8_t regid, uint8_t mask, uint32_t location) {
  const uint32_t top = 32 - static_cast<uint32_t>(__builtin_clz(uint32_t{mask} | 1));   // components up to the highest one sent
  if (l.entry_count >= kMaxOutputEntries - 1 || location + top > kMaxVaryingLocations) [[unlikely]] return false;
  if (!gpr_span(regid, top)) [[unlikely]] return false;
  l.entries[l.entry_count++] = {regid, mask, static_cast<uint8_t>(location)};
  return true;
}

uint32_t highest_mask_bit(uint8_t mask) { return mask == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(uint32_t{mask})); }

}  // namespace

// --- Compiling ---

Optional<ir3::ChipInfo> ir3_chip(uint32_t chip_id) {
  const Optional<ir3::ChipInfo> info = ir3::identify_chip(chip_id);
  if (!info.has_value() || info->generation != ir3::Generation::A5xx) [[unlikely]] return {};
  return info;
}

ProgramError compile_shader(allocators::IAllocator& allocator, const ir3::ChipInfo& chip, const gpu::ShaderSource& source,
                            const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  if (chip.generation != ir3::Generation::A5xx) [[unlikely]] return ProgramError::BadArgument;
  const ir3::AdrenoIr3ShaderBackend backend(allocator, chip);
  if (!backend.supports(source.stage)) [[unlikely]] {
    out.message = "stage not supported by the ir3 backend";
    return ProgramError::Compile;
  }
  return backend.compile(source, options, out) == gpu::ShaderError::None ? ProgramError::None : ProgramError::Compile;
}

ProgramError stage_from_binary(const ir3::ChipInfo& chip, const gpu::ShaderBinary& binary, uint64_t address, StageState* out) {
  const gpu::ShaderMetadata& md = binary.metadata;
  if (md.target[ir3::kTargetGeneration] != chip.gen() || chip.generation != ir3::Generation::A5xx) [[unlikely]] return ProgramError::BadArgument;
  if ((md.target[ir3::kTargetFlags] & ir3::kTargetFlagMergedRegs) != 0) [[unlikely]] return ProgramError::BadArgument;
  if (address == 0 || (address & 31) != 0 || md.target[ir3::kTargetInstrlen] == 0) [[unlikely]] return ProgramError::BadArgument;
  if (binary.code.size() < uint64_t{md.target[ir3::kTargetInstrlen]} * 16 * 8) [[unlikely]] return ProgramError::BadArgument;
  StageState s;
  s.present = true;
  s.address = address;
  s.instrlen = md.target[ir3::kTargetInstrlen];
  s.full_footprint = md.target[ir3::kTargetFullFootprint];
  s.half_footprint = md.target[ir3::kTargetHalfFootprint];
  s.branch_stack = ir3::branch_stack_field(chip, md.target[ir3::kTargetBranchStack]);
  s.constlen = md.target[ir3::kTargetConstlen];
  s.pixlod = md.stage == gpu::ShaderBackendStage::Fragment && md.samplers_used != 0;
  *out = s;
  return ProgramError::None;
}

// --- Placement ---

InstructionPlacement place_instructions(uint32_t vs_units, uint32_t fs_units) {
  InstructionPlacement p;
  const bool fs_fits = fs_units <= kInstructionUnits;
  const bool both = vs_units <= kInstructionUnits && fs_units <= kInstructionUnits - vs_units;
  p.fs_preloaded = both | fs_fits;
  p.vs_preloaded = both | (!fs_fits & (vs_units <= kInstructionUnits));
  p.vs_offset = 0;
  p.fs_offset = p.fs_preloaded ? kInstructionUnits - fs_units : 0;
  return p;
}

// --- Linkage ---

Optional<uint32_t> vertex_outputs_of(const gpu::ShaderBinary& vs, ArrayView<VertexOutput> out) {
  const gpu::ShaderMetadata& md = vs.metadata;
  if (md.stage != gpu::ShaderBackendStage::Vertex || md.output_count > gpu::ShaderMetadata::kMaxOutputs) [[unlikely]] return {};
  uint32_t n = 0;
  for (uint32_t o = 0; o < md.output_count; ++o) {
    const gpu::ShaderLink& link = md.outputs[o];
    const uint8_t mask = ir3::target_output_mask(md.target, o);
    if (link.location == gpu::ShaderLink::kNoLocation || mask == 0) continue;
    if (n >= out.size() || link.location > 0xFF) [[unlikely]] return {};
    VertexOutput v;
    v.kind = link.semantic == gcn::TgsiSemantic::Position    ? OutputKind::Position
             : link.semantic == gcn::TgsiSemantic::PointSize ? OutputKind::PointSize
                                                             : OutputKind::Varying;
    v.semantic = link.semantic;
    v.index = link.semantic_index;
    v.regid = static_cast<uint8_t>(link.location);
    v.mask = mask;
    out[n++] = v;
  }
  return n;
}

Optional<uint32_t> fragment_inputs_of(const gpu::ShaderBinary& fs, ArrayView<FragmentInput> out) {
  const gpu::ShaderMetadata& md = fs.metadata;
  if (md.stage != gpu::ShaderBackendStage::Fragment || md.input_count > gpu::ShaderMetadata::kMaxInputs) [[unlikely]] return {};
  uint32_t n = 0;
  for (uint32_t i = 0; i < md.input_count; ++i) {
    const gpu::ShaderLink& link = md.inputs[i];
    const uint8_t mask = ir3::target_input_mask(md.target, i);
    if (link.location == gpu::ShaderLink::kNoLocation || mask == 0) continue;
    if (n >= out.size() || link.location > 0xFF) [[unlikely]] return {};
    FragmentInput f;
    f.semantic = link.semantic;
    f.index = link.semantic_index;
    f.location = static_cast<uint8_t>(link.location);
    f.mask = mask;
    f.flat = link.flat;
    out[n++] = f;
  }
  return n;
}

ProgramError link_varyings(const ir3::ChipInfo& chip, ArrayView<const VertexOutput> vs, ArrayView<const FragmentInput> fs, const LinkOptions& options,
                           Linkage* result) {
  Linkage& l = *result;
  l = Linkage();
  for (const VertexOutput& v : vs) {
    if (v.mask > 0xF || !gpr_span(v.regid, highest_mask_bit(v.mask))) [[unlikely]] return ProgramError::BadArgument;
  }
  // FS inputs: the read locations, the modes, and the VS output that feeds each.
  for (const FragmentInput& f : fs) {
    if (f.mask == 0) continue;
    if (f.mask > 0xF || uint32_t{f.location} + 4 > kMaxVaryingLocations) [[unlikely]] return ProgramError::BadArgument;
    const bool flat = f.flat | (options.flat_shade_colors & (f.semantic == gcn::TgsiSemantic::Color));
    const bool sprite = f.semantic == gcn::TgsiSemantic::Generic && f.index < 32 && ((options.sprite_coord_enable >> f.index) & 1) != 0;
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t loc = uint32_t{f.location} + c;
      const bool read = ((f.mask >> c) & 1) != 0;
      l.read_mask[loc / 32] |= uint32_t{read} << (loc % 32);
      l.fs_components = read && loc + 1 > l.fs_components ? loc + 1 : l.fs_components;
      l.interp[loc] = static_cast<uint8_t>(flat ? interp::kInterpFlat : interp::kInterpSmooth);
      if (sprite) {
        // x, y take the sprite coordinate (S, T or 1 - T); z = 0, w = 1.
        l.replace[loc] = static_cast<uint8_t>(c == 0 ? 1 : c == 1 ? (options.sprite_coord_upper_left ? 2 : 3) : 0);
        l.interp[loc] = static_cast<uint8_t>(c == 2 ? interp::kInterpZero : c == 3 ? interp::kInterpOne : interp::kInterpSmooth);
      }
    }
    uint32_t o = 0;
    if (find_output(vs, OutputKind::Varying, f.semantic, f.index, &o)) {
      if (!add_entry(l, vs[o].regid, f.mask, f.location)) [[unlikely]] return ProgramError::TooLarge;
    }
  }
  l.fs_reads_varyings = l.fs_components != 0;
  // Every location the FS reads must be in the map (A3xx-A5xx hang otherwise): the unfed ones read r0.x.
  {
    ir3::VaryingOutput mapped[kMaxOutputEntries];
    for (uint32_t e = 0; e < l.entry_count; ++e) mapped[e] = {l.entries[e].regid, l.entries[e].mask, l.entries[e].location};
    ir3::VaryingOutput added[kMaxVaryingLocations];
    ir3::LegacyMapCompletion completion;
    if (!ir3::complete_legacy_output_map(chip, ArrayView<const ir3::VaryingOutput>(mapped, l.entry_count), l.read_mask, true,
                                         ArrayView<ir3::VaryingOutput>(added, kMaxVaryingLocations), &completion)) [[unlikely]]
      return ProgramError::TooLarge;
    for (uint32_t a = 0; a < completion.added; ++a) {
      if (!add_entry(l, added[a].regid, added[a].compmask, added[a].location)) [[unlikely]] return ProgramError::TooLarge;
    }
  }
  // Position, point size and clip distances after the FS inputs, one vec4 location each.
  uint32_t next = (l.fs_components + 3) & ~3u;
  uint32_t o = 0;
  if (find_output(vs, OutputKind::Position, gcn::TgsiSemantic::Position, 0, &o)) {
    if (!add_entry(l, vs[o].regid, 0xF, next)) [[unlikely]] return ProgramError::TooLarge;
    l.position_location = static_cast<uint8_t>(next);
    next += 4;
  }
  if (find_output(vs, OutputKind::PointSize, gcn::TgsiSemantic::PointSize, 0, &o)) {
    if (!add_entry(l, vs[o].regid, 0x1, next)) [[unlikely]] return ProgramError::TooLarge;
    l.point_size_location = static_cast<uint8_t>(next);
    next += 4;
  }
  const uint8_t distances = options.clip_plane_enable | options.cull_distance_mask;
  for (uint8_t half = 0; half < 2; ++half) {
    const uint8_t wanted = static_cast<uint8_t>((distances >> (4 * half)) & 0xF);
    if (wanted == 0) continue;
    if (!find_output(vs, OutputKind::ClipDistance, gcn::TgsiSemantic::None, half, &o) || (vs[o].mask & wanted) != wanted) [[unlikely]]
      return ProgramError::BadArgument;
    if (!add_entry(l, vs[o].regid, vs[o].mask, next)) [[unlikely]] return ProgramError::TooLarge;
    l.clip_location[half] = static_cast<uint8_t>(next);
    next += 4;
  }
  l.clip_mask = options.clip_plane_enable;
  l.cull_mask = options.cull_distance_mask;
  // Stream-out: an output already in the map keeps its location; the others get one after everything else.
  if (options.stream_out != nullptr) {
    const ArrayView<const StreamOutTarget> targets = options.stream_out->targets;
    if (targets.size() > sizeof(l.stream_location)) [[unlikely]] return ProgramError::TooLarge;
    for (uint32_t t = 0; t < targets.size(); ++t) {
      const StreamOutTarget& so = targets[t];
      if (so.output >= vs.size() || so.components == 0 || so.first_component + so.components > 4) [[unlikely]] return ProgramError::BadArgument;
      const VertexOutput& v = vs[so.output];
      const uint8_t need = static_cast<uint8_t>(((1u << so.components) - 1) << so.first_component);
      if ((v.mask & need) != need) [[unlikely]] return ProgramError::BadArgument;
      // A map entry that sends this register with every needed component.
      uint32_t location = kMaxVaryingLocations;
      for (uint32_t e = 0; e < l.entry_count; ++e) {
        if (l.entries[e].regid == v.regid && (l.entries[e].mask & need) == need) {
          location = l.entries[e].location;
          break;
        }
      }
      if (location == kMaxVaryingLocations) {
        if (!add_entry(l, v.regid, v.mask, next)) [[unlikely]] return ProgramError::TooLarge;
        location = next;
        next += 4;
      }
      l.stream_location[t] = static_cast<uint8_t>(location + so.first_component);
    }
    l.stream_targets = static_cast<uint32_t>(targets.size());
  }
  for (uint32_t e = 0; e < l.entry_count; ++e) {
    const uint32_t end = uint32_t{l.entries[e].location} + highest_mask_bit(l.entries[e].mask);
    l.stride = end > l.stride ? end : l.stride;
  }
  if (l.stride > 0x7F) [[unlikely]] return ProgramError::TooLarge;
  return ProgramError::None;
}

// --- Fragment state from ir3 ---

ProgramError fragment_state_of(const gpu::ShaderBinary& fs, FragmentSystemValues* values, FragmentOutputs* outputs) {
  const gpu::ShaderMetadata& md = fs.metadata;
  if (md.stage != gpu::ShaderBackendStage::Fragment || md.output_count > gpu::ShaderMetadata::kMaxOutputs) [[unlikely]] return ProgramError::BadArgument;
  FragmentSystemValues v;
  if ((md.target[ir3::kTargetFlags] & ir3::kTargetFlagUsesIj) != 0) {
    if (md.target[ir3::kTargetIjPerspPixel] > 0xFF) [[unlikely]] return ProgramError::BadArgument;
    v.ij_persp_pixel = static_cast<uint8_t>(md.target[ir3::kTargetIjPerspPixel]);
  }
  FragmentOutputs o = *outputs;   // keeps the render-target count and formats the caller set
  for (uint32_t k = 0; k < kMaxRenderTargets; ++k) {
    o.color_regid[k] = kNoRegister;
    o.color_half[k] = false;
  }
  o.depth = md.writes_depth && md.target[ir3::kTargetDepth] <= 0xFF ? static_cast<uint8_t>(md.target[ir3::kTargetDepth]) : kNoRegister;
  for (uint32_t i = 0; i < md.output_count; ++i) {
    const gpu::ShaderLink& link = md.outputs[i];
    if (link.semantic != gcn::TgsiSemantic::Color || link.location == gpu::ShaderLink::kNoLocation) continue;
    if (link.location > 0xFF || link.semantic_index >= kMaxRenderTargets) [[unlikely]] return ProgramError::BadArgument;
    o.color_regid[link.semantic_index] = static_cast<uint8_t>(link.location);
  }
  // FS_COLOR0_WRITES_ALL_CBUFS: every target the shader is said to write takes COLOR[0]'s registers.
  for (uint32_t k = 1; k < kMaxRenderTargets; ++k) {
    const bool spread = ((md.color_outputs >> k) & 1) != 0 && o.color_regid[k] == kNoRegister;
    o.color_regid[k] = spread ? o.color_regid[0] : o.color_regid[k];
  }
  *values = v;
  *outputs = o;
  return ProgramError::None;
}

// --- Graphics program ---

uint32_t ctrl_reg0(const StageState& s, bool preloaded, bool fragment, bool varyings) {
  uint32_t v = 0x2 | reg::kSpVsCtrlReg0_Branchstack.place(s.branch_stack) | reg::kSpVsCtrlReg0_Fullregfootprint.place(s.full_footprint) |
               reg::kSpVsCtrlReg0_Halfregfootprint.place(s.half_footprint) |
               reg::kSpVsCtrlReg0_Threadsize.place(s.four_quads ? enums::a3xx_threadsize::kFourQuads : enums::a3xx_threadsize::kTwoQuads) |
               reg::kSpVsCtrlReg0_Buffer.place(preloaded ? 1 : 0);
  if (fragment) {
    v |= 0x40000 | reg::kSpFsCtrlReg0_Varying.place(varyings ? 1 : 0) | reg::kSpFsCtrlReg0_Pixlodenable.place(s.pixlod ? 1 : 0);
  }
  return v;
}

namespace {

ProgramError check_fragment(const FragmentSystemValues& v, const FragmentOutputs& o) {
  const uint8_t singles[] = {v.face, v.sample_id, v.sample_mask, v.center_rhw, o.depth, o.sample_mask};
  for (const uint8_t id : singles) {
    if (!regid_or_unused(id)) [[unlikely]] return ProgramError::BadArgument;
  }
  const uint8_t pairs[] = {v.ij_persp_pixel, v.ij_linear_pixel, v.ij_persp_centroid, v.ij_linear_centroid, v.ij_persp_sample, v.ij_linear_sample,
                           v.frag_coord_xy, v.frag_coord_zw};
  for (const uint8_t id : pairs) {
    if (id != kNoRegister && !gpr_span(id, 2)) [[unlikely]] return ProgramError::BadArgument;
  }
  if (v.frag_coord_mask > 0xF || ((v.frag_coord_mask & 0x3) != 0 && v.frag_coord_xy == kNoRegister) ||
      ((v.frag_coord_mask & 0xC) != 0 && v.frag_coord_zw == kNoRegister)) [[unlikely]]
    return ProgramError::BadArgument;
  if (o.render_targets > kMaxRenderTargets) [[unlikely]] return ProgramError::BadArgument;
  for (uint32_t k = 0; k < kMaxRenderTargets; ++k) {
    if (o.color_regid[k] != kNoRegister && !gpr_span(o.color_regid[k], 4)) [[unlikely]] return ProgramError::BadArgument;
    if (o.formats[k].color_format > 0xFF || (o.formats[k].sint && o.formats[k].uint)) [[unlikely]] return ProgramError::BadArgument;
  }
  return ProgramError::None;
}

constexpr uint32_t used(uint8_t id) { return id != kNoRegister ? 1u : 0u; }

void write_fragment(StreamWriter& out, const StageState& fs, const FragmentSystemValues& v, const FragmentOutputs& o) {
  out.write_register(reg::kHlsqControl0Reg, 0x880 | reg::kHlsqControl0Reg_Fsthreadsize.place(fs.four_quads ? enums::a3xx_threadsize::kFourQuads
                                                                                                             : enums::a3xx_threadsize::kTwoQuads));
  out.write_register(reg::kHlsqControl1Reg, reg::kHlsqControl1Reg_Primallocthreshold.place(63));
  out.write_register(reg::kHlsqControl2Reg, reg::kHlsqControl2Reg_Faceregid.place(v.face) | reg::kHlsqControl2Reg_Sampleid.place(v.sample_id) |
                                                reg::kHlsqControl2Reg_Samplemask.place(v.sample_mask) |
                                                reg::kHlsqControl2Reg_Centerrhw.place(v.center_rhw));
  out.write_register(reg::kHlsqControl3Reg, reg::kHlsqControl3Reg_IjPerspPixel.place(v.ij_persp_pixel) |
                                                reg::kHlsqControl3Reg_IjLinearPixel.place(v.ij_linear_pixel) |
                                                reg::kHlsqControl3Reg_IjPerspCentroid.place(v.ij_persp_centroid) |
                                                reg::kHlsqControl3Reg_IjLinearCentroid.place(v.ij_linear_centroid));
  out.write_register(reg::kHlsqControl4Reg, reg::kHlsqControl4Reg_IjPerspSample.place(v.ij_persp_sample) |
                                                reg::kHlsqControl4Reg_IjLinearSample.place(v.ij_linear_sample) |
                                                reg::kHlsqControl4Reg_Xycoordregid.place(v.frag_coord_xy) |
                                                reg::kHlsqControl4Reg_Zwcoordregid.place(v.frag_coord_zw));
  // The barycentric enables and the coordinate mask are the same in RB_RENDER_CONTROL0 and GRAS_CNTL.
  const uint32_t ij = reg::kGrasCntl_IjPerspPixel.place(used(v.ij_persp_pixel)) | reg::kGrasCntl_IjPerspCentroid.place(used(v.ij_persp_centroid)) |
                      reg::kGrasCntl_IjPerspSample.place(used(v.ij_persp_sample)) | reg::kGrasCntl_IjLinearPixel.place(used(v.ij_linear_pixel)) |
                      reg::kGrasCntl_IjLinearCentroid.place(used(v.ij_linear_centroid)) |
                      reg::kGrasCntl_IjLinearSample.place(used(v.ij_linear_sample)) | reg::kGrasCntl_CoordMask.place(v.frag_coord_mask);
  out.write_register(reg::kRbRenderControl0, ij);
  out.write_register(reg::kRbRenderControl1, reg::kRbRenderControl1_Faceness.place(used(v.face)) | reg::kRbRenderControl1_Sampleid.place(used(v.sample_id)) |
                                                 reg::kRbRenderControl1_Samplemask.place(used(v.sample_mask)) |
                                                 reg::kRbRenderControl1_Centerrhw.place(used(v.center_rhw)));
  out.write_register(reg::kGrasCntl, ij);
  // Outputs.
  out.write_register(reg::kSpFsOutputCntl, reg::kSpFsOutputCntl_Mrt.place(o.render_targets) | reg::kSpFsOutputCntl_DepthRegid.place(o.depth) |
                                               reg::kSpFsOutputCntl_SamplemaskRegid.place(o.sample_mask) |
                                               reg::kSpFsOutputCntl_DualColorInEnable.place(o.dual_source ? 1 : 0));
  uint32_t output_regs[kMaxRenderTargets];
  uint32_t mrt_regs[kMaxRenderTargets];
  for (uint32_t k = 0; k < kMaxRenderTargets; ++k) {
    const bool bound = k < o.render_targets;
    output_regs[k] = reg::kSpFsOutputReg_Regid.place(bound ? o.color_regid[k] : kNoRegister) |
                     reg::kSpFsOutputReg_HalfPrecision.place(bound && o.color_half[k] ? 1 : 0);
    const RenderTargetFormat& f = o.formats[k];
    mrt_regs[k] = bound ? reg::kSpFsMrtReg_ColorFormat.place(f.color_format) | reg::kSpFsMrtReg_ColorSint.place(f.sint ? 1 : 0) |
                              reg::kSpFsMrtReg_ColorUint.place(f.uint ? 1 : 0) | reg::kSpFsMrtReg_ColorSrgb.place(f.srgb ? 1 : 0)
                        : 0;
  }
  out.write_registers(reg::kSpFsOutputReg, ArrayView<const uint32_t>(output_regs, kMaxRenderTargets));
  out.write_registers(reg::kSpFsMrtReg, ArrayView<const uint32_t>(mrt_regs, kMaxRenderTargets));
  out.write_register(reg::kRbFsOutputCntl, reg::kRbFsOutputCntl_Mrt.place(o.render_targets) | reg::kRbFsOutputCntl_FragWritesZ.place(used(o.depth)) |
                                               reg::kRbFsOutputCntl_FragWritesSampmask.place(used(o.sample_mask)) |
                                               reg::kRbFsOutputCntl_DualColorInEnable.place(o.dual_source ? 1 : 0));
}

void write_linkage(StreamWriter& out, const Linkage& l) {
  uint32_t out_regs[kMaxOutputEntries / 2] = {};
  uint32_t dst_regs[kMaxOutputEntries / 4] = {};
  for (uint32_t e = 0; e < l.entry_count; ++e) {
    const OutputEntry& x = l.entries[e];
    const uint32_t half = (e & 1) * 16;
    out_regs[e / 2] |= (reg::kSpVsOutReg_ARegid.place(x.regid) | reg::kSpVsOutReg_ACompmask.place(x.mask)) << half;
    dst_regs[e / 4] |= uint32_t{x.location} << ((e & 3) * 8);
  }
  const uint32_t out_count = (l.entry_count + 1) / 2, dst_count = (l.entry_count + 3) / 4;
  if (out_count != 0) out.write_registers(reg::kSpVsOutReg, ArrayView<const uint32_t>(out_regs, out_count));
  if (dst_count != 0) out.write_registers(reg::kSpVsVpcDstReg, ArrayView<const uint32_t>(dst_regs, dst_count));
  out.write_register(reg::kSpPrimitiveCntl, reg::kSpPrimitiveCntl_Vsout.place(l.entry_count));
  out.write_register(reg::kVpcCntl0, reg::kVpcCntl0_StrideInVpc.place(l.stride) | reg::kVpcCntl0_Varying.place(l.fs_reads_varyings ? 1 : 0) | 0x10000);
  out.write_register(reg::kVpcPack, reg::kVpcPack_Numnonposvar.place(l.fs_components) | reg::kVpcPack_Psizeloc.place(l.point_size_location));
  const uint32_t disable[4] = {~l.read_mask[0], ~l.read_mask[1], ~l.read_mask[2], ~l.read_mask[3]};
  out.write_registers(reg::kVpcVarDisable, ArrayView<const uint32_t>(disable, 4));
  uint32_t interp_regs[8] = {}, replace_regs[8] = {};
  for (uint32_t loc = 0; loc < kMaxVaryingLocations; ++loc) {
    interp_regs[loc / 16] |= uint32_t{l.interp[loc] & 3u} << ((loc % 16) * 2);
    replace_regs[loc / 16] |= uint32_t{l.replace[loc] & 3u} << ((loc % 16) * 2);
  }
  out.write_registers(reg::kVpcVaryingInterpMode, ArrayView<const uint32_t>(interp_regs, 8));
  out.write_registers(reg::kVpcVaryingPsReplMode, ArrayView<const uint32_t>(replace_regs, 8));
  // Clip and cull distances.
  const uint32_t distances = uint32_t{l.clip_mask} | l.cull_mask;
  out.write_register(reg::kGrasVsClCntl, reg::kGrasVsClCntl_ClipMask.place(l.clip_mask) | reg::kGrasVsClCntl_CullMask.place(l.cull_mask));
  out.write_register(reg::kVpcClipCntl, reg::kVpcClipCntl_ClipMask.place(distances) |
                                            reg::kVpcClipCntl_ClipDist03Loc.place(l.clip_location[0] != 0xff ? l.clip_location[0] : 0) |
                                            reg::kVpcClipCntl_ClipDist47Loc.place(l.clip_location[1] != 0xff ? l.clip_location[1] : 0));
  out.write_register(reg::kPcClipCntl, reg::kPcClipCntl_ClipMask.place(distances));
}

}  // namespace

ProgramError emit_graphics_program(const ir3::ChipInfo& chip, StreamWriter& out, const GraphicsProgram& p) {
  if (chip.generation != ir3::Generation::A5xx || p.linkage == nullptr) [[unlikely]] return ProgramError::BadArgument;
  ProgramError e = check_stage(p.vs, kMaxGraphicsConstVec4);
  if (e != ProgramError::None) [[unlikely]] return e;
  e = check_stage(p.fs, kMaxGraphicsConstVec4);
  if (e != ProgramError::None) [[unlikely]] return e;
  if (p.vs.constlen + p.fs.constlen > kConstantFileVec4) [[unlikely]] return ProgramError::TooLarge;
  e = check_fragment(p.fs_values, p.fs_outputs);
  if (e != ProgramError::None) [[unlikely]] return e;
  const Linkage& l = *p.linkage;
  if (l.entry_count >= kMaxOutputEntries || l.stride > 0x7F) [[unlikely]] return ProgramError::BadArgument;
  const Optional<PrivateRegisters> vs_pvt = private_registers(chip, p.vs);
  const Optional<PrivateRegisters> fs_pvt = private_registers(chip, p.fs);
  if (!vs_pvt.has_value() || !fs_pvt.has_value()) [[unlikely]] return ProgramError::TooLarge;

  const InstructionPlacement place = place_instructions(p.vs.instrlen, p.fs.instrlen);
  write_stage(out, kVs, p.vs, place.vs_preloaded, place.vs_offset, 0, ctrl_reg0(p.vs, place.vs_preloaded, false, false), *vs_pvt);
  write_stage(out, kFs, p.fs, place.fs_preloaded, place.fs_offset, p.vs.constlen,
              ctrl_reg0(p.fs, place.fs_preloaded, true, l.fs_reads_varyings), *fs_pvt);
  for (const StageRegisters& r : kDisabled) write_disabled(out, r);
  out.write_register(reg::kHlsqCsConfig, 0);
  out.write_register(reg::kSpCsConfig, 0);
  if (place.vs_preloaded) {
    e = preload(chip, out, ir3::Stage::Vertex, penum::a4xx_state_block::kSb4VsShader, p.vs);
    if (e != ProgramError::None) [[unlikely]] return e;
  }
  if (place.fs_preloaded) {
    e = preload(chip, out, ir3::Stage::Fragment, penum::a4xx_state_block::kSb4FsShader, p.fs);
    if (e != ProgramError::None) [[unlikely]] return e;
  }
  write_linkage(out, l);
  write_fragment(out, p.fs, p.fs_values, p.fs_outputs);
  out.write_register(reg::kHlsqUpdateCntl, 0x020fffff);
  out.write_register(reg::kVpcGsSivCntl, 0xffff);
  out.write_register(reg::kSpSpCntl, 0x10);
  return finish(out);
}

// --- Vertex fetch ---

Optional<VertexFormat> vertex_format(StringView name) {
  for (const FormatRow& row : kFormats) {
    if (StringView(row.name) != name) continue;
    if (row.vertex == kNoFormat) [[unlikely]] return {};
    VertexFormat f;
    f.format = row.vertex;
    f.swap = row.swap;
    f.pure_integer = is_pure_integer_name(name);
    return f;
  }
  return {};
}

ProgramError emit_vertex_fetch(StreamWriter& out, const VertexFetch& f) {
  if (f.buffers.size() > reg::kVfdFetchArrayCount || f.elements.size() > kMaxVertexElements) [[unlikely]] return ProgramError::TooLarge;
  if (!regid_or_unused(f.vertex_id) || !regid_or_unused(f.instance_id)) [[unlikely]] return ProgramError::BadArgument;
  for (const VertexBufferBinding& b : f.buffers) {
    if (b.size != 0 && b.address == 0) [[unlikely]] return ProgramError::BadArgument;
  }
  for (const VertexElement& el : f.elements) {
    if (el.buffer >= f.buffers.size() || el.format > 0xFF || el.swap > 3 || el.offset >= (1u << 12) || el.writemask == 0 || el.writemask > 0xF ||
        !gpr_span(el.regid, highest_mask_bit(el.writemask)) || (el.instanced && el.step_rate == 0)) [[unlikely]]
      return ProgramError::BadArgument;
  }
  for (uint32_t n = 0; n < f.buffers.size(); ++n) {
    const VertexBufferBinding& b = f.buffers[n];
    out.write_register64(reg::at(reg::kVfdFetchBase, reg::kVfdFetchArrayStride, n), b.address);
    out.write_register(reg::at(reg::kVfdFetchSize, reg::kVfdFetchArrayStride, n), b.size);
    out.write_register(reg::at(reg::kVfdFetchStride, reg::kVfdFetchArrayStride, n), b.stride);
  }
  for (uint32_t j = 0; j < f.elements.size(); ++j) {
    const VertexElement& el = f.elements[j];
    const uint32_t decode = reg::kVfdDecodeInstr_Idx.place(el.buffer) | reg::kVfdDecodeInstr_Offset.place(el.offset) |
                            reg::kVfdDecodeInstr_Instanced.place(el.instanced ? 1 : 0) | reg::kVfdDecodeInstr_Format.place(el.format) |
                            reg::kVfdDecodeInstr_Swap.place(el.swap) | reg::kVfdDecodeInstr_Unk30.place(1) |
                            reg::kVfdDecodeInstr_Float.place(el.pure_integer ? 0 : 1);
    const uint32_t pair[2] = {decode, el.instanced ? el.step_rate : 1};
    out.write_registers(reg::at(reg::kVfdDecodeInstr, reg::kVfdDecodeArrayStride, j), ArrayView<const uint32_t>(pair, 2));
    out.write_register(reg::at(reg::kVfdDestCntlInstr, reg::kVfdDestCntlArrayStride, j),
                       reg::kVfdDestCntlInstr_Writemask.place(el.writemask) | reg::kVfdDestCntlInstr_Regid.place(el.regid));
  }
  const uint32_t control[6] = {
      reg::kVfdControl0_Vtxcnt.place(static_cast<uint32_t>(f.elements.size())),
      reg::kVfdControl1_Regid4vtx.place(f.vertex_id) | reg::kVfdControl1_Regid4inst.place(f.instance_id) | 0xfc0000,
      0xfcfc,
      0xfcfc,
      0xfc,
      0,
  };
  out.write_registers(reg::kVfdControl0, ArrayView<const uint32_t>(control, 6));
  return finish(out);
}

// --- Stream-out ---

ProgramError emit_stream_out(StreamWriter& out, const Linkage& l, const StreamOut& so) {
  if (so.targets.size() != l.stream_targets || so.targets.size() > sizeof(l.stream_location)) [[unlikely]] return ProgramError::BadArgument;
  // One VPC_SO_PROG entry holds two locations (A even, B odd).
  uint32_t prog[kMaxVaryingLocations / 2] = {};
  uint32_t taken[4] = {};
  uint32_t entries = 0;
  uint32_t buffers = 0;
  for (uint32_t t = 0; t < so.targets.size(); ++t) {
    const StreamOutTarget& target = so.targets[t];
    if (target.buffer > 3 || (target.byte_offset & 3) != 0 || so.strides[target.buffer] == 0 || (so.strides[target.buffer] & 3) != 0 ||
        target.components == 0 || target.components > 4) [[unlikely]]
      return ProgramError::BadArgument;
    for (uint32_t c = 0; c < target.components; ++c) {
      const uint32_t loc = uint32_t{l.stream_location[t]} + c;
      const uint32_t offset = target.byte_offset + 4 * c;
      if (loc >= kMaxVaryingLocations || offset >= 2048 || ((taken[loc / 32] >> (loc % 32)) & 1) != 0) [[unlikely]] return ProgramError::BadArgument;
      taken[loc / 32] |= 1u << (loc % 32);
      const uint32_t value = (loc & 1) == 0 ? reg::kVpcSoProg_AEn.place(1) | reg::kVpcSoProg_ABuf.place(target.buffer) |
                                                  reg::kVpcSoProg_AOff.place(offset >> 2)
                                            : reg::kVpcSoProg_BEn.place(1) | reg::kVpcSoProg_BBuf.place(target.buffer) |
                                                  reg::kVpcSoProg_BOff.place(offset >> 2);
      prog[loc / 2] |= value;
      entries = loc / 2 + 1 > entries ? loc / 2 + 1 : entries;
    }
    buffers |= 1u << target.buffer;
  }
  // Pairs of (register, value): VPC_SO_BUF_CNTL, the four strides (dwords), the write-pointer reset, then the programme in order.
  uint32_t payload[2 * (1 + 4 + 1 + kMaxVaryingLocations / 2)];
  uint32_t n = 0;
  const uint32_t buf_cntl = reg::kVpcSoBufCntl_Buf0Stream.place(buffers & 1) | reg::kVpcSoBufCntl_Buf1Stream.place((buffers >> 1) & 1) |
                            reg::kVpcSoBufCntl_Buf2Stream.place((buffers >> 2) & 1) | reg::kVpcSoBufCntl_Buf3Stream.place((buffers >> 3) & 1) |
                            reg::kVpcSoBufCntl_StreamEnable.place(buffers != 0 ? 1 : 0);
  payload[n++] = reg::kVpcSoBufCntl;
  payload[n++] = buf_cntl;
  for (uint32_t b = 0; b < 4; ++b) {
    payload[n++] = reg::at(reg::kVpcSoBufferStride, reg::kVpcSoArrayStride, b);
    payload[n++] = so.strides[b] >> 2;
  }
  payload[n++] = reg::kVpcSoMappingWptr;
  payload[n++] = reg::kVpcSoMappingWptr_Reset.place(1);
  for (uint32_t i = 0; i < entries; ++i) {
    payload[n++] = reg::kVpcSoProg;
    payload[n++] = prog[i];
  }
  out.packet(op::kCpContextRegBunch, ArrayView<const uint32_t>(payload, n));
  return finish(out);
}

// --- Compute ---

ProgramError emit_compute_program(const ir3::ChipInfo& chip, StreamWriter& out, const ComputeProgram& p) {
  if (chip.generation != ir3::Generation::A5xx) [[unlikely]] return ProgramError::BadArgument;
  ProgramError e = check_stage(p.cs, kMaxComputeConstVec4);
  if (e != ProgramError::None) [[unlikely]] return e;
  if ((p.work_group_id != kNoRegister && !gpr_span(p.work_group_id, 3)) || (p.local_id != kNoRegister && !gpr_span(p.local_id, 3))) [[unlikely]]
    return ProgramError::BadArgument;
  const Optional<PrivateRegisters> pvt = private_registers(chip, p.cs);
  if (!pvt.has_value()) [[unlikely]] return ProgramError::TooLarge;
  const bool preloaded = compute_preloaded(p.cs.instrlen);
  write_stage(out, kCs, p.cs, preloaded, 0, 0, ctrl_reg0(p.cs, preloaded, false, false), *pvt);
  out.write_register(reg::kHlsqCsCntl0, reg::kHlsqCsCntl0_Wgidconstid.place(p.work_group_id) | reg::kHlsqCsCntl0_Unk0.place(kNoRegister) |
                                            reg::kHlsqCsCntl0_Unk1.place(kNoRegister) | reg::kHlsqCsCntl0_Localidregid.place(p.local_id));
  out.write_register(reg::kHlsqCsCntl1, reg::kHlsqCsCntl1_Workitemrastorder.place(enums::a5xx_workitem_rast_order::kWorkitemrastorderLinear));
  out.write_register(reg::kHlsqControl0Reg, 0x880 | reg::kHlsqControl0Reg_Csthreadsize.place(p.cs.four_quads ? enums::a3xx_threadsize::kFourQuads
                                                                                                                : enums::a3xx_threadsize::kTwoQuads));
  if (preloaded) {
    e = preload(chip, out, ir3::Stage::Compute, penum::a4xx_state_block::kSb4CsShader, p.cs);
    if (e != ProgramError::None) [[unlikely]] return e;
  }
  out.write_register(reg::kHlsqUpdateCntl, 0x1f00000);
  return finish(out);
}

}  // namespace hardware::adreno_a5xx
