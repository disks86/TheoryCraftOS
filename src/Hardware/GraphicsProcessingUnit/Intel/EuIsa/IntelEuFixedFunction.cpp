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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFixedFunction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint32_t kThreadRegisters = 128;       // Gen4 to Gen6 threads have 128 GRFs
constexpr uint32_t kMaxClipVertexRegisters = 14; // one URB write: header + 14 data registers
constexpr uint32_t kUrbOffsetLimitLegacy = 63;   // 6-bit global offset, Gen4 to Gen6
constexpr uint32_t kFloatOne = 0x3F800000u;
constexpr uint32_t kBindingTableEntries = 256;
constexpr uint32_t kFfGsMaxInputVertices = 6;

bool fixed_function_generation(Generation g) { return g <= Generation::Gen5; }

// Appends a block of `count` registers at `next`; false when the thread's registers would overflow.
bool place(PayloadBlock& block, uint32_t& next, uint32_t count) {
  if (count > kThreadRegisters - next) [[unlikely]]
    return false;
  block.first = static_cast<uint16_t>(count ? next : 0);
  block.count = static_cast<uint16_t>(count);
  next += count;
  return true;
}

// The fixed planes in mask order: the vector whose dot product with the position is >= 0 inside.
constexpr ClipPlaneBytes kFixedPlanes[kClipFixedPlanes] = {
    {0, 0, -1, 1},   // 0: z <= w
    {0, 0, 1, 1},    // 1: z >= -w
    {0, -1, 0, 1},   // 2: y <= w
    {0, 1, 0, 1},    // 3: y >= -w
    {-1, 0, 0, 1},   // 4: x <= w
    {1, 0, 0, 1},    // 5: x >= -w
};

Optional<Descriptor> legacy_urb_write(Generation g, uint32_t mlen, uint32_t global_offset, UrbSwizzle swizzle, bool allocate, bool used,
                                      bool complete) {
  if (mlen == 0 || mlen > kMaxMessageLength || global_offset > kUrbOffsetLimitLegacy) [[unlikely]]
    return {};
  UrbBlockMessage m;
  m.opcode = enums::kElkUrbOpcodeWriteHword;
  m.global_offset = static_cast<uint16_t>(global_offset);
  m.swizzle = swizzle;
  m.allocate = allocate;
  m.used = used;
  m.complete = complete;
  m.mlen = static_cast<uint8_t>(mlen);
  m.rlen = allocate ? 1 : 0;
  return urb_block_descriptor(g, m);
}

}  // namespace

bool ff_topology_valid(Generation g, uint8_t topology) {
  if (g > Generation::Gen6) [[unlikely]]
    return false;
  if (topology == prim::kTriFanNoStipple) return true;
  if (topology < prim::kPointList || topology > prim::kLineStripContBf) return false;
  const bool adjacency = topology >= prim::kLineListAdj && topology <= prim::kTriStripAdj;
  return !adjacency || g >= Generation::G45;
}

// --- Clip kernel ------------------------------------------------------------------------------------------------------------------------

Optional<ClipThreadFlags> parse_clip_r0_dw2(Generation g, uint32_t dw2) {
  if (!fixed_function_generation(g)) [[unlikely]]
    return {};
  ClipThreadFlags f;
  f.topology = static_cast<uint8_t>(dw2 & 0x1Fu);
  f.edge0 = (dw2 >> 8) & 1u;
  f.edge1 = (dw2 >> 9) & 1u;
  f.negative_w = g >= Generation::G45 && ((dw2 >> 12) & 1u);
  f.bad_outcodes = (dw2 >> 13) & 1u;
  const bool gen4 = g == Generation::Gen4;
  f.user_outcodes = static_cast<uint8_t>((dw2 >> 14) & (gen4 ? 0x3Fu : 0xFFu));
  f.negative_rhw = gen4 && ((dw2 >> 20) & 1u);
  f.guard_band = static_cast<uint8_t>((dw2 >> 22) & 0xFu);
  f.fixed_outcodes = static_cast<uint8_t>(dw2 >> 26);
  return f;
}

