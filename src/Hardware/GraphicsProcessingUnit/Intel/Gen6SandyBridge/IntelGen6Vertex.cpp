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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vertex.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Surface.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace vcc = state::x3d_vertex_component_control;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;

// The fetch format and fix-up of each emulated format (11.6): 10-10-10-2 variants through R10G10B10A2_UINT, 3-component 8- and 16-bit
// integers through their 4-component counterparts.
struct Emulation {
  uint16_t format;
  uint8_t components;
  bool integer;
  VertexFixup fixup;
  bool swap;
};
constexpr Emulation kEmulations[] = {
    {0, 0, false, VertexFixup::None, false},                                       // None
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Snorm1010102, false},
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Uscaled1010102, false},
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Sscaled1010102, false},
    {format::kR10g10b10a2Uint, 4, true, VertexFixup::Sint1010102, false},
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Unorm1010102, true},
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Snorm1010102, true},
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Uscaled1010102, true},
    {format::kR10g10b10a2Uint, 4, false, VertexFixup::Sscaled1010102, true},
    {format::kR10g10b10a2Uint, 4, true, VertexFixup::Uint1010102, true},
    {format::kR10g10b10a2Uint, 4, true, VertexFixup::Sint1010102, true},
    {format::kR8g8b8a8Uint, 3, true, VertexFixup::Integer3, false},
    {format::kR8g8b8a8Sint, 3, true, VertexFixup::Integer3, false},
    {format::kR16g16b16a16Uint, 3, true, VertexFixup::Integer3, false},
    {format::kR16g16b16a16Sint, 3, true, VertexFixup::Integer3, false},
};
constexpr uint32_t kEmulationCount = sizeof(kEmulations) / sizeof(kEmulations[0]);

bool ends_with(const char* s, const char* suffix) {
  uint32_t n = 0, m = 0;
  while (s[n] != 0) ++n;
  while (suffix[m] != 0) ++m;
  if (m > n) return false;
  for (uint32_t i = 0; i < m; ++i)
    if (s[n - m + i] != suffix[i]) return false;
  return true;
}

}  // namespace

bool format_components(uint16_t format, uint8_t* components, bool* integer) {
  const format::FormatInfo* info = format_info(format);
  if (info == nullptr || info->name == nullptr || components == nullptr || integer == nullptr) [[unlikely]] return false;
  // The channel part of the name (before the first '_'): each channel letter followed by its bit count.
  uint8_t count = 0;
  for (const char* c = info->name; *c != 0 && *c != '_'; ++c) {
    const char ch = *c;
    const bool channel = ch == 'R' || ch == 'G' || ch == 'B' || ch == 'A' || ch == 'L' || ch == 'I';
    count = static_cast<uint8_t>(count + (channel && uint32_t(c[1] - '0') < 10u));
  }
  if (count == 0 || count > 4) [[unlikely]] return false;
  *components = count;
  *integer = ends_with(info->name, "_UINT") || ends_with(info->name, "_SINT");
  return true;
}

bool vertex_fetch(uint16_t format, EmulatedVertexFormat emulated, VertexFetch* out) {
  if (out == nullptr) [[unlikely]] return false;
  const uint32_t e = static_cast<uint32_t>(emulated);
  if (e >= kEmulationCount) [[unlikely]] return false;
  if (emulated != EmulatedVertexFormat::None) {
    const Emulation& m = kEmulations[e];
    *out = VertexFetch{m.format, m.components, m.integer, m.fixup, m.swap};
    return true;
  }
  const format::FormatInfo* info = format_info(format);
  if (info == nullptr || (info->caps & format::kVertexInput) == 0) [[unlikely]] return false;
  VertexFetch f;
  f.format = format;
  if (!format_components(format, &f.components, &f.integer)) [[unlikely]] return false;
  *out = f;
  return true;
}

// ---------------------------------------------------------------- vertex buffers

uint32_t vertex_buffers_dwords(uint32_t count) { return 1u + 4u * count; }

MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const VertexBuffer> buffers) {
  namespace vb = state::vertex_buffer_state;
  const uint64_t n = buffers.size();
  if (n == 0 || n > PipelineLimits::kVertexBuffers) [[unlikely]] return MemStatus::BadArgument;
  uint64_t seen = 0;
  for (const VertexBuffer& b : buffers) {
    const bool ok = b.index < PipelineLimits::kVertexBuffers && ((seen >> b.index) & 1u) == 0 && b.pitch <= kMaxVertexPitch &&
                    b.address < k4G && b.size <= k4G - b.address && (b.per_instance || b.step_rate == 0);
    if (!ok) [[unlikely]] return MemStatus::BadArgument;
    seen |= uint64_t{1} << b.index;
  }
  const uint32_t dwords = vertex_buffers_dwords(static_cast<uint32_t>(n));
  Packet p = Packet::command(cmd::x3dstate_vertex_buffers::kHeader, dwords);
  uint32_t base = 1;
  for (const VertexBuffer& b : buffers) {
    p.set(vb::kVertexBufferIndex, b.index, base);
    p.set(vb::kBufferAccessType, b.per_instance ? vb::kBufferAccessType_Instancedata : vb::kBufferAccessType_Vertexdata, base);
    p.set(vb::kBufferPitch, b.pitch, base);
    if (b.size == 0) {
      p.set(vb::kNullVertexBuffer, 1, base);
    } else {
      p.set(vb::kBufferStartingAddress, b.address, base);
      p.set(vb::kEndAddress, b.address + b.size - 1u, base);   // inclusive
    }
    p.set(vb::kInstanceDataStepRate, b.step_rate, base);
    base += vb::kDwords;
  }
  return p.emit(w);
}

// ---------------------------------------------------------------- vertex elements

uint32_t vertex_elements_dwords(uint32_t count) { return 1u + 2u * (count == 0 ? 1u : count); }

