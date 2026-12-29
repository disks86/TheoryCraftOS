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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4KernelCode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"

namespace hardware::intel_gen4 {

namespace e = intel_eu;
using e::Mnemonic;
using e::Operand;
using e::Type;

intel_eu::Generation eu_generation(Group group) {
  if (is_gen4(group)) return e::Generation::Gen4;
  if (is_g4x(group)) return e::Generation::G45;
  return e::Generation::Gen5;
}

intel_eu::DeviceTraits eu_device(Group group) { return e::default_device_traits(eu_generation(group)); }

const char* kernel_status_name(KernelStatus status) {
  switch (status) {
    case KernelStatus::Ok: return "ok";
    case KernelStatus::BadArgument: return "bad argument";
    case KernelStatus::Assembly: return "assembler refused the kernel";
    case KernelStatus::OutOfMemory: return "out of memory";
    case KernelStatus::Unsupported: return "not on this chip";
  }
  return "?";
}

namespace {

using kcode::Code;
using kcode::f;
using kcode::fimm;
using kcode::mrf;
using kcode::ud;
using kcode::udimm;

// --- Setup kernel ------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kPointTopologies = (1u << e::prim::kPointList) | (1u << e::prim::kPointListBf);
constexpr uint32_t kLineTopologies = (1u << e::prim::kLineList) | (1u << e::prim::kLineStrip) | (1u << e::prim::kLineLoop) |
                                     (1u << e::prim::kLineStripCont) | (1u << e::prim::kLineStripBf) | (1u << e::prim::kLineStripContBf);

struct SfRegs {
  e::SfPayload payload;
  uint32_t vertex[3] = {};
  uint16_t inv = 0, x = 0, a10 = 0, a20 = 0, t = 0, tc = 0;
  uint32_t rows = 0;          // attribute rows written (output slots)
  uint32_t total = 0;
};

SfInterpolation slot_mode(const SfKernelDesc& d, uint32_t slot, SfPrimitiveClass prim) {
  if (slot == 2 || slot >= sf_output_slots(d)) return SfInterpolation::Linear;   // the position (z, 1/w) and the unused half of an odd VUE
  const SfInterpolation m = d.slots[slot];
  if (m == SfInterpolation::SpriteCoord && prim != SfPrimitiveClass::Point) return SfInterpolation::Perspective;
  return m;
}

// Step 2 of the kernel: perspective slots multiplied by their vertex's 1/w (r2 DW 2k + 1), in place.
void premultiply(Code& c, const SfKernelDesc& d, const SfRegs& r, SfPrimitiveClass prim, uint32_t vertices) {
  const uint32_t rows = r.rows;
  for (uint32_t i = 0; i < rows; ++i) {
    const bool lo = slot_mode(d, 2 + 2 * i, prim) == SfInterpolation::Perspective ||
                    (prim == SfPrimitiveClass::Point && slot_mode(d, 2 + 2 * i, prim) == SfInterpolation::SpriteCoord);
    const bool hi = slot_mode(d, 3 + 2 * i, prim) == SfInterpolation::Perspective ||
                    (prim == SfPrimitiveClass::Point && slot_mode(d, 3 + 2 * i, prim) == SfInterpolation::SpriteCoord);
    for (uint32_t k = 0; k < vertices; ++k) {
      const uint16_t reg = static_cast<uint16_t>(r.vertex[k] + i);
      const Operand w = kcode::scalar(r.payload.depth_w.first, 2 * k + 1, Type::F);
      if (lo && hi) {
        c.op(Mnemonic::Mul, 8, f(reg, 0), f(reg, 0, 8), w);
      } else {
        if (lo) c.op(Mnemonic::Mul, 4, f(reg, 0), f(reg, 0, 4), w);
        if (hi) c.op(Mnemonic::Mul, 4, f(reg, 16), f(reg, 16, 4), w);
      }
    }
  }
}

// The inverse that scales the gradients: 1 / det (triangles), 1 / (dx0^2 + dy0^2) (lines), 1 / point width (points with sprite slots).
void inverse(Code& c, const SfRegs& r, SfPrimitiveClass prim) {
  const uint16_t s = r.payload.setup.first;
  if (prim == SfPrimitiveClass::Triangle) {
    c.op(Mnemonic::Mov, 8, f(r.x, 0), kcode::scalar(s, 2, Type::F));
  } else if (prim == SfPrimitiveClass::Line) {
    c.op(Mnemonic::Mul, 1, f(r.t, 0), kcode::scalar(s, 3, Type::F), kcode::scalar(s, 3, Type::F));
    c.op(Mnemonic::Mul, 1, f(r.t, 4), kcode::scalar(s, 5, Type::F), kcode::scalar(s, 5, Type::F));
    c.op(Mnemonic::Add, 8, f(r.x, 0), kcode::scalar(r.t, 0, Type::F), kcode::scalar(r.t, 1, Type::F));
  } else {
    c.op(Mnemonic::Mov, 8, f(r.x, 0), kcode::scalar(s, 3, Type::F));
  }
  e::Gen4MathSend m;
  m.message.function = static_cast<uint8_t>(e::enums::kElkMathFunctionInv);
  m.dst = f(r.inv, 0);
  m.src = f(r.x, 0, 8);
  m.base_mrf = 1;
  m.exec_size = 8;
  c.sequence(e::gen4_math_sends(c.device(), m));
}

// The coefficients of one span (n = 8: a whole register, n = 4: the half at byte `at`) of attribute register i into m1 (Cx), m2 (Cy),
// m3 (C0).
void span(Code& c, const SfKernelDesc& d, const SfRegs& r, SfPrimitiveClass prim, uint32_t vertices, uint32_t i, uint8_t n, uint8_t at,
          SfInterpolation mode) {
  const uint16_t s = r.payload.setup.first;
  const uint16_t v0 = static_cast<uint16_t>(r.vertex[0] + i), v1 = static_cast<uint16_t>(r.vertex[1] + i),
                 v2 = static_cast<uint16_t>(r.vertex[2] + i);
  const Operand inv = kcode::scalar(r.inv, 0, Type::F);
  const Operand zero = fimm(0.0f);
  if (mode == SfInterpolation::Flat || prim == SfPrimitiveClass::Point) {
    if (mode == SfInterpolation::SpriteCoord) {
      // Cx = (1/w, 0, 0, 0), Cy = (0, +-1/w, 0, 0), C0 = (0, 0 or 1, 0, 1), each scaled by the vertex's 1/w (the pixel kernel interpolates
      // the coordinate perspective-correct and divides by the interpolated 1/w again).
      const e::SpriteCoefficients sc = e::sf_sprite_coefficients(d.sprite_lower_left);
      const Operand rhw = kcode::scalar(r.payload.depth_w.first, 1, Type::F);
      c.op(Mnemonic::Mov, 4, mrf(1, at, Type::F), zero);
      c.op(Mnemonic::Mov, 4, mrf(2, at, Type::F), zero);
      c.op(Mnemonic::Mul, 1, mrf(1, at, Type::F), inv, rhw);
      Operand neg = inv;
      neg.negate = sc.cy_negative;
      c.op(Mnemonic::Mul, 1, mrf(2, static_cast<uint8_t>(at + 4), Type::F), neg, rhw);
      for (uint32_t k = 0; k < 4; ++k) {
        if (sc.c0[k] == 0) {
          c.op(Mnemonic::Mov, 1, mrf(3, static_cast<uint8_t>(at + 4 * k), Type::F), zero);
        } else {
          c.op(Mnemonic::Mov, 1, mrf(3, static_cast<uint8_t>(at + 4 * k), Type::F), rhw);
        }
      }
      return;
    }
    c.op(Mnemonic::Mov, n, mrf(1, at, Type::F), zero);
    c.op(Mnemonic::Mov, n, mrf(2, at, Type::F), zero);
    c.op(Mnemonic::Mov, n, mrf(3, at, Type::F), f(v0, at, n));
    if (mode == SfInterpolation::Flat && vertices >= 2) {
      // The provoking vertex (r1.1) gives the value.
      c.cmp(8, 1, kcode::scalar(s, 1, Type::UD), udimm(1));
      c.op_pred(Mnemonic::Mov, n, mrf(3, at, Type::F), f(v1, at, n));
      if (vertices == 3) {
        c.cmp(8, 1, kcode::scalar(s, 1, Type::UD), udimm(2));
        c.op_pred(Mnemonic::Mov, n, mrf(3, at, Type::F), f(v2, at, n));
      }
    }
    return;
  }
  Operand nv0 = f(v0, at, n);
  nv0.negate = true;
  c.op(Mnemonic::Add, n, f(r.a10, at), f(v1, at, n), nv0);
  if (prim == SfPrimitiveClass::Line) {
    // Along the line: dA/dx = a10 * dx0 / (dx0^2 + dy0^2), dA/dy = a10 * dy0 / (dx0^2 + dy0^2).
    c.op(Mnemonic::Mul, n, f(r.t, at), f(r.a10, at, n), kcode::scalar(s, 3, Type::F));
    c.op(Mnemonic::Mul, n, mrf(1, at, Type::F), f(r.t, at, n), inv);
    c.op(Mnemonic::Mul, n, f(r.t, at), f(r.a10, at, n), kcode::scalar(s, 5, Type::F));
    c.op(Mnemonic::Mul, n, mrf(2, at, Type::F), f(r.t, at, n), inv);
  } else {
    c.op(Mnemonic::Add, n, f(r.a20, at), f(v2, at, n), nv0);
    Operand ntc = f(r.tc, at, n);
    ntc.negate = true;
    // Cx = (a10 * dy2 - a20 * dy0) / det
    c.op(Mnemonic::Mul, n, f(r.t, at), f(r.a10, at, n), kcode::scalar(s, 6, Type::F));
    c.op(Mnemonic::Mul, n, f(r.tc, at), f(r.a20, at, n), kcode::scalar(s, 5, Type::F));
    c.op(Mnemonic::Add, n, f(r.t, at), f(r.t, at, n), ntc);
    c.op(Mnemonic::Mul, n, mrf(1, at, Type::F), f(r.t, at, n), inv);
    // Cy = (a20 * dx0 - a10 * dx2) / det
    c.op(Mnemonic::Mul, n, f(r.t, at), f(r.a20, at, n), kcode::scalar(s, 3, Type::F));
    c.op(Mnemonic::Mul, n, f(r.tc, at), f(r.a10, at, n), kcode::scalar(s, 4, Type::F));
    c.op(Mnemonic::Add, n, f(r.t, at), f(r.t, at, n), ntc);
    c.op(Mnemonic::Mul, n, mrf(2, at, Type::F), f(r.t, at, n), inv);
  }
  c.op(Mnemonic::Mov, n, mrf(3, at, Type::F), f(v0, at, n));
}

bool needs_inverse(const SfKernelDesc& d, SfPrimitiveClass prim) {
  if (prim != SfPrimitiveClass::Point) return true;
  for (uint32_t slot = 3; slot < sf_output_slots(d); ++slot)
    if (d.slots[slot] == SfInterpolation::SpriteCoord) return true;
  return false;
}

// One primitive class: premultiply, inverse, then the plane equations and their URB writes; ends the thread.
void sf_section(Code& c, const SfKernelDesc& d, const SfRegs& r, SfPrimitiveClass prim) {
  const uint32_t vertices = prim == SfPrimitiveClass::Point ? 1u : (prim == SfPrimitiveClass::Line ? 2u : 3u);
  premultiply(c, d, r, prim, vertices);
  if (needs_inverse(d, prim)) inverse(c, r, prim);
  const uint32_t rows = r.rows;
  for (uint32_t i = 0; i < rows; ++i) {
    const SfInterpolation lo = slot_mode(d, 2 + 2 * i, prim), hi = slot_mode(d, 3 + 2 * i, prim);
    if (lo == hi && lo != SfInterpolation::SpriteCoord) {
      span(c, d, r, prim, vertices, i, 8, 0, lo);
    } else {
      span(c, d, r, prim, vertices, i, 4, 0, lo);
      span(c, d, r, prim, vertices, i, 4, 16, hi);
    }
    const Optional<e::FfMessage> m = e::sf_attribute_write(c.device().generation, i, i + 1 == rows);
    c.ff_send(m, kcode::reg(0), e::null_operand(Type::UW));
  }
}

}  // namespace

KernelStatus build_sf_kernel(allocators::IAllocator& allocator, Group group, const SfKernelDesc& desc, IntelGen4FfKernel& out) {
  const uint32_t out_slots = sf_output_slots(desc);
  if (desc.vue_slots < 3 || desc.vue_slots > kSfMaxVueSlots || out_slots < 3 || out_slots > kSfMaxVueSlots) [[unlikely]]
    return KernelStatus::BadArgument;
  bool remap = out_slots > desc.vue_slots;
  for (uint32_t slot = 0; slot < kSfMaxVueSlots; ++slot) {
    if (static_cast<uint8_t>(desc.slots[slot]) > static_cast<uint8_t>(SfInterpolation::SpriteCoord)) [[unlikely]] return KernelStatus::BadArgument;
    const uint32_t src = desc.source[slot];
    if (src == 0 || slot >= out_slots) continue;
    if (slot < 3 || src < 3 || src >= desc.vue_slots) [[unlikely]] return KernelStatus::BadArgument;
    remap |= src != slot;
  }
  const e::DeviceTraits device = eu_device(group);
  const e::SfPrimitive layout = desc.primitive == SfPrimitiveClass::Point ? e::SfPrimitive::Point
                                : desc.primitive == SfPrimitiveClass::Line ? e::SfPrimitive::Line
                                                                            : e::SfPrimitive::Triangle;
  const Optional<e::SfPayload> payload = e::sf_payload(device.generation, layout, desc.vue_slots);
  if (!payload.has_value()) [[unlikely]] return KernelStatus::BadArgument;
  SfRegs r;
  r.payload = payload.value();
  const uint32_t vertices = layout == e::SfPrimitive::Point ? 1u : (layout == e::SfPrimitive::Line ? 2u : 3u);
  for (uint32_t k = 0; k < 3; ++k) {
    const Optional<uint32_t> v = e::sf_vertex_register(r.payload, k < vertices ? k : 0);
    if (!v.has_value()) [[unlikely]] return KernelStatus::BadArgument;
    r.vertex[k] = v.value();
  }
  uint16_t next = r.payload.total;
  r.inv = next++;
  r.x = next++;
  r.a10 = next++;
  r.a20 = next++;
  r.t = next++;
  r.tc = next++;
  r.rows = (out_slots + 1) / 2 - 1;
  // A remapped VUE is gathered into a staging copy per vertex, which the plane equations then read.
  uint32_t staging[3] = {};
  if (remap) {
    for (uint32_t k = 0; k < vertices; ++k) {
      staging[k] = next;
      next = static_cast<uint16_t>(next + r.rows);
    }
  }
  r.total = next;
  if (r.total > 128) [[unlikely]] return KernelStatus::BadArgument;

  e::KernelBuilder builder(allocator, device);
  Code c(builder);
  // Step 1: z and 1/w into the position slot of each vertex.
  for (uint32_t k = 0; k < vertices; ++k) {
    const Optional<e::SfDepthCopy> copy = e::sf_depth_copy(r.payload, k);
    if (!copy.has_value()) [[unlikely]] return KernelStatus::BadArgument;
    c.op(Mnemonic::Mov, 1, kcode::dword_dst(copy.value().z_to, Type::F), kcode::dword_src(copy.value().z_from, Type::F));
    c.op(Mnemonic::Mov, 1, kcode::dword_dst(copy.value().w_to, Type::F), kcode::dword_src(copy.value().w_from, Type::F));
  }
  if (remap) {
    // Output slot s from VUE slot source[s] (the position from slot 2), half a register each; a missing upper half is zero.
    for (uint32_t k = 0; k < vertices; ++k) {
      for (uint32_t slot = 2; slot < 2 + 2 * r.rows; ++slot) {
        const uint16_t to = static_cast<uint16_t>(staging[k] + (slot - 2) / 2);
        const uint8_t to_at = static_cast<uint8_t>(((slot - 2) & 1u) * 16);
        const uint32_t src = slot == 2 ? 2u : (desc.source[slot] ? desc.source[slot] : slot);
        if (slot >= out_slots || src >= desc.vue_slots) {
          c.op(Mnemonic::Mov, 4, f(to, to_at), fimm(0.0f));
          continue;
        }
        const uint16_t from = static_cast<uint16_t>(r.vertex[k] + (src - 2) / 2);
        c.op(Mnemonic::Mov, 4, f(to, to_at), f(from, static_cast<uint8_t>(((src - 2) & 1u) * 16), 4));
      }
    }
    for (uint32_t k = 0; k < 3; ++k) r.vertex[k] = staging[k < vertices ? k : 0];
  }
  if (desc.primitive != SfPrimitiveClass::Any) {
    sf_section(c, desc, r, desc.primitive);
  } else {
    // The class from r1.0's topology: 1 << topology tested against the point and line sets.
    const e::Label line = c.label(), point = c.label();
    const uint16_t s = r.payload.setup.first;
    c.op(Mnemonic::Mov, 1, ud(r.t, 0), udimm(1));   // (source 0 cannot be an immediate)
    c.op(Mnemonic::Shl, 1, ud(r.t, 0), kcode::scalar(r.t, 0, Type::UD), kcode::scalar(s, 0, Type::UD));
    c.test(1, kcode::scalar(r.t, 0, Type::UD), udimm(kPointTopologies));
    c.jump_if(point);
    c.test(1, kcode::scalar(r.t, 0, Type::UD), udimm(kLineTopologies));
    c.jump_if(line);
    sf_section(c, desc, r, SfPrimitiveClass::Triangle);
    c.bind(line);
    sf_section(c, desc, r, SfPrimitiveClass::Line);
    c.bind(point);
    sf_section(c, desc, r, SfPrimitiveClass::Point);
  }
  const KernelStatus status = c.assemble(out.code);
  if (status != KernelStatus::Ok) [[unlikely]] return status;
  out.grf_registers = r.total;
  out.vertex_read_length = r.payload.vertex_registers;
  out.output_vertices = 0;
  out.attribute_rows = r.rows;
  return KernelStatus::Ok;
}

// --- Geometry decomposition kernel ---------------------------------------------------------------------------------------------------

GsOrder gs_output_order(const GsKernelDesc& desc) {
  GsOrder o;
  const bool first = desc.first_vertex_convention;
  const auto set = [&o](std::initializer_list<uint8_t> v) {
    o.count = 0;
    for (uint8_t x : v) o.vertex[o.count++] = x;
  };
  switch (desc.kind) {
    case GsDecomposition::Quads:
      // Outline 0 1 2 3; provoking vertex 3 (last) or 0 (first).
      o.input_vertices = 4;
      if (first) set({0, 1, 2, 0, 2, 3});
      else set({0, 1, 3, 1, 2, 3});
      break;
    case GsDecomposition::QuadStrip:
      // Outline 0 1 3 2; provoking vertex 3 (last) or 0 (first).
      o.input_vertices = 4;
      if (first) set({0, 1, 3, 0, 3, 2});
      else set({0, 1, 3, 2, 0, 3});
      break;
    case GsDecomposition::PolygonFlat:
      // A fan triangle (p0, pi, pi+1); the polygon's provoking vertex is p0 in both conventions.
      o.input_vertices = 3;
      if (first) set({0, 1, 2});
      else set({1, 2, 0});
      break;
    case GsDecomposition::LineLoop:
      o.input_vertices = 2;
      o.per_primitive = 2;
      o.topology = e::prim::kLineStrip;
      set({0, 1});
      break;
  }
  return o;
}

KernelStatus build_gs_kernel(allocators::IAllocator& allocator, Group group, const GsKernelDesc& desc, IntelGen4FfKernel& out) {
  if (desc.vue_slots == 0 || desc.vue_slots > 28 || static_cast<uint8_t>(desc.kind) > static_cast<uint8_t>(GsDecomposition::LineLoop))
      [[unlikely]]
    return KernelStatus::BadArgument;
  const e::DeviceTraits device = eu_device(group);
  const e::Generation g = device.generation;
  const GsOrder order = gs_output_order(desc);
  e::FfGsLayoutRequest req;
  req.vue_slots = static_cast<uint8_t>(desc.vue_slots);
  req.input_vertices = order.input_vertices;
  const Optional<e::FfGsLayout> layout = e::ff_gs_layout(g, req);
  if (!layout.has_value()) [[unlikely]] return KernelStatus::BadArgument;
  const e::FfGsLayout& l = layout.value();
  const uint16_t header = l.urb_header.first, temp = l.temporary.first;

  e::KernelBuilder builder(allocator, device);
  Code c(builder);
  c.op(Mnemonic::Mov, 8, ud(header, 0), kcode::reg(0));
  if (e::ff_gs_needs_ff_sync(g)) {
    // Header DW1 = the primitives this thread writes; the response's DW0 is the first output handle.
    c.op(Mnemonic::Mov, 1, ud(header, 4), udimm(static_cast<uint32_t>(order.count / order.per_primitive)));
    e::FfMessage sync;
    const Optional<e::Descriptor> d = e::ff_sync_descriptor(g);
    if (!d.has_value()) [[unlikely]] return KernelStatus::Assembly;
    sync.descriptor = d.value();
    c.ff_send(sync, kcode::reg(header), kcode::reg(temp));
    c.op(Mnemonic::Mov, 1, ud(header, 0), kcode::scalar(temp, 0, Type::UD));
  }
  for (uint32_t k = 0; k < order.count; ++k) {
    const uint32_t position = k % order.per_primitive;
    const bool start = position == 0, end = position + 1 == order.per_primitive;
    const Optional<uint32_t> dw2 = e::urb_ff_header_dw2(g, order.topology, start, end, 0, false);
    const Optional<uint32_t> base = e::ff_gs_vertex_register(l, order.vertex[k]);
    if (!dw2.has_value() || !base.has_value()) [[unlikely]] return KernelStatus::BadArgument;
    c.op(Mnemonic::Mov, 1, ud(header, 8), udimm(dw2.value()));
    const bool last = k + 1 == order.count;
    const uint32_t parts = e::ff_gs_vertex_write_count(l.vertex_registers);
    for (uint32_t p = 0; p < parts; ++p) {
      const Optional<e::FfMessage> m = e::ff_gs_vertex_write(g, l.vertex_registers, last, p, dw2.value());
      if (!m.has_value()) [[unlikely]] return KernelStatus::BadArgument;
      for (uint32_t j = 0; j < m.value().data_registers; ++j)
        c.op(Mnemonic::Mov, 8, mrf(static_cast<uint16_t>(1 + j), 0, Type::UD),
             kcode::reg(static_cast<uint16_t>(base.value() + m.value().first_register + j)));
      const bool allocate = m.value().descriptor.rlen != 0;
      c.ff_send(m, kcode::reg(header), allocate ? kcode::reg(temp) : e::null_operand(Type::UW));
      if (allocate) c.op(Mnemonic::Mov, 1, ud(header, 0), kcode::scalar(temp, 0, Type::UD));
    }
  }
  const KernelStatus status = c.assemble(out.code);
  if (status != KernelStatus::Ok) [[unlikely]] return status;
  out.grf_registers = l.total;
  out.vertex_read_length = l.vertex_registers;
  out.output_vertices = order.count;
  return KernelStatus::Ok;
}

}  // namespace hardware::intel_gen4