uint32_t clip_user_plane_limit(Generation g) {
  if (!fixed_function_generation(g)) return 0;
  return g == Generation::Gen4 ? 6u : 8u;
}

ClipPlaneMask clip_plane_mask(const ClipThreadFlags& flags, ClipPrimitive primitive, bool user_planes) {
  ClipPlaneMask m;
  uint32_t mask = flags.fixed_outcodes & 0x3Fu;
  if (user_planes) mask |= uint32_t(flags.user_outcodes) << kClipFixedPlanes;
  if (flags.negative_rhw) {
    if (primitive == ClipPrimitive::Triangle) {
      mask &= ~0x3Fu;
      m.recompute_fixed = true;
    } else {
      mask |= 0x3Fu;
    }
  }
  m.mask = static_cast<uint16_t>(mask);
  return m;
}

Optional<ClipPlaneBytes> fixed_clip_plane(uint32_t plane) {
  if (plane >= kClipFixedPlanes) [[unlikely]]
    return {};
  return kFixedPlanes[plane];
}

Optional<uint32_t> fixed_clip_plane_dword(uint32_t plane) {
  if (plane >= kClipFixedPlanes) [[unlikely]]
    return {};
  const ClipPlaneBytes& p = kFixedPlanes[plane];
  return uint32_t(uint8_t(p.x)) | (uint32_t(uint8_t(p.y)) << 8) | (uint32_t(uint8_t(p.z)) << 16) | (uint32_t(uint8_t(p.w)) << 24);
}

Optional<uint32_t> clip_plane_offset(Generation g, uint32_t plane, bool user_planes, uint32_t user_plane_count) {
  if (!fixed_function_generation(g) || (!user_planes && user_plane_count != 0) || user_plane_count > clip_user_plane_limit(g) ||
      plane >= kClipFixedPlanes + user_plane_count) [[unlikely]]
    return {};
  return plane * (user_planes ? 16u : 4u);
}

Optional<ClipLayout> clip_layout(Generation g, const ClipLayoutRequest& r) {
  const uint32_t nr = ff_vertex_registers(r.vue_slots);
  if (!fixed_function_generation(g) || r.vue_slots == 0 || nr > kMaxClipVertexRegisters || (!r.user_planes && r.user_plane_count != 0) ||
      r.user_plane_count > clip_user_plane_limit(g)) [[unlikely]]
    return {};
  ClipLayout l;
  l.vertex_registers = static_cast<uint8_t>(nr);
  uint32_t next = 0;
  const uint32_t vertices = clip_input_vertices(r.primitive) + r.created_vertices;
  if (!place(l.header, next, 1) || !place(l.planes, next, r.user_planes ? clip_plane_registers(r.user_plane_count) : 0) ||
      !place(l.vertices, next, vertices * nr) || !place(l.ff_sync, next, clip_needs_ff_sync(g) ? 1 : 0) ||
      !place(l.temporaries, next, r.temporaries)) [[unlikely]]
    return {};
  l.total = static_cast<uint16_t>(next);
  return l;
}

Optional<uint32_t> clip_vertex_register(const ClipLayout& l, uint32_t vertex) {
  if (l.vertex_registers == 0 || vertex >= l.vertices.count / l.vertex_registers) [[unlikely]]
    return {};
  return l.vertices.first + vertex * l.vertex_registers;
}

PolygonEdgeFlags clip_polygon_edge_flags(const ClipThreadFlags& flags) {
  PolygonEdgeFlags e;
  if (flags.topology != prim::kPolygon) return e;
  e.clear_vertex0 = !flags.edge0;
  e.clear_vertex2 = !flags.edge1;
  return e;
}

Optional<uint32_t> clip_output_dw2(Generation g, ClipOutput output, uint32_t vertex, uint32_t count) {
  if (!fixed_function_generation(g) || vertex >= count) [[unlikely]]
    return {};
  uint8_t topology = prim::kTriFan;
  bool start = vertex == 0, end = vertex + 1 == count;
  switch (output) {
    case ClipOutput::TriFan: topology = prim::kTriFan; break;
    case ClipOutput::LineStrip: topology = prim::kLineStrip; break;
    case ClipOutput::PointList:
      topology = prim::kPointList;
      start = end = true;
      break;
  }
  return urb_ff_header_dw2(g, topology, start, end, 0, false);
}