MemStatus emit_vertex_elements(IntelMemCommandWriter& w, ArrayView<const VertexElement> elements, ArrayView<VertexFetch> fixups) {
  namespace ve = state::vertex_element_state;
  const uint64_t n = elements.size();
  if (n > PipelineLimits::kVertexElements || (!fixups.empty() && fixups.size() != n)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t count = n == 0 ? 1u : static_cast<uint32_t>(n);
  Packet p = Packet::command(cmd::x3dstate_vertex_elements::kHeader, vertex_elements_dwords(static_cast<uint32_t>(n)));
  VertexFetch plans[PipelineLimits::kVertexElements] = {};
  if (n == 0) {
    // No attributes: one valid element storing the constants 0, 0, 0, 1.0.
    p.set(ve::kValid, 1, 1);
    p.set(ve::kSourceElementFormat, format::kR32g32b32a32Float, 1);
    p.set(ve::kComponent0Control, vcc::kStore0, 1);
    p.set(ve::kComponent1Control, vcc::kStore0, 1);
    p.set(ve::kComponent2Control, vcc::kStore0, 1);
    p.set(ve::kComponent3Control, vcc::kStore1Fp, 1);
    return p.emit(w);
  }
  uint32_t i = 0;
  for (const VertexElement& e : elements) {
    const uint32_t base = 1u + 2u * i;
    // The edge flag must be carried by the last element.
    if (e.edge_flag && i + 1u != count) [[unlikely]] return MemStatus::BadArgument;
    if (e.kind == VertexElement::Kind::SystemValues) {
      if (!e.vertex_id && !e.instance_id) [[unlikely]] return MemStatus::BadArgument;
      const bool from_buffer = e.instance_id && e.instance_id_from_buffer;
      if (from_buffer && (e.buffer >= PipelineLimits::kVertexBuffers || e.offset >= kMaxVertexPitch)) [[unlikely]] return MemStatus::BadArgument;
      p.set(ve::kValid, 1, base);
      p.set(ve::kSourceElementFormat, format::kR32g32Uint, base);
      if (from_buffer) {
        p.set(ve::kVertexBufferIndex, e.buffer, base);
        p.set(ve::kSourceElementOffset, e.offset, base);
      }
      p.set(ve::kComponent0Control, e.vertex_id ? vcc::kStoreVid : vcc::kStore0, base);
      p.set(ve::kComponent1Control, from_buffer ? vcc::kStoreSrc : e.instance_id ? vcc::kStoreIid : vcc::kStore0, base);
      p.set(ve::kComponent2Control, vcc::kStore0, base);
      p.set(ve::kComponent3Control, vcc::kStore0, base);
      plans[i] = VertexFetch{format::kR32g32Uint, 0, true, VertexFixup::None, false};
      ++i;
      continue;
    }
    VertexFetch f;
    if (e.buffer >= PipelineLimits::kVertexBuffers || e.offset >= kMaxVertexPitch || !vertex_fetch(e.format, e.emulated, &f)) [[unlikely]]
      return MemStatus::BadArgument;
    const uint32_t one = f.integer ? vcc::kStore1Int : vcc::kStore1Fp;
    // Integer3 fetches four components from memory but the fourth belongs to the next element: w is forced to 1.
    // (w_one: the same for a format whose fourth component is not wanted.)
    const uint32_t fetched = f.fixup == VertexFixup::Integer3 || (e.w_one && f.components > 3) ? 3u : f.components;
    p.set(ve::kVertexBufferIndex, e.buffer, base);
    p.set(ve::kValid, 1, base);
    p.set(ve::kSourceElementFormat, f.format, base);
    p.set(ve::kSourceElementOffset, e.offset, base);
    p.set(ve::kEdgeFlagEnable, e.edge_flag, base);
    p.set(ve::kComponent0Control, fetched > 0 ? vcc::kStoreSrc : vcc::kStore0, base);
    p.set(ve::kComponent1Control, fetched > 1 ? vcc::kStoreSrc : vcc::kStore0, base);
    p.set(ve::kComponent2Control, fetched > 2 ? vcc::kStoreSrc : vcc::kStore0, base);
    p.set(ve::kComponent3Control, fetched > 3 ? vcc::kStoreSrc : one, base);
    plans[i] = f;
    ++i;
  }
  const MemStatus st = p.emit(w);
  if (st == MemStatus::Ok && !fixups.empty())
    for (uint32_t k = 0; k < count; ++k) fixups[k] = plans[k];
  return st;
}

// ---------------------------------------------------------------- index buffer, 3DPRIMITIVE

MemStatus emit_index_buffer(IntelMemCommandWriter& w, const IndexBuffer& b) {
  namespace ib = cmd::x3dstate_index_buffer;
  const uint32_t f = static_cast<uint32_t>(b.format);
  const uint64_t unit = uint64_t{1} << f;
  const bool ok = f <= 2 && b.size != 0 && (b.size & (unit - 1u)) == 0 && (b.address & (unit - 1u)) == 0 && b.address < k4G &&
                  b.size <= k4G - b.address;
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(ib::kHeader, ib::kDwords);
  p.set(ib::kIndexFormat, f);
  p.set(ib::kCutIndexEnable, b.cut_index);
  p.set(ib::kBufferStartingAddress, b.address);
  p.set(ib::kBufferEndingAddress, b.address + b.size - 1u);
  return p.emit(w);
}

MemStatus emit_primitive(IntelMemCommandWriter& w, const Primitive& d, bool gs_active) {
  namespace pr = cmd::x3dprimitive;
  namespace topo = state::x3d_prim_topo_type;
  const bool known = (d.topology >= topo::kPointlist && d.topology <= topo::kLinestripContBf) || d.topology == topo::kTrifanNostipple;
  const bool adjacency = d.topology >= topo::kLinelistAdj && d.topology <= topo::kTristripAdj;
  const bool count_ok = !d.internal_vertex_count || d.vertex_count == 0;
  if (!known || (adjacency && !gs_active) || d.instance_count == 0 || !count_ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(pr::kHeader, pr::kDwords);
  p.set(pr::kPrimitiveTopologyType, d.topology);
  p.set(pr::kVertexAccessType, d.indexed ? pr::kVertexAccessType_Random : pr::kVertexAccessType_Sequential);
  p.set(pr::kInternalVertexCount, d.internal_vertex_count);
  p.set(pr::kVertexCountPerInstance, d.vertex_count);
  p.set(pr::kStartVertexLocation, d.start);
  p.set(pr::kInstanceCount, d.instance_count);
  p.set(pr::kStartInstanceLocation, d.start_instance);
  p.set_signed(pr::kBaseVertexLocation, d.base_vertex);
  return p.emit(w);
}

// ---------------------------------------------------------------- stream output

bool so_surface(const SoBuffer& b, const SoVarying& v, SoSurface* out) {
  constexpr uint16_t kFormats[4] = {format::kR32Float, format::kR32g32Float, format::kR32g32b32Float, format::kR32g32b32a32Float};
  const bool ok = out != nullptr && (b.address & 3u) == 0 && b.address < k4G && (b.size & 3u) == 0 && b.size <= k4G - b.address &&
                  b.stride != 0 && (b.stride & 3u) == 0 && b.stride <= 2048 && v.components >= 1 && v.components <= 4 &&
                  uint64_t{v.offset} + v.components <= b.stride / 4u;
  if (!ok) [[unlikely]] return false;
  // In dwords: n = max(buffer_end - varying_offset - components, 0) + stride; the surface is n * 4 bytes.
  const int64_t room = int64_t{b.size / 4u} - v.offset - v.components;
  const uint64_t n = static_cast<uint64_t>(room > 0 ? room : 0) + b.stride / 4u;
  out->format = kFormats[v.components - 1u];
  out->address = b.address + uint64_t{v.offset} * 4u;
  out->entries = static_cast<uint32_t>(n * 4u / b.stride);
  out->pitch = b.stride;
  return out->address < k4G;
}

MemStatus write_so_surfaces(StateBuffer& state, ArrayView<const SoBuffer> buffers, ArrayView<const SoVarying> varyings,
                            ArrayView<uint32_t> surfaces) {
  if (buffers.empty() || buffers.size() > kMaxSoBuffers || varyings.empty() || varyings.size() > kMaxSoVaryings ||
      surfaces.size() != varyings.size()) [[unlikely]]
    return MemStatus::BadArgument;
  for (const SoVarying& v : varyings) {
    SoSurface s;
    if (v.buffer >= buffers.size() || !so_surface(buffers[v.buffer], v, &s)) [[unlikely]] return MemStatus::BadArgument;
  }
  const uint32_t mark = state.mark();
  uint32_t offsets[kMaxSoVaryings] = {};   // copied out only when every surface was written
  uint32_t i = 0;
  for (const SoVarying& v : varyings) {
    SoSurface s;
    Packet p = Packet::structure(1);
    uint32_t offset = 0;
    MemStatus st = so_surface(buffers[v.buffer], v, &s) ? MemStatus::Ok : MemStatus::BadArgument;
    if (st == MemStatus::Ok) st = buffer_surface(BufferView{s.address, s.entries, s.pitch, s.format}, &p);
    if (st == MemStatus::Ok) st = write_surface(state, p, &offset);
    if (st != MemStatus::Ok) [[unlikely]] {
      state.rollback(mark);
      return st;
    }
    offsets[i++] = offset;
  }
  for (uint32_t k = 0; k < i; ++k) surfaces[k] = offsets[k];
  return MemStatus::Ok;
}

bool so_max_index(ArrayView<const SoBuffer> buffers, uint32_t* max_index) {
  if (max_index == nullptr || buffers.empty() || buffers.size() > kMaxSoBuffers) [[unlikely]] return false;
  uint32_t smallest = 0xFFFFFFFFu;
  for (const SoBuffer& b : buffers) {
    if (b.stride == 0 || (b.stride & 3u) != 0) [[unlikely]] return false;
    const uint32_t vertices = b.size / b.stride;
    smallest = vertices < smallest ? vertices : smallest;
  }
  *max_index = smallest;
  return true;
}

MemStatus emit_svb_indices(IntelMemCommandWriter& w, uint32_t vertex_count, uint32_t max_index) {
  namespace s = cmd::x3dstate_gs_svb_index;
  if (!w.room(kSvbIndexDwords)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = MemStatus::Ok;
  for (uint32_t index = 0; index < 4 && st == MemStatus::Ok; ++index) {
    Packet p = Packet::command(s::kHeader, s::kDwords);
    p.set(s::kIndexNumber, index);
    p.set(s::kStreamedVertexBufferIndex, index == 0 ? vertex_count : 0u);
    p.set(s::kMaximumIndex, index == 0 ? max_index : 0xFFFFFFFFu);
    st = p.emit(w);
  }
  return st;
}

void SoState::record(uint64_t primitives_written, uint32_t vertices_per_primitive) {
  // The hardware drops writes at or beyond the maximum index, so the position never passes it (and the product cannot wrap).
  const uint32_t room = max_index_ > vertices_ ? max_index_ - vertices_ : 0u;
  const uint64_t added = vertices_per_primitive == 0 ? 0u : primitives_written;
  if (vertices_per_primitive != 0 && added > room / vertices_per_primitive) {
    vertices_ = max_index_ > vertices_ ? max_index_ : vertices_;
    return;
  }
  vertices_ += static_cast<uint32_t>(added) * vertices_per_primitive;
}

}  // namespace hardware::intel_gen6
