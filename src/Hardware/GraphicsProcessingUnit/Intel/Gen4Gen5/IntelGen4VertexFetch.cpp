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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4VertexFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"

namespace hardware::intel_gen4 {

namespace {

namespace vc = enums::VertexComponentControl3d;
namespace topo = enums::PrimTopoType3d;

// The capability columns count generations as 1 (965), 2 (G4X), 3 (Ironlake).
uint8_t capability_level(GenIndex gen) { return static_cast<uint8_t>(gen_slot(gen) + 1u); }

const FormatRow* find_format(uint16_t code) {
  for (const FormatRow& row : kFormatTable)
    if (row.code == code) return &row;
  return nullptr;
}

const FormatRow* find_format_named(const char* name) {
  for (const FormatRow& row : kFormatTable) {
    const char* a = row.name;
    const char* b = name;
    while (*a != 0 && *a == *b) {
      ++a;
      ++b;
    }
    if (*a == 0 && *b == 0) return &row;
  }
  return nullptr;
}

// A small fixed-capacity string for composing format names ("R16G16B16_SNORM").
struct Name {
  char text[40] = {};
  uint32_t length = 0;
  void add(const char* s) {
    while (*s != 0 && length + 1 < sizeof(text)) text[length++] = *s++;
    text[length] = 0;
  }
  void add_number(uint32_t n) {
    char digits[4] = {};
    uint32_t count = 0;
    do {
      digits[count++] = static_cast<char>('0' + n % 10);
      n /= 10;
    } while (n != 0 && count < 3);
    while (count != 0 && length + 1 < sizeof(text)) text[length++] = digits[--count];
    text[length] = 0;
  }
};

const char* base_suffix(VertexBase base) {
  switch (base) {
    case VertexBase::Unorm: return "_UNORM";
    case VertexBase::Snorm: return "_SNORM";
    case VertexBase::Uscaled: return "_USCALED";
    case VertexBase::Sscaled: return "_SSCALED";
    case VertexBase::Uint: return "_UINT";
    case VertexBase::Sint: return "_SINT";
    case VertexBase::Float: return "_FLOAT";
  }
  return "";
}

bool topology_valid(uint32_t t) { return (t >= topo::kPointlist && t <= topo::kLinestripContBf) || t == topo::kTrifanNostipple; }

// One VERTEX_ELEMENT_STATE for an attribute stored at VUE dword 4 * index.
bool pack_attribute(GenIndex gen, const VertexAttribute& a, bool edge, uint32_t index, ArrayView<uint32_t> out) {
  if (a.components - 1u >= 4u || a.buffer >= kMaxVertexBuffers || !vertex_format_supported(gen, a.format)) [[unlikely]] return false;
  uint32_t control[4];
  for (uint32_t c = 0; c < 4; ++c) {
    // Present components are stored; missing ones become 0, 0, 0 and 1 (1.0 for float formats, integer 1 otherwise).
    const uint32_t fill = c == 3 ? (a.integer ? vc::kStore1Int : vc::kStore1Fp) : vc::kStore0;
    control[c] = c < a.components ? vc::kStoreSrc : fill;
  }
  if (edge) {
    // The edge flag: component 0 from the source, nothing stored for the others (11.5).
    control[0] = vc::kStoreSrc;
    control[1] = control[2] = control[3] = vc::kNostore;
  }
  namespace f = state::VertexElementState;
  Packer p(out, gen);
  p.set(f::kVertexBufferIndex, a.buffer)
      .flag(f::kValid, true)
      .set(f::kSourceElementFormat, a.format)
      .set(f::kSourceElementOffset, a.offset)
      .set(f::kComponent0Control, control[0])
      .set(f::kComponent1Control, control[1])
      .set(f::kComponent2Control, control[2])
      .set(f::kComponent3Control, control[3])
      .set(f::kDestinationElementOffset, index * 4u);
  return p.ok();
}

}  // namespace

bool vertex_format_supported(GenIndex gen, uint16_t format) {
  const FormatRow* row = find_format(format);
  return row != nullptr && row->vertex != 0 && row->vertex <= capability_level(gen);
}

MemStatus vertex_fetch_format(GenIndex gen, VertexBase base, uint32_t bits, uint32_t components, bool packed_1010102, bool bgra,
                              VertexFormatChoice* out) {
  *out = VertexFormatChoice{};
  const bool integer = base == VertexBase::Uint || base == VertexBase::Sint;
  if (packed_1010102) {
    // 11.5: the 10-10-10-2 variants are fetched as one raw dword; the kernel unpacks, swizzles (BGRA) and converts.
    if (base == VertexBase::Float) [[unlikely]] return MemStatus::Unsupported;
    out->format = format::kR32Uint;
    out->components = 1;
    out->integer = true;
    out->fixup = VertexFixup::Unpack1010102;
    return vertex_format_supported(gen, out->format) ? MemStatus::Ok : MemStatus::Unsupported;
  }
  if (bgra || components - 1u >= 4u || (bits != 8 && bits != 16 && bits != 32)) [[unlikely]] return MemStatus::BadArgument;
  static constexpr const char* kChannels[4] = {"R", "G", "B", "A"};
  Name name;
  for (uint32_t c = 0; c < components; ++c) {
    name.add(kChannels[c]);
    name.add_number(bits);
  }
  name.add(base_suffix(base));
  const FormatRow* row = find_format_named(name.text);
  if (row != nullptr && row->vertex != 0 && row->vertex <= capability_level(gen)) {
    out->format = row->code;
    out->components = static_cast<uint8_t>(components);
    out->integer = integer;
    return MemStatus::Ok;
  }
  if ((integer || (base == VertexBase::Float && bits == 16)) && components == 3 && bits != 32) {
    // Three-component 8- and 16-bit integers and 16-bit floats (the VB column has no R8G8B8_UINT/SINT, R16G16B16_UINT/SINT or
    // R16G16B16_FLOAT on these chips): the four-component form, read one component wider, its W replaced by the element's control.
    Name four;
    for (uint32_t c = 0; c < 4; ++c) {
      four.add(kChannels[c]);
      four.add_number(bits);
    }
    four.add(base_suffix(base));
    const FormatRow* wide = find_format_named(four.text);
    if (wide != nullptr && wide->vertex != 0 && wide->vertex <= capability_level(gen)) {
      out->format = wide->code;
      out->components = 3;   // the fourth component is filled by the element's control, as for any three-component source
      out->integer = integer;
      out->fixup = VertexFixup::Widen3To4;
      return MemStatus::Ok;
    }
  }
  return MemStatus::Unsupported;
}

MemStatus emit_vertex_buffers(GenIndex gen, ArrayView<const VertexBuffer> buffers, IntelMemCommandWriter& w) {
  const uint64_t n = buffers.size();
  if (n == 0 || n > kMaxVertexBuffers) [[unlikely]] return MemStatus::BadArgument;
  uint32_t seen = 0;
  for (const VertexBuffer& b : buffers) {
    if (b.index >= kMaxVertexBuffers || (seen & (1u << b.index)) != 0) [[unlikely]] return MemStatus::BadArgument;
    seen |= 1u << b.index;
    if (b.size == 0 || uint64_t{b.address} + b.size - 1u > 0xFFFFFFFFull) [[unlikely]] return MemStatus::BadArgument;
    if (!b.per_instance && b.step_rate != 0) [[unlikely]] return MemStatus::BadArgument;
  }
  const uint32_t total = 1u + static_cast<uint32_t>(n) * 4u;
  if (!w.room(total)) [[unlikely]] return MemStatus::NoSpace;
  namespace f = state::VertexBufferState;
  uint32_t elements[kMaxVertexBuffers][4] = {};
  uint32_t i = 0;
  for (const VertexBuffer& b : buffers) {
    Packer p(ArrayView<uint32_t>(elements[i]), gen);
    p.set(f::kVertexBufferIndex, b.index)
        .set(f::kBufferAccessType, b.per_instance ? 1u : 0u)
        .set(f::kBufferPitch, b.pitch)
        .address(f::kBufferStartingAddress, b.address)
        .set(f::kInstanceDataStepRate, b.step_rate);
    if (gen == GenIndex::Ironlake) p.address(f::kEndAddress, b.address + b.size - 1u);   // the last valid byte
    else p.set(f::kMaxIndex, 0);                                                         // what the reference writes (open gap)
    if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
    ++i;
  }
  bool ok = w.emit(header_with_length(cmd::StateVertexBuffers3d::kHeader[gen_slot(gen)], total));
  for (uint32_t k = 0; k < n; ++k) ok &= w.emit(ArrayView<const uint32_t>(elements[k]));
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

uint32_t vertex_element_count(const VertexElementsRequest& r) {
  const uint64_t attributes = r.attributes.size();
  const uint64_t base = attributes == 0 && !r.system_values && !r.edge_flag ? 1u : attributes;
  const uint64_t count = base + (r.system_values ? 1u : 0u) + (r.edge_flag ? 1u : 0u);
  return count > 0xFFFFu ? 0xFFFFu : static_cast<uint32_t>(count);
}

MemStatus emit_vertex_elements(GenIndex gen, const VertexElementsRequest& r, IntelMemCommandWriter& w) {
  const uint32_t n = vertex_element_count(r);
  if (n > kMaxVertexElements) [[unlikely]] return MemStatus::BadArgument;
  if (r.system_values && r.system_buffer >= kMaxVertexBuffers) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = 1u + n * 2u;
  if (!w.room(total)) [[unlikely]] return MemStatus::NoSpace;
  namespace f = state::VertexElementState;
  uint32_t elements[kMaxVertexElements][2] = {};
  uint32_t i = 0;
  bool ok = true;
  if (r.attributes.empty() && !r.system_values && !r.edge_flag) {
    // No attribute at all: one element storing (0, 0, 0, 1.0), so the VS still gets a vertex (11.5).
    Packer p(ArrayView<uint32_t>(elements[0]), gen);
    p.set(f::kVertexBufferIndex, 0)
        .flag(f::kValid, true)
        .set(f::kSourceElementFormat, format::kR32g32b32a32Float)
        .set(f::kComponent0Control, vc::kStore0)
        .set(f::kComponent1Control, vc::kStore0)
        .set(f::kComponent2Control, vc::kStore0)
        .set(f::kComponent3Control, vc::kStore1Fp)
        .set(f::kDestinationElementOffset, 0);
    ok &= p.ok();
    i = 1;
  }
  for (const VertexAttribute& a : r.attributes) {
    if (i >= kMaxVertexElements) [[unlikely]] return MemStatus::BadArgument;
    ok &= pack_attribute(gen, a, false, i, ArrayView<uint32_t>(elements[i]));
    ++i;
  }
  if (r.system_values && r.system_from_buffer) {
    const uint8_t vid = r.vertex_id_component, iid = r.instance_id_component;
    // The vertex ID can only be the 32-bit source's one component; the two values cannot share one.
    if ((vid != kNoComponent && vid != 0) || (iid != kNoComponent && iid > 3) || (vid == kNoComponent && iid == kNoComponent) || vid == iid) [[unlikely]]
      return MemStatus::BadArgument;
    uint32_t control[4] = {vc::kStore0, vc::kStore0, vc::kStore0, vc::kStore0};
    if (vid != kNoComponent) control[vid] = vc::kStoreSrc;
    if (iid != kNoComponent) control[iid] = vc::kStoreIid;
    Packer p(ArrayView<uint32_t>(elements[i]), gen);
    p.set(f::kVertexBufferIndex, r.system_buffer)
        .flag(f::kValid, true)
        .set(f::kSourceElementFormat, format::kR32Uint)
        .set(f::kSourceElementOffset, r.system_offset)
        .set(f::kComponent0Control, control[0])
        .set(f::kComponent1Control, control[1])
        .set(f::kComponent2Control, control[2])
        .set(f::kComponent3Control, control[3])
        .set(f::kDestinationElementOffset, i * 4u);
    ok &= p.ok();
    ++i;
  } else if (r.system_values) {
    Packer p(ArrayView<uint32_t>(elements[i]), gen);
    p.set(f::kVertexBufferIndex, r.system_buffer)
        .flag(f::kValid, true)
        .set(f::kSourceElementFormat, format::kR32g32Uint)
        .set(f::kSourceElementOffset, r.system_offset)
        .set(f::kComponent0Control, vc::kStoreSrc)    // base vertex
        .set(f::kComponent1Control, vc::kStoreSrc)    // base instance
        .set(f::kComponent2Control, vc::kStoreVid)
        .set(f::kComponent3Control, vc::kStoreIid)
        .set(f::kDestinationElementOffset, i * 4u);
    ok &= p.ok();
    ++i;
  }
  if (r.edge_flag) {
    if (i >= kMaxVertexElements) [[unlikely]] return MemStatus::BadArgument;
    ok &= pack_attribute(gen, r.edge, true, i, ArrayView<uint32_t>(elements[i]));
    ++i;
  }
  if (!ok || i != n) [[unlikely]] return MemStatus::BadArgument;
  bool emitted = w.emit(header_with_length(cmd::StateVertexElements3d::kHeader[gen_slot(gen)], total));
  for (uint32_t k = 0; k < n; ++k) emitted &= w.emit(ArrayView<const uint32_t>(elements[k]));
  return emitted ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_index_buffer(GenIndex gen, const IndexBuffer& ib, IntelMemCommandWriter& w) {
  const uint32_t bytes = ib.index_bytes;
  if (bytes != 1 && bytes != 2 && bytes != 4) [[unlikely]] return MemStatus::BadArgument;
  if (ib.size < bytes || ib.size % bytes != 0 || ib.address % bytes != 0) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t{ib.address} + ib.size - 1u > 0xFFFFFFFFull) [[unlikely]] return MemStatus::BadArgument;
  namespace f = cmd::StateIndexBuffer3d;
  uint32_t d[3] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  p.set(f::kIndexFormat, bytes / 2u)   // 0 byte, 1 word, 2 dword
      .flag(f::kCutIndexEnable, ib.cut_index)
      .address(f::kBufferStartingAddress, ib.address)
      .address(f::kBufferEndingAddress, ib.address + ib.size - 1u);
  return emit_packed(p, d, 3, w);
}

MemStatus emit_primitive(GenIndex gen, const Primitive& prim, IntelMemCommandWriter& w) {
  if (!topology_valid(prim.topology) || prim.instance_count == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = cmd::Primitive3d;
  uint32_t d[6] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  p.set(f::kPrimitiveTopologyType, prim.topology)
      .set(f::kVertexAccessType, prim.indexed ? 1u : 0u)
      .set(f::kVertexCountPerInstance, prim.vertex_count)
      .set(f::kStartVertexLocation, prim.start)
      .set(f::kInstanceCount, prim.instance_count)
      .set(f::kStartInstanceLocation, prim.start_instance)   // absent on the 965: only 0 is accepted
      .raw(5, static_cast<uint32_t>(prim.base_vertex));
  return emit_packed(p, d, 6, w);
}

PrimitivePlan plan_primitive(DrawMode mode, uint32_t count, bool solid_fill, bool smooth) {
  PrimitivePlan plan;
  const bool shortcut = solid_fill && smooth;
  auto at_least = [&](uint32_t minimum) { return count < minimum ? 0u : count; };
  switch (mode) {
    case DrawMode::Points:
      plan.topology = topo::kPointlist;
      plan.vertex_count = count;
      break;
    case DrawMode::Lines:
      plan.topology = topo::kLinelist;
      plan.vertex_count = count & ~1u;
      break;
    case DrawMode::LineStrip:
      plan.topology = topo::kLinestrip;
      plan.vertex_count = at_least(2);
      break;
    case DrawMode::LineLoop:
      plan.topology = topo::kLineloop;
      plan.vertex_count = at_least(2);
      plan.needs_gs = !smooth;   // the flat-shading fix-up is the GS kernel's
      break;
    case DrawMode::Triangles:
      plan.topology = topo::kTrilist;
      plan.vertex_count = count - count % 3u;
      break;
    case DrawMode::TriangleStrip:
      plan.topology = topo::kTristrip;
      plan.vertex_count = at_least(3);
      break;
    case DrawMode::TriangleFan:
      plan.topology = topo::kTrifan;
      plan.vertex_count = at_least(3);
      break;
    case DrawMode::Quads:
      plan.vertex_count = count & ~3u;
      if (plan.vertex_count == 4 && shortcut) {
        plan.topology = topo::kTrifan;   // a single quad as a fan
      } else {
        plan.topology = topo::kQuadlist;
        plan.needs_gs = true;
      }
      break;
    case DrawMode::QuadStrip:
      plan.vertex_count = count < 4 ? 0u : (count & ~1u);
      if (shortcut) {
        plan.topology = topo::kTristrip;   // same triangles, same provoking vertex with smooth shading
      } else {
        plan.topology = topo::kQuadstrip;
        plan.needs_gs = true;
      }
      break;
    case DrawMode::Polygon:
      plan.topology = topo::kPolygon;
      plan.vertex_count = at_least(3);
      plan.needs_gs = !shortcut;
      break;
    case DrawMode::Rects:
      plan.topology = topo::kRectlist;
      plan.vertex_count = count - count % 3u;
      break;
  }
  if (plan.vertex_count == 0) plan.needs_gs = false;
  return plan;
}

}  // namespace hardware::intel_gen4