Optional<FfMessage> clip_vertex_write(Generation g, uint8_t vertex_registers, bool last, uint32_t header_dw2) {
  if (!fixed_function_generation(g) || vertex_registers == 0 || vertex_registers > kMaxClipVertexRegisters) [[unlikely]]
    return {};
  const Optional<Descriptor> d = legacy_urb_write(g, vertex_registers + 1u, 0, UrbSwizzle::None, !last, true, true);
  if (!d.has_value()) [[unlikely]]
    return {};
  FfMessage m;
  m.descriptor = d.value();
  m.eot = last;
  m.header_dw2 = header_dw2;
  m.data_registers = vertex_registers;
  return m;
}

Optional<FfMessage> clip_empty_end(Generation g) {
  if (!fixed_function_generation(g)) [[unlikely]]
    return {};
  const Optional<Descriptor> d = legacy_urb_write(g, 1, 0, UrbSwizzle::None, false, false, true);
  if (!d.has_value()) [[unlikely]]
    return {};
  FfMessage m;
  m.descriptor = d.value();
  m.eot = true;
  return m;
}

// --- Strips-and-fans kernel ------------------------------------------------------------------------------------------------------------

Optional<SfPayload> sf_payload(Generation g, SfPrimitive primitive, uint32_t vue_slots) {
  if (!fixed_function_generation(g) || vue_slots < 2 || vue_slots > 30) [[unlikely]]
    return {};
  SfPayload p;
  const uint32_t nr = ff_vertex_registers(vue_slots) - kSfUrbReadOffset;
  const uint32_t vertices = primitive == SfPrimitive::Point ? 1u : (primitive == SfPrimitive::Line ? 2u : 3u);
  p.vertex_registers = static_cast<uint8_t>(nr);
  uint32_t next = 0;
  if (!place(p.header, next, 1) || !place(p.setup, next, 1) || !place(p.depth_w, next, 1) || !place(p.vertices, next, vertices * nr)) [[unlikely]]
    return {};
  p.total = static_cast<uint16_t>(next);
  return p;
}

Optional<uint32_t> sf_vertex_register(const SfPayload& p, uint32_t vertex) {
  if (p.vertex_registers == 0 || vertex >= p.vertices.count / p.vertex_registers) [[unlikely]]
    return {};
  return p.vertices.first + vertex * p.vertex_registers;
}

Optional<SfSetup> parse_sf_setup(ArrayView<const uint32_t> r1) {
  if (r1.size() < 8 || r1[1] > 2) [[unlikely]]
    return {};
  SfSetup s;
  s.topology = static_cast<uint16_t>(r1[0] & 0xFFFFu);
  s.sprite_point = (r1[0] >> 16) & 1u;
  s.provoking_vertex = static_cast<uint8_t>(r1[1]);
  s.determinant = r1[2];
  s.dx0 = r1[3];
  s.dx2 = r1[4];
  s.dy0 = r1[5];
  s.dy2 = r1[6];
  return s;
}

Optional<SfDepthCopy> sf_depth_copy(const SfPayload& p, uint32_t vertex) {
  const Optional<uint32_t> reg = sf_vertex_register(p, vertex);
  if (!reg.has_value() || vertex >= 3) [[unlikely]]
    return {};
  SfDepthCopy c;
  c.z_from = PayloadDword{p.depth_w.first, static_cast<uint8_t>(2 * vertex)};
  c.w_from = PayloadDword{p.depth_w.first, static_cast<uint8_t>(2 * vertex + 1)};
  c.z_to = PayloadDword{static_cast<uint16_t>(reg.value()), 2};
  c.w_to = PayloadDword{static_cast<uint16_t>(reg.value()), 3};
  return c;
}

