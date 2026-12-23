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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRenderState.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRegisters.hpp"

namespace hardware::intel_icl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;
namespace pc = intel_mem::cmd;

namespace {

constexpr uint16_t kGen11 = 1100;

// The flags that let a CS stall stand (11.5 PIPE_CONTROL general rules).
constexpr uint32_t kCsStallCompanions = pc::kPipeControlRenderTargetCacheFlush | pc::kPipeControlDepthCacheFlush |
                                        pc::kPipeControlPostSyncOpMask | pc::kPipeControlDepthStall | pc::kPipeControlStallAtScoreboard |
                                        pc::kPipeControlDcFlushEnable;
constexpr uint32_t kReadCacheInvalidates = pc::kPipeControlTextureCacheInvalidate | pc::kPipeControlConstCacheInvalidate |
                                           pc::kPipeControlStateCacheInvalidate | pc::kPipeControlInstructionCacheInvalidate |
                                           pc::kPipeControlVfCacheInvalidate;

constexpr uint32_t packet_header(uint32_t header, uint32_t length, uint32_t bias) { return header | (length - bias); }

// The dword-0 opcode bits of a GFXPIPE packet (type, subtype, opcode, sub-opcode).
constexpr uint32_t opcode_of(uint32_t dword0) { return dword0 & 0xFFFF0000u; }

bool page_aligned(uint64_t a) { return (a & 0xFFFu) == 0; }

// A local batch the init sequence is assembled in, so that a refusal or a full writer leaves the caller's writer untouched.
constexpr uint32_t kInitMaxDwords = 192;

MemStatus put_packet(IntelMemCommandWriter& w, ArrayView<uint32_t> d) {
  if (!w.room(d.size())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  if (!w.emit(ArrayView<const uint32_t>(d.data(), d.size()))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_sba(IntelMemCommandWriter& w, const StateBases& b) {
  namespace s = command::state_base_address;
  uint32_t d[s::kLength] = {};
  d[0] = packet_header(s::kHeader, s::kLength, s::kBias);
  ArrayView<uint32_t> v(d);
  bool ok = true;
  // Every MOCS field (the hardware uses them even when the modify enable is clear).
  for (const CommandField f : s::kNonzero) ok &= put_field(v, f, b.mocs);
  ok &= put_field(v, s::kGeneralStateBaseAddressModifyEnable, 1) & put_address(v, s::kGeneralStateBaseAddress, 0);
  ok &= put_field(v, s::kSurfaceStateBaseAddressModifyEnable, 1) & put_address(v, s::kSurfaceStateBaseAddress, b.surface_state);
  ok &= put_field(v, s::kDynamicStateBaseAddressModifyEnable, 1) & put_address(v, s::kDynamicStateBaseAddress, b.dynamic_state);
  ok &= put_field(v, s::kIndirectObjectBaseAddressModifyEnable, 1) & put_address(v, s::kIndirectObjectBaseAddress, b.indirect_object);
  ok &= put_field(v, s::kInstructionBaseAddressModifyEnable, 1) & put_address(v, s::kInstructionBaseAddress, b.instruction);
  ok &= put_field(v, s::kGeneralStateBufferSizeModifyEnable, 1) & put_field(v, s::kGeneralStateBufferSize, kGeneralStateSizePages);
  ok &= put_field(v, s::kDynamicStateBufferSizeModifyEnable, 1) & put_field(v, s::kDynamicStateBufferSize, b.dynamic_state_pages);
  ok &= put_field(v, s::kIndirectObjectBufferSizeModifyEnable, 1) & put_field(v, s::kIndirectObjectBufferSize, b.indirect_object_pages);
  ok &= put_field(v, s::kInstructionBufferSizeModifyEnable, 1) & put_field(v, s::kInstructionBufferSize, b.instruction_pages);
  ok &= put_field(v, s::kBindlessSurfaceStateBaseAddressModifyEnable, 1) &
        put_address(v, s::kBindlessSurfaceStateBaseAddress, b.bindless_surface) &
        put_field(v, s::kBindlessSurfaceStateSize, b.bindless_surface_size);
  ok &= put_field(v, s::kBindlessSamplerStateBaseAddressModifyEnable, 1) &
        put_address(v, s::kBindlessSamplerStateBaseAddress, b.bindless_sampler) &
        put_field(v, s::kBindlessSamplerStateBufferSize, b.bindless_sampler_size);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  return put_packet(w, v);
}

struct SampleFieldPair {
  CommandField x;
  CommandField y;
};
namespace sp = command::gfx3dstate_sample_pattern;
constexpr SampleFieldPair k1x[1] = {{sp::k1xSample0XOffset, sp::k1xSample0YOffset}};
constexpr SampleFieldPair k2x[2] = {{sp::k2xSample0XOffset, sp::k2xSample0YOffset}, {sp::k2xSample1XOffset, sp::k2xSample1YOffset}};
constexpr SampleFieldPair k4x[4] = {{sp::k4xSample0XOffset, sp::k4xSample0YOffset}, {sp::k4xSample1XOffset, sp::k4xSample1YOffset},
                                    {sp::k4xSample2XOffset, sp::k4xSample2YOffset}, {sp::k4xSample3XOffset, sp::k4xSample3YOffset}};
constexpr SampleFieldPair k8x[8] = {{sp::k8xSample0XOffset, sp::k8xSample0YOffset}, {sp::k8xSample1XOffset, sp::k8xSample1YOffset},
                                    {sp::k8xSample2XOffset, sp::k8xSample2YOffset}, {sp::k8xSample3XOffset, sp::k8xSample3YOffset},
                                    {sp::k8xSample4XOffset, sp::k8xSample4YOffset}, {sp::k8xSample5XOffset, sp::k8xSample5YOffset},
                                    {sp::k8xSample6XOffset, sp::k8xSample6YOffset}, {sp::k8xSample7XOffset, sp::k8xSample7YOffset}};
constexpr SampleFieldPair k16x[16] = {
    {sp::k16xSample0XOffset, sp::k16xSample0YOffset},   {sp::k16xSample1XOffset, sp::k16xSample1YOffset},
    {sp::k16xSample2XOffset, sp::k16xSample2YOffset},   {sp::k16xSample3XOffset, sp::k16xSample3YOffset},
    {sp::k16xSample4XOffset, sp::k16xSample4YOffset},   {sp::k16xSample5XOffset, sp::k16xSample5YOffset},
    {sp::k16xSample6XOffset, sp::k16xSample6YOffset},   {sp::k16xSample7XOffset, sp::k16xSample7YOffset},
    {sp::k16xSample8XOffset, sp::k16xSample8YOffset},   {sp::k16xSample9XOffset, sp::k16xSample9YOffset},
    {sp::k16xSample10XOffset, sp::k16xSample10YOffset}, {sp::k16xSample11XOffset, sp::k16xSample11YOffset},
    {sp::k16xSample12XOffset, sp::k16xSample12YOffset}, {sp::k16xSample13XOffset, sp::k16xSample13YOffset},
    {sp::k16xSample14XOffset, sp::k16xSample14YOffset}, {sp::k16xSample15XOffset, sp::k16xSample15YOffset}};

template <uint32_t N>
bool put_samples(ArrayView<uint32_t> v, const SampleFieldPair (&fields)[N], const uint8_t (&x)[N], const uint8_t (&y)[N]) {
  bool ok = true;
  for (uint32_t i = 0; i < N; ++i) ok &= put_field(v, fields[i].x, x[i]) & put_field(v, fields[i].y, y[i]);   // u0.4: 0 to 15
  return ok;
}

MemStatus emit_sample_pattern(IntelMemCommandWriter& w, const SamplePositions& s) {
  uint32_t d[sp::kLength] = {};
  d[0] = packet_header(sp::kHeader, sp::kLength, sp::kBias);
  ArrayView<uint32_t> v(d);
  const bool ok = put_samples(v, k1x, s.x1, s.y1) & put_samples(v, k2x, s.x2, s.y2) & put_samples(v, k4x, s.x4, s.y4) &
                  put_samples(v, k8x, s.x8, s.y8) & put_samples(v, k16x, s.x16, s.y16);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  return put_packet(w, v);
}

template <uint32_t N>
MemStatus emit_zero_packet(IntelMemCommandWriter& w, uint32_t header, uint32_t bias) {
  uint32_t d[N] = {};
  d[0] = packet_header(header, N, bias);
  return put_packet(w, ArrayView<uint32_t>(d));
}

MemStatus emit_drawing_rectangle(IntelMemCommandWriter& w, uint32_t width, uint32_t height) {
  namespace dr = command::gfx3dstate_drawing_rectangle;
  if (width == 0 || height == 0 || width > 16384 || height > 16384) [[unlikely]] return MemStatus::BadArgument;
  uint32_t d[dr::kLength] = {};
  d[0] = packet_header(dr::kHeader, dr::kLength, dr::kBias);
  ArrayView<uint32_t> v(d);
  const bool ok = put_field(v, dr::kClippedDrawingRectangleXMax, width - 1) & put_field(v, dr::kClippedDrawingRectangleYMax, height - 1);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  return put_packet(w, v);
}

MemStatus emit_binding_table_pool(IntelMemCommandWriter& w, const RenderInitConfig& c) {
  namespace bt = command::gfx3dstate_binding_table_pool_alloc;
  uint32_t d[bt::kLength] = {};
  d[0] = packet_header(bt::kHeader, bt::kLength, bt::kBias);
  ArrayView<uint32_t> v(d);
  bool ok = put_field(v, bt::kMocs, c.bases.mocs);
  if (c.binder) {
    // A PIPE_CONTROL with CS stall before a separate binder is installed (11.4 step 12).
    const MemStatus st = emit_pipe_control(w, pc::kPipeControlCsStall);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    ok &= put_field(v, bt::kBindingTablePoolEnable, 1) & put_address(v, bt::kBindingTablePoolBaseAddress, c.binder_address) &
          put_field(v, bt::kBindingTablePoolBufferSize, c.binder_pages);
  }
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  return put_packet(w, v);
}

bool samples_ok(const SamplePositions& s) {
  uint8_t all = 0;
  for (uint8_t x : s.x1) all |= x;
  for (uint8_t x : s.y1) all |= x;
  for (uint8_t x : s.x2) all |= x;
  for (uint8_t x : s.y2) all |= x;
  for (uint8_t x : s.x4) all |= x;
  for (uint8_t x : s.y4) all |= x;
  for (uint8_t x : s.x8) all |= x;
  for (uint8_t x : s.y8) all |= x;
  for (uint8_t x : s.x16) all |= x;
  for (uint8_t x : s.y16) all |= x;
  return (all & 0xF0u) == 0;
}

MemStatus validate_init(const RenderInitConfig& c) {
  const StateBases& b = c.bases;
  if (!page_aligned(b.surface_state) || !page_aligned(b.dynamic_state) || !page_aligned(b.indirect_object) || !page_aligned(b.instruction) ||
      !page_aligned(b.bindless_surface) || !page_aligned(b.bindless_sampler)) [[unlikely]]
    return MemStatus::BadArgument;
  // MOCS: a non-zero index << 1 of the 7-bit fields.
  if (b.mocs == 0 || (b.mocs & 1u) != 0 || b.mocs > 0x7Fu) [[unlikely]] return MemStatus::BadArgument;
  if ((c.scratch_address & 7u) != 0 || c.scratch_address == 0) [[unlikely]] return MemStatus::BadArgument;
  if (c.binder && (c.binder_pages == 0 || !page_aligned(c.binder_address))) [[unlikely]] return MemStatus::BadArgument;
  if (!c.compute) {
    if (c.topology == nullptr || c.samples == nullptr || !samples_ok(*c.samples)) [[unlikely]] return MemStatus::BadArgument;
    if (needs_pixel_hash(*c.topology) &&
        (c.hash_table.size() < kSliceHashTableDwords || (c.hash_table_offset & (kSliceHashTableAlign - 1)) != 0)) [[unlikely]]
      return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

}  // namespace

MemStatus pipe_control_rules(uint32_t flags, uint32_t* out) {
  if ((flags & pc::kPipeControlGlobalSnapshotReset) != 0) [[unlikely]] return MemStatus::BadArgument;
  // TLB invalidate needs a CS stall.
  flags |= (flags & pc::kPipeControlTlbInvalidate) != 0 ? pc::kPipeControlCsStall : 0u;
  // A CS stall needs a companion; stall at scoreboard when none is there.
  const bool lonely = (flags & pc::kPipeControlCsStall) != 0 && (flags & kCsStallCompanions) == 0;
  flags |= lonely ? pc::kPipeControlStallAtScoreboard : 0u;
  *out = flags;
  return MemStatus::Ok;
}

MemStatus emit_pipe_control(IntelMemCommandWriter& w, uint32_t flags, uint64_t address, uint64_t value) {
  uint32_t fixed = 0;
  const MemStatus st = pipe_control_rules(flags, &fixed);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // A user batch: the post-sync address is a PPGTT address.
  return IntelMemCommands(kGen11).pipe_control(w, fixed, address, value, false);
}

MemStatus emit_context_init(IntelMemCommandWriter& out, const RenderInitConfig& c) {
  MemStatus st = validate_init(c);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t local[kInitMaxDwords] = {};
  uint32_t packed[kSliceHashTableDwords] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(local)};
  const IntelMemCommands commands(kGen11);

  // 1. PIPELINE_SELECT with the mask bits of the selection field.
  namespace ps = command::pipeline_select;
  const uint32_t select = c.compute ? ps::kPipelineSelection_Gpgpu : ps::kPipelineSelection_3d;
  if (!w.emit(ps::kHeader | ps::kMaskBits.place(0x3) | ps::kPipelineSelection.place(select))) [[unlikely]] return MemStatus::NoSpace;

  // 2. L3CNTLREG, after the flush of 11.2.
  st = emit_pipe_control(w, pc::kPipeControlCsStall | pc::kPipeControlDcFlushEnable | kReadCacheInvalidates);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, pc::kPipeControlCsStall | kReadCacheInvalidates);
  if (st == MemStatus::Ok) st = commands.load_register_imm(w, genxml::kL3cntlreg, kL3ConfigValue);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // 3. End-of-pipe sync with render target, depth and DC flush; STATE_BASE_ADDRESS; the read-cache invalidates.
  st = emit_pipe_control(w,
                         pc::kPipeControlCsStall | pc::kPipeControlRenderTargetCacheFlush | pc::kPipeControlDepthCacheFlush |
                             pc::kPipeControlDcFlushEnable | pc::kPipeControlQwWrite,
                         c.scratch_address, 0);
  if (st == MemStatus::Ok) st = emit_sba(w, c.bases);
  if (st == MemStatus::Ok)
    st = emit_pipe_control(w, pc::kPipeControlTextureCacheInvalidate | pc::kPipeControlConstCacheInvalidate | pc::kPipeControlStateCacheInvalidate);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // 4 to 10: the registers.
  RegisterWrite regs[7] = {};
  uint32_t n = 0;
  regs[n++] = {genxml::kSamplerMode, kSamplerModeHeaderless};
  regs[n++] = {genxml::kHalfSliceChicken7, kHalfSliceChicken7TexelOffset};
  if (c.binding_table_256) regs[n++] = {genxml::kGtMode, kGtModeBindingTable256};
  regs[n++] = {genxml::kCsDebugMode2, kCsDebugMode2AbsoluteConstants};
  regs[n++] = {genxml::kTccntlreg, kTccntlregValue};
  if (c.platform_repacking) regs[n++] = {genxml::kCacheMode0, kCacheMode0DisableRepacking};
  regs[n++] = {genxml::kCsChicken1, kCsChicken1UserValue};
  st = commands.load_register_imm(w, ArrayView<const RegisterWrite>(regs, n));
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // 11: the 3D "set once" packets.
  if (!c.compute) {
    if (needs_pixel_hash(*c.topology)) {
      uint8_t table[256];
      pixel_hash_table(*c.topology, table);
      pack_slice_hash_table(table, packed);
      uint32_t pointers[2];
      uint32_t mode[2];
      if (!emit_slice_table_pointers(c.hash_table_offset, pointers)) [[unlikely]] return MemStatus::BadArgument;
      emit_3d_mode_slice_hashing(mode);
      if (!w.emit(ArrayView<const uint32_t>(pointers)) || !w.emit(ArrayView<const uint32_t>(mode))) [[unlikely]] return MemStatus::NoSpace;
      // The table itself goes to dynamic state only once the whole batch is accepted (below).
    }
    st = emit_sample_pattern(w, *c.samples);
    if (st == MemStatus::Ok) st = emit_zero_packet<command::gfx3dstate_cps::kLength>(w, command::gfx3dstate_cps::kHeader, command::gfx3dstate_cps::kBias);
    if (st == MemStatus::Ok)
      st = emit_zero_packet<command::gfx3dstate_vf_sgvs_2::kLength>(w, command::gfx3dstate_vf_sgvs_2::kHeader, command::gfx3dstate_vf_sgvs_2::kBias);
    if (st == MemStatus::Ok)
      st = emit_zero_packet<command::gfx3dstate_poly_stipple_offset::kLength>(w, command::gfx3dstate_poly_stipple_offset::kHeader,
                                                                               command::gfx3dstate_poly_stipple_offset::kBias);
    if (st == MemStatus::Ok) st = emit_drawing_rectangle(w, c.drawing_width, c.drawing_height);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }

  // 12: the binding table pool.
  st = emit_binding_table_pool(w, c);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = put_packet(out, w.written());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!c.compute && needs_pixel_hash(*c.topology))
    for (uint32_t i = 0; i < kSliceHashTableDwords; ++i) c.hash_table[i] = packed[i];
  return MemStatus::Ok;
}

// --- 11.5

MemStatus IntelIclDrawRules::emit_binding_table_pointers(IntelMemCommandWriter& w, ArrayView<const uint32_t> const (&constants)[kStageCount],
                                                         ArrayView<const uint32_t> pointers) {
  constexpr uint32_t kConstantHeaders[kStageCount] = {command::gfx3dstate_constant_vs::kHeader, command::gfx3dstate_constant_hs::kHeader,
                                                      command::gfx3dstate_constant_ds::kHeader, command::gfx3dstate_constant_gs::kHeader,
                                                      command::gfx3dstate_constant_ps::kHeader};
  constexpr uint32_t kPointerHeaders[kStageCount] = {
      command::gfx3dstate_binding_table_pointers_vs::kHeader, command::gfx3dstate_binding_table_pointers_hs::kHeader,
      command::gfx3dstate_binding_table_pointers_ds::kHeader, command::gfx3dstate_binding_table_pointers_gs::kHeader,
      command::gfx3dstate_binding_table_pointers_ps::kHeader};
  uint64_t total = pointers.size();
  for (uint32_t s = 0; s < kStageCount; ++s) {
    const ArrayView<const uint32_t>& k = constants[s];
    if (k.size() != command::gfx3dstate_constant_vs::kLength || opcode_of(k[0]) != kConstantHeaders[s]) [[unlikely]] return MemStatus::BadArgument;
    total += k.size();
  }
  bool pointer_ok = pointers.size() == command::gfx3dstate_binding_table_pointers_vs::kLength;
  bool known = false;
  for (uint32_t h : kPointerHeaders) known |= pointer_ok && opcode_of(pointers[0]) == h;
  if (!known) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  for (const ArrayView<const uint32_t>& k : constants)
    if (!w.emit(k)) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(pointers)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelIclDrawRules::emit_primitive(IntelMemCommandWriter& w, bool tessellation, ArrayView<const uint32_t> hs,
                                            ArrayView<const uint32_t> primitive) {
  const bool prim_ok = (primitive.size() == command::gfx3dprimitive::kLength || primitive.size() == command::gfx3dprimitive_extended::kLength) &&
                       opcode_of(primitive[0]) == command::gfx3dprimitive::kHeader;
  if (!prim_ok) [[unlikely]] return MemStatus::BadArgument;
  if (tessellation && (hs.size() != command::gfx3dstate_hs::kLength || opcode_of(hs[0]) != command::gfx3dstate_hs::kHeader)) [[unlikely]]
    return MemStatus::BadArgument;
  // 3DPRIMITIVE_EXTENDED is the 10-dword form with "extended parameters present".
  if (primitive.size() == command::gfx3dprimitive_extended::kLength &&
      command::gfx3dprimitive::kExtendedParametersPresent.get(primitive[0]) == 0) [[unlikely]]
    return MemStatus::BadArgument;
  const uint64_t total = primitive.size() + (tessellation ? hs.size() : 0u);
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  if (tessellation && !w.emit(hs)) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(primitive)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelIclDrawRules::clear_sampler_count(ArrayView<uint32_t> packet, Stage stage) {
  struct Shader {
    uint32_t header;
    uint32_t length;
    CommandField field;
  };
  constexpr Shader kShaders[kStageCount] = {
      {command::gfx3dstate_vs::kHeader, command::gfx3dstate_vs::kLength, command::gfx3dstate_vs::kSamplerCount},
      {command::gfx3dstate_hs::kHeader, command::gfx3dstate_hs::kLength, command::gfx3dstate_hs::kSamplerCount},
      {command::gfx3dstate_ds::kHeader, command::gfx3dstate_ds::kLength, command::gfx3dstate_ds::kSamplerCount},
      {command::gfx3dstate_gs::kHeader, command::gfx3dstate_gs::kLength, command::gfx3dstate_gs::kSamplerCount},
      {command::gfx3dstate_ps::kHeader, command::gfx3dstate_ps::kLength, command::gfx3dstate_ps::kSamplerCount}};
  const uint32_t index = static_cast<uint32_t>(stage);
  if (index >= kStageCount) [[unlikely]] return MemStatus::BadArgument;
  const Shader& s = kShaders[index];
  if (packet.size() != s.length || opcode_of(packet[0]) != s.header) [[unlikely]] return MemStatus::BadArgument;
  if (!put_field(packet, s.field, 0)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus IntelIclDrawRules::emit_render_target_rebind(IntelMemCommandWriter& w) {
  return emit_pipe_control(w, pc::kPipeControlRenderTargetCacheFlush | pc::kPipeControlStallAtScoreboard);
}

MemStatus IntelIclDrawRules::emit_with_cs_stall(IntelMemCommandWriter& w, ArrayView<const uint32_t> packet) {
  if (packet.size() < 2) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t op = opcode_of(packet[0]);
  const bool so = op == command::gfx3dstate_so_decl_list::kHeader;
  const bool stipple = op == command::gfx3dstate_line_stipple::kHeader;
  if (!so && !stipple) [[unlikely]] return MemStatus::BadArgument;
  // The packet's own length must match its DWord Length.
  const uint32_t bias = so ? command::gfx3dstate_so_decl_list::kBias : command::gfx3dstate_line_stipple::kBias;
  const CommandField length = so ? command::gfx3dstate_so_decl_list::kDwordLength : command::gfx3dstate_line_stipple::kDwordLength;
  if (length.get(packet[0]) + bias != packet.size()) [[unlikely]] return MemStatus::BadArgument;
  if (stipple && packet.size() != command::gfx3dstate_line_stipple::kLength) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(packet.size() + IntelMemCommands::pipe_control_dwords(kGen11))) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  if (!w.emit(packet)) [[unlikely]] return MemStatus::NoSpace;
  return emit_pipe_control(w, pc::kPipeControlCsStall);
}

MemStatus IntelIclDrawRules::apply_streamout_query_rule(ArrayView<uint32_t> so, bool occlusion_query_active, bool rasterizer_discard) {
  namespace s = command::gfx3dstate_streamout;
  if (so.size() != s::kLength || opcode_of(so[0]) != s::kHeader) [[unlikely]] return MemStatus::BadArgument;
  if (occlusion_query_active && !rasterizer_discard && !put_field(so, s::kForceRendering, s::kForceRendering_ForceOn)) [[unlikely]]
    return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus IntelIclDrawRules::emit_depth_stencil_change_in_hiz(IntelMemCommandWriter& w, uint64_t scratch) {
  if (scratch == 0 || (scratch & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  return emit_pipe_control(w, pc::kPipeControlQwWrite, scratch, 0);
}

// --- 11.1 / 11.7

MemStatus scratch_space_encoding(uint32_t per_thread_bytes, uint32_t* out) {
  if (per_thread_bytes < 1024 || per_thread_bytes > (2u << 20) || (per_thread_bytes & (per_thread_bytes - 1)) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  *out = static_cast<uint32_t>(__builtin_ctz(per_thread_bytes)) - 10u;
  return MemStatus::Ok;
}

uint64_t scratch_buffer_bytes(const IclTopology& topology, uint32_t per_thread_bytes) {
  return uint64_t{topology.subslices} * IclTopology::kScratchIdsPerSubslice * per_thread_bytes;
}

uint32_t max_threads_per_group(const IclTopology& topology) { return topology.compute_threads_per_subslice(); }

uint32_t vfe_max_threads_field(const IclTopology& topology) {
  const uint32_t threads = topology.vfe_max_threads();
  return threads == 0 ? 0u : threads - 1u;
}

MemStatus emit_vfe_state(IntelMemCommandWriter& w, const IclTopology& topology, const VfeState& vfe) {
  namespace v = command::media_vfe_state;
  if (topology.subslices == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t d[v::kLength] = {};
  d[0] = packet_header(v::kHeader, v::kLength, v::kBias);
  ArrayView<uint32_t> view(d);
  bool ok = true;
  if (vfe.per_thread_scratch != 0) {
    uint32_t enc = 0;
    if (scratch_space_encoding(vfe.per_thread_scratch, &enc) != MemStatus::Ok || vfe.scratch_address == 0) [[unlikely]]
      return MemStatus::BadArgument;
    ok &= put_field(view, v::kPerThreadScratchSpace, enc) & put_address(view, v::kScratchSpaceBasePointer, vfe.scratch_address);
  } else if (vfe.scratch_address != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  ok &= put_field(view, v::kMaximumNumberOfThreads, vfe_max_threads_field(topology));
  ok &= put_field(view, v::kNumberOfUrbEntries, vfe.urb_entries);
  ok &= put_field(view, v::kUrbEntryAllocationSize, vfe.urb_entry_size);
  ok &= put_field(view, v::kCurbeAllocationSize, vfe.curbe_size);
  ok &= put_field(view, v::kMaximumNumberOfDualSubslices, 0);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  return put_packet(w, view);
}

bool interface_descriptor_threads_ok(const IclTopology& topology, ArrayView<const uint32_t> descriptor) {
  uint64_t threads = 0;
  if (descriptor.size() != structure::interface_descriptor_data::kLength ||
      !get_field(descriptor, structure::interface_descriptor_data::kNumberOfThreadsInGpgpuThreadGroup, &threads)) [[unlikely]]
    return false;
  return threads >= 1 && threads <= max_threads_per_group(topology);
}

MemStatus emit_gpgpu_walker(IntelMemCommandWriter& w, const IclTopology& topology, const GpgpuWalk& g) {
  namespace gw = command::gpgpu_walker;
  namespace mf = command::media_state_flush;
  const uint32_t simd_code = g.simd == 8 ? gw::kSimdSize_Simd8 : g.simd == 16 ? gw::kSimdSize_Simd16 : gw::kSimdSize_Simd32;
  if (g.simd != 8 && g.simd != 16 && g.simd != 32) [[unlikely]] return MemStatus::BadArgument;
  if (g.threads_per_group == 0 || g.threads_per_group > max_threads_per_group(topology) || g.group_size == 0) [[unlikely]]
    return MemStatus::BadArgument;
  // The group's invocations must fill exactly threads_per_group SIMD threads (the last one partly).
  if ((uint64_t{g.group_size} + g.simd - 1) / g.simd != g.threads_per_group) [[unlikely]] return MemStatus::BadArgument;
  if (!g.indirect && (g.groups_x == 0 || g.groups_y == 0 || g.groups_z == 0)) [[unlikely]] return MemStatus::BadArgument;
  if (g.interface_descriptor_offset > 63) [[unlikely]] return MemStatus::BadArgument;
  uint32_t d[gw::kLength + mf::kLength] = {};
  ArrayView<uint32_t> walker(d, gw::kLength);
  d[0] = packet_header(gw::kHeader, gw::kLength, gw::kBias);
  const uint32_t remainder = g.group_size % g.simd;
  const uint32_t full = g.simd == 32 ? 0xFFFFFFFFu : (1u << g.simd) - 1u;
  const uint32_t right = remainder == 0 ? full : (1u << remainder) - 1u;
  bool ok = put_field(walker, gw::kIndirectParameterEnable, g.indirect ? 1u : 0u) &
            put_field(walker, gw::kInterfaceDescriptorOffset, g.interface_descriptor_offset) &
            put_field(walker, gw::kSimdSize, simd_code) & put_field(walker, gw::kThreadWidthCounterMaximum, g.threads_per_group - 1u) &
            put_field(walker, gw::kRightExecutionMask, right) & put_field(walker, gw::kBottomExecutionMask, 0xFFFFFFFFu);
  if (!g.indirect)
    ok &= put_field(walker, gw::kThreadGroupIdXDimension, g.groups_x) & put_field(walker, gw::kThreadGroupIdYDimension, g.groups_y) &
          put_field(walker, gw::kThreadGroupIdZDimension, g.groups_z);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  d[gw::kLength] = packet_header(mf::kHeader, mf::kLength, mf::kBias);
  return put_packet(w, ArrayView<uint32_t>(d));
}

MemStatus emit_indirect_dispatch_load(IntelMemCommandWriter& w, uint64_t address) {
  if ((address & 3u) != 0 || address > UINT64_MAX - 8) [[unlikely]] return MemStatus::BadArgument;
  const IntelMemCommands commands(kGen11);
  intel_mem::RegisterCommandFlags flags;
  flags.ggtt = false;   // a user batch: PPGTT
  if (!w.room(3u * 4u)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus st = commands.load_register_mem(w, genxml::kGpgpuDispatchdimx, address, flags);
  if (st == MemStatus::Ok) st = commands.load_register_mem(w, genxml::kGpgpuDispatchdimy, address + 4, flags);
  if (st == MemStatus::Ok) st = commands.load_register_mem(w, genxml::kGpgpuDispatchdimz, address + 8, flags);
  return st;
}

}  // namespace hardware::intel_icl