SpriteCoefficients sf_sprite_coefficients(bool lower_left_origin) {
  SpriteCoefficients s;
  s.cy_negative = lower_left_origin;
  s.c0[0] = 0;
  s.c0[1] = lower_left_origin ? kFloatOne : 0u;
  s.c0[2] = 0;
  s.c0[3] = kFloatOne;
  return s;
}

Optional<FfMessage> sf_attribute_write(Generation g, uint32_t index, bool last) {
  if (!fixed_function_generation(g) || index > kUrbOffsetLimitLegacy / 4u) [[unlikely]]
    return {};
  const Optional<Descriptor> d = legacy_urb_write(g, 4, 4u * index, UrbSwizzle::Transpose, false, true, last);
  if (!d.has_value()) [[unlikely]]
    return {};
  FfMessage m;
  m.descriptor = d.value();
  m.eot = last;
  m.first_register = static_cast<uint16_t>(index);
  m.data_registers = 3;
  return m;
}

// --- Geometry kernel ---------------------------------------------------------------------------------------------------------------------

Optional<FfGsLayout> ff_gs_layout(Generation g, const FfGsLayoutRequest& r) {
  const uint32_t nr = ff_vertex_registers(r.vue_slots);
  if (g > Generation::Gen6 || r.vue_slots == 0 || r.input_vertices == 0 || r.input_vertices > kFfGsMaxInputVertices ||
      (r.stream_output && g != Generation::Gen6)) [[unlikely]]
    return {};
  FfGsLayout l;
  l.vertex_registers = static_cast<uint8_t>(nr);
  uint32_t next = 0;
  if (!place(l.header, next, 1) || !place(l.svbi, next, r.stream_output ? 1 : 0) || !place(l.vertices, next, r.input_vertices * nr) ||
      !place(l.urb_header, next, 1) || !place(l.temporary, next, 1) || !place(l.destination_indices, next, r.stream_output ? 1 : 0)) [[unlikely]]
    return {};
  l.total = static_cast<uint16_t>(next);
  return l;
}

Optional<uint32_t> ff_gs_vertex_register(const FfGsLayout& l, uint32_t vertex) {
  if (l.vertex_registers == 0 || vertex >= l.vertices.count / l.vertex_registers) [[unlikely]]
    return {};
  return l.vertices.first + vertex * l.vertex_registers;
}

Optional<uint8_t> ff_gs_output_topology(Generation g, uint8_t input_topology) {
  if (!ff_topology_valid(g, input_topology)) [[unlikely]]
    return {};
  if (g == Generation::Gen6) return input_topology;
  if (input_topology == prim::kQuadList || input_topology == prim::kQuadStrip) return prim::kPolygon;
  if (input_topology == prim::kLineLoop) return prim::kLineStrip;
  return input_topology;
}

uint32_t ff_gs_vertex_write_count(uint32_t vertex_registers) { return urb_block_write_part_count(vertex_registers); }

Optional<FfMessage> ff_gs_vertex_write(Generation g, uint32_t vertex_registers, bool last_vertex, uint32_t part, uint32_t header_dw2) {
  if (g > Generation::Gen6 || vertex_registers == 0) [[unlikely]]
    return {};
  const Optional<UrbWritePart> p = urb_block_write_part(g, vertex_registers, 0, false, part);
  if (!p.has_value()) [[unlikely]]
    return {};
  const bool complete = p.value().last;
  const bool allocate = complete && !last_vertex;
  const Optional<Descriptor> d = legacy_urb_write(g, p.value().mlen, p.value().global_offset, UrbSwizzle::None, allocate, true, complete);
  if (!d.has_value()) [[unlikely]]
    return {};
  FfMessage m;
  m.descriptor = d.value();
  m.eot = complete && last_vertex;
  m.header_dw2 = header_dw2;
  m.first_register = p.value().first;
  m.data_registers = p.value().count;
  return m;
}

Optional<FfGsPolygonGate> ff_gs_polygon_gate(Generation g, uint32_t r0_dw2) {
  if (g != Generation::Gen6) [[unlikely]]
    return {};
  FfGsPolygonGate gate;
  const uint8_t topology = static_cast<uint8_t>(r0_dw2 & 0x1Fu);
  if (topology == prim::kQuadList || topology == prim::kQuadStrip || topology == prim::kPolygon) {
    gate.write_first_two = (r0_dw2 >> 8) & 1u;
    gate.end_on_third = (r0_dw2 >> 9) & 1u;
  }
  return gate;
}

// --- Gen6 stream output -------------------------------------------------------------------------------------------------------------

Optional<SvbiPayload> parse_svbi_payload(ArrayView<const uint32_t> dwords) {
  if (dwords.size() < 5) [[unlikely]]
    return {};
  SvbiPayload s;
  for (uint32_t i = 0; i < 4; ++i) s.svbi[i] = dwords[i];
  s.max_index = dwords[4];
  return s;
}

bool sol_has_room(const SvbiPayload& svbi, uint32_t vertex_count) {
  return svbi.svbi[0] <= svbi.max_index && vertex_count <= svbi.max_index - svbi.svbi[0];
}

Optional<SolIndices> sol_destination_indices(uint32_t svbi0, uint32_t vertex_count, uint8_t topology, ProvokingVertex provoking) {
  if (vertex_count == 0 || vertex_count > 3 || svbi0 > UINT32_MAX - 2u) [[unlikely]]
    return {};
  uint32_t order[3] = {0, 1, 2};
  if (vertex_count == 3 && topology == prim::kTriStripReverse) {
    if (provoking == ProvokingVertex::First) {
      order[1] = 2;
      order[2] = 1;
    } else {
      order[0] = 1;
      order[1] = 0;
    }
  }
  SolIndices s;
  s.count = static_cast<uint8_t>(vertex_count);
  for (uint32_t i = 0; i < vertex_count; ++i) s.index[i] = svbi0 + order[i];
  return s;
}

Optional<PayloadDword> sol_header_source(const SolBinding& b, uint32_t component) {
  if (b.component_count == 0 || b.component_count > 4 || component >= b.component_count) [[unlikely]]
    return {};
  const uint32_t c = b.point_size ? 3u : b.components[component];
  if (c > 3) [[unlikely]]
    return {};
  return PayloadDword{static_cast<uint16_t>(b.slot / 2u), static_cast<uint8_t>((b.slot & 1u) * 4u + c)};
}

Optional<FfMessage> sol_write(Generation g, uint32_t binding, bool last) {
  if (g != Generation::Gen6 || binding >= kBindingTableEntries) [[unlikely]]
    return {};
  LegacyDataPortMessage m;
  m.op = LegacyDataPortOp::StreamedVertexBufferWrite;
  m.binding_table_index = static_cast<uint8_t>(binding);
  m.commit = last;
  const Optional<Descriptor> d = legacy_data_port_descriptor(g, m);
  if (!d.has_value()) [[unlikely]]
    return {};
  FfMessage out;
  out.sfid = enums::kSfidRenderCache;
  out.descriptor = d.value();
  return out;
}

Optional<GsFfSyncSvbi> parse_gs_ff_sync_svbi(ArrayView<const uint32_t> response) {
  if (response.size() < 5) [[unlikely]]
    return {};
  GsFfSyncSvbi s;
  for (uint32_t i = 0; i < 4; ++i) s.svbi[i] = response[i + 1];
  return s;
}

Optional<FfMessage> gs_final_write(Generation g, uint16_t so_primitives) {
  if (g != Generation::Gen6) [[unlikely]]
    return {};
  const Optional<uint32_t> dw2 = urb_ff_header_dw2(g, 0, false, false, so_primitives, true);
  const Optional<Descriptor> d = legacy_urb_write(g, 1, 0, UrbSwizzle::None, false, false, true);
  if (!dw2.has_value() || !d.has_value()) [[unlikely]]
    return {};
  FfMessage m;
  m.descriptor = d.value();
  m.eot = true;
  m.header_dw2 = dw2.value();
  return m;
}

}  // namespace hardware::intel_eu
