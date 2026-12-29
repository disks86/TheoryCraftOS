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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4ClipKernel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4KernelCode.hpp"

namespace hardware::intel_gen4 {

namespace e = intel_eu;
using e::Mnemonic;
using e::Operand;
using e::Type;
using kcode::Code;

uint32_t clip_provoking_vertex(const ClipKernelDesc& desc) {
  if (desc.primitive == e::ClipPrimitive::Point || desc.first_vertex_convention) return 0;
  return desc.primitive == e::ClipPrimitive::Line ? 1u : 2u;
}

namespace {
uint32_t planes_of(const ClipKernelDesc& d) { return e::kClipFixedPlanes + d.user_planes; }
uint32_t inputs_of(const ClipKernelDesc& d) { return e::clip_input_vertices(d.primitive); }
}  // namespace

uint32_t clip_pool_vertices(const ClipKernelDesc& desc) {
  const uint32_t per_plane = desc.primitive == e::ClipPrimitive::Triangle ? 2u : (desc.primitive == e::ClipPrimitive::Line ? 1u : 0u);
  return inputs_of(desc) + per_plane * planes_of(desc);
}

uint32_t clip_constant_registers(const ClipKernelDesc& desc) {
  return desc.user_planes ? e::clip_plane_registers(desc.user_planes) : 0u;
}

namespace {

constexpr uint32_t kListRegisters = 3;   // up to 24 entries; a polygon has at most 3 + planes (17) vertices

// Scalars: S.0 plane mask, S.1 vertices in, S.2 vertices out, S.3 loop index, S.4 input list address, S.5 output list address, S.6 next
// free pool address, S.7 previous vertex; Q.0 current vertex, Q.1 previous distance, Q.2 current distance, Q.3 t, Q.4 new vertex,
// Q.5 and Q.7 temporaries, Q.6 the emission index.
struct Regs {
  uint32_t nr = 0;           // registers per vertex
  uint16_t planes = 0;       // first plane register (user planes only)
  uint16_t pool = 0;         // first pool register: the input vertices, then the created ones
  uint16_t header = 0, response = 0, s = 0, q = 0, pos = 0, r1 = 0, r2 = 0, x = 0, inv = 0, list_a = 0, list_b = 0;
  uint32_t total = 0;
};

class ClipCode {
 public:
  ClipCode(Code& c, const ClipKernelDesc& d, const Regs& r, e::Generation g) : c_(c), d_(d), r_(r), g_(g) {}

  Operand S(uint32_t i, Type t = Type::UD) const { return kcode::scalar(r_.s, i, t); }
  Operand Sd(uint32_t i, Type t = Type::UD) const { return e::grf_dst(r_.s, static_cast<uint8_t>(4 * i), t); }
  Operand Q(uint32_t i, Type t = Type::UD) const { return kcode::scalar(r_.q, i, t); }
  Operand Qd(uint32_t i, Type t = Type::UD) const { return e::grf_dst(r_.q, static_cast<uint8_t>(4 * i), t); }

  void set_a0(const Operand& address) {
    Operand w = address;
    w.type = Type::UW;
    c_.op(Mnemonic::Mov, 1, kcode::a0_dst(), w);
  }
  // Q.5 = list + 4 * index (byte address of a list entry).
  void entry_address(const Operand& list, const Operand& index) {
    c_.op(Mnemonic::Shl, 1, Qd(5), index, kcode::udimm(2));
    c_.op(Mnemonic::Add, 1, Qd(5), Q(5), list);
  }
  void read_entry(const Operand& list, const Operand& index, const Operand& dst) {
    entry_address(list, index);
    set_a0(Q(5));
    c_.op(Mnemonic::Mov, 1, dst, kcode::ind_src(0, Type::UD, 1));
  }
  // out[S.2++] = vertex
  void append(const Operand& vertex) {
    entry_address(S(5), S(2));
    set_a0(Q(5));
    c_.op(Mnemonic::Mov, 1, kcode::ind_dst(0, Type::UD), vertex);
    c_.op(Mnemonic::Add, 1, Sd(2), S(2), kcode::udimm(1));
  }

  // The signed distance of the vertex at `vertex` to plane p, into `out` (inside when >= 0).
  void distance(const Operand& vertex, uint32_t p, const Operand& out) {
    set_a0(vertex);
    c_.op(Mnemonic::Mov, 4, kcode::f(r_.pos, 0), kcode::ind_src(32, Type::F, 4));   // row 1, DW0-3: the clip-space position
    const Operand pos_w = kcode::scalar(r_.pos, 3, Type::F);
    if (p < e::kClipFixedPlanes) {
      const uint32_t coordinate = p < 2 ? 2u : (p < 4 ? 1u : 0u);
      const bool negative = (p & 1u) == 0;   // the "<= w" planes: w - c
      Operand coord = kcode::scalar(r_.pos, coordinate, Type::F);
      coord.negate = negative;
      if (p == 1 && d_.d3d_depth) {
        c_.op(Mnemonic::Mov, 1, out, coord);
      } else {
        c_.op(Mnemonic::Add, 1, out, pos_w, coord);
      }
      return;
    }
    const uint32_t plane = p;   // 6 + k: the fixed planes come first in the pushed block
    const uint16_t reg = static_cast<uint16_t>(r_.planes + plane / 2);
    const uint8_t at = static_cast<uint8_t>((plane & 1u) * 16);
    c_.op(Mnemonic::Mul, 4, kcode::f(r_.r1, 0), kcode::f(r_.pos, 0, 4), kcode::f(reg, at, 4));
    c_.op(Mnemonic::Add, 1, out, kcode::scalar(r_.r1, 0, Type::F), kcode::scalar(r_.r1, 1, Type::F));
    c_.op(Mnemonic::Add, 1, out, out_src(out), kcode::scalar(r_.r1, 2, Type::F));
    c_.op(Mnemonic::Add, 1, out, out_src(out), kcode::scalar(r_.r1, 3, Type::F));
  }
  static Operand out_src(const Operand& dst) { return e::grf(dst.nr, dst.subnr, dst.type, e::kScalarRegion); }

  // 1 / (the scalar `value`) into inv.0 through the math shared function.
  void reciprocal(const Operand& value) {
    c_.op(Mnemonic::Mov, 8, kcode::f(r_.x, 0), value);
    e::Gen4MathSend m;
    m.message.function = static_cast<uint8_t>(e::enums::kElkMathFunctionInv);
    m.dst = kcode::f(r_.inv, 0);
    m.src = kcode::f(r_.x, 0, 8);
    m.base_mrf = 1;
    m.exec_size = 8;
    c_.sequence(e::gen4_math_sends(c_.device(), m));
  }

  // A new vertex on the edge from S.7 (distance Q.1) to Q.0 (distance Q.2); its address in Q.4.
  void intersect() {
    Operand dc = Q(2, Type::F);
    dc.negate = true;
    c_.op(Mnemonic::Add, 1, Qd(3, Type::F), Q(1, Type::F), dc);   // d0 - d1
    reciprocal(Q(3, Type::F));
    c_.op(Mnemonic::Mul, 1, Qd(3, Type::F), Q(1, Type::F), kcode::scalar(r_.inv, 0, Type::F));   // t
    c_.op(Mnemonic::Mov, 1, Qd(4), S(6));
    c_.op(Mnemonic::Add, 1, Sd(6), S(6), kcode::udimm(32 * r_.nr));
    for (uint32_t j = 1; j < r_.nr; ++j) {
      const int16_t at = static_cast<int16_t>(32 * j);
      set_a0(S(7));
      c_.op(Mnemonic::Mov, 8, kcode::f(r_.r1, 0), kcode::ind_src(at, Type::F, 8));
      set_a0(Q(0));
      c_.op(Mnemonic::Mov, 8, kcode::f(r_.r2, 0), kcode::ind_src(at, Type::F, 8));
      Operand n1 = kcode::f(r_.r1, 0, 8);
      n1.negate = true;
      c_.op(Mnemonic::Add, 8, kcode::f(r_.r2, 0), kcode::f(r_.r2, 0, 8), n1);
      c_.op(Mnemonic::Mul, 8, kcode::f(r_.r2, 0), kcode::f(r_.r2, 0, 8), Q(3, Type::F));
      c_.op(Mnemonic::Add, 8, kcode::f(r_.r2, 0), kcode::f(r_.r2, 0, 8), kcode::f(r_.r1, 0, 8));
      if (j == 1) c_.op(Mnemonic::Mov, 4, kcode::f(r_.pos, 0), kcode::f(r_.r2, 0, 4));   // the new position
      set_a0(Q(4));
      c_.op(Mnemonic::Mov, 8, kcode::ind_dst(at, Type::F), kcode::f(r_.r2, 0, 8));
    }
    // Row 0: the first vertex's header, the NDC position of the new one.
    set_a0(S(7));
    c_.op(Mnemonic::Mov, 8, kcode::ud(r_.r1, 0), kcode::ind_src(0, Type::UD, 8));
    if (g_ == e::Generation::Gen4) c_.op(Mnemonic::And, 1, kcode::ud(r_.r1, 12), kcode::scalar(r_.r1, 3, Type::UD), kcode::udimm(~0x40u));
    reciprocal(kcode::scalar(r_.pos, 3, Type::F));
    c_.op(Mnemonic::Mul, 4, kcode::f(r_.r1, 16), kcode::f(r_.pos, 0, 4), kcode::scalar(r_.inv, 0, Type::F));
    c_.op(Mnemonic::Mov, 1, kcode::f(r_.r1, 28), kcode::scalar(r_.inv, 0, Type::F));
    set_a0(Q(4));
    c_.op(Mnemonic::Mov, 8, kcode::ind_dst(0, Type::UD), kcode::ud(r_.r1, 0, 8));
  }

  // Skip plane p unless its mask bit is set.
  void skip_unless_masked(uint32_t p, e::Label skip) {
    c_.test(1, S(0), kcode::udimm(1u << p));
    c_.jump_if(skip, true);
  }
  // f0 = (value >= 0)
  void inside(const Operand& value) { c_.cmp(1, kcode::kGe, value, kcode::fimm(0.0f)); }

  // Ironlake: FF_SYNC once before the first URB message of the path; the first handle into the header.
  void ff_sync() {
    if (!e::clip_needs_ff_sync(g_)) return;
    e::FfMessage sync;
    const Optional<e::Descriptor> d = e::ff_sync_descriptor(g_);
    if (!d.has_value()) [[unlikely]] {
      c_.sequence({});
      return;
    }
    sync.descriptor = d.value();
    c_.ff_send(sync, kcode::reg(r_.header), kcode::reg(r_.response));
    c_.op(Mnemonic::Mov, 1, kcode::ud(r_.header, 0), kcode::scalar(r_.response, 0, Type::UD));
  }
  void empty_end() {
    ff_sync();
    c_.ff_send(e::clip_empty_end(g_), kcode::reg(r_.header), e::null_operand(Type::UW));
  }
  // One output vertex at the address in `vertex`: its rows into m1.., header DW2 already set; `last` ends the thread.
  void write_vertex(const Operand& vertex, bool last) {
    set_a0(vertex);
    for (uint32_t j = 0; j < r_.nr; ++j)
      c_.op(Mnemonic::Mov, 8, kcode::mrf(static_cast<uint16_t>(1 + j), 0, Type::UD), kcode::ind_src(static_cast<int16_t>(32 * j), Type::UD, 8));
    c_.ff_send(e::clip_vertex_write(g_, static_cast<uint8_t>(r_.nr), last, 0), kcode::reg(r_.header),
               last ? e::null_operand(Type::UW) : kcode::reg(r_.response));
    if (!last) c_.op(Mnemonic::Mov, 1, kcode::ud(r_.header, 0), kcode::scalar(r_.response, 0, Type::UD));
  }
  void set_dw2(uint8_t topology, bool start, bool end) {
    const Optional<uint32_t> v = e::urb_ff_header_dw2(g_, topology, start, end, 0, false);
    if (!v.has_value()) [[unlikely]] {
      c_.sequence({});
      return;
    }
    c_.op(Mnemonic::Mov, 1, kcode::ud(r_.header, 8), kcode::udimm(v.value()));
  }

  Code& c_;
  const ClipKernelDesc& d_;
  const Regs& r_;
  e::Generation g_;
};

void triangles(ClipCode& k, const Regs& r, uint32_t planes, e::Label kill) {
  Code& c = k.c_;
  // Lists: A holds the three input vertices.
  for (uint32_t v = 0; v < 3; ++v)
    c.op(Mnemonic::Mov, 1, kcode::ud(r.list_a, static_cast<uint8_t>(4 * v)), kcode::udimm(32u * (r.pool + v * r.nr)));
  c.op(Mnemonic::Mov, 1, k.Sd(1), kcode::udimm(3));
  c.op(Mnemonic::Mov, 1, k.Sd(4), kcode::udimm(32u * r.list_a));
  c.op(Mnemonic::Mov, 1, k.Sd(5), kcode::udimm(32u * r.list_b));
  c.op(Mnemonic::Mov, 1, k.Sd(6), kcode::udimm(32u * (r.pool + 3 * r.nr)));
  for (uint32_t p = 0; p < planes; ++p) {
    const e::Label skip = c.label(), loop = c.label(), prev_out = c.label(), cur_out = c.label(), next = c.label();
    k.skip_unless_masked(p, skip);
    c.op(Mnemonic::Mov, 1, k.Sd(2), kcode::udimm(0));
    c.op(Mnemonic::Add, 1, k.Qd(7), k.S(1), kcode::dimm(-1));
    k.read_entry(k.S(4), k.Q(7), k.Sd(7));
    k.distance(k.S(7), p, k.Qd(1, Type::F));
    c.op(Mnemonic::Mov, 1, k.Sd(3), kcode::udimm(0));
    c.bind(loop);
    k.read_entry(k.S(4), k.S(3), k.Qd(0));
    k.distance(k.Q(0), p, k.Qd(2, Type::F));
    k.inside(k.Q(1, Type::F));
    c.jump_if(prev_out, true);
    k.inside(k.Q(2, Type::F));
    c.jump_if(cur_out, true);
    k.append(k.Q(0));                 // in, in
    c.jump(next);
    c.bind(cur_out);                  // in, out
    k.intersect();
    k.append(k.Q(4));
    c.jump(next);
    c.bind(prev_out);
    k.inside(k.Q(2, Type::F));
    c.jump_if(next, true);            // out, out
    k.intersect();                    // out, in
    k.append(k.Q(4));
    k.append(k.Q(0));
    c.bind(next);
    c.op(Mnemonic::Mov, 1, k.Sd(7), k.Q(0));
    c.op(Mnemonic::Mov, 1, k.Qd(1, Type::F), k.Q(2, Type::F));
    c.op(Mnemonic::Add, 1, k.Sd(3), k.S(3), kcode::udimm(1));
    c.cmp(1, kcode::kL, k.S(3), k.S(1));
    c.jump_if(loop);
    // The output list becomes the input.
    c.op(Mnemonic::Mov, 1, k.Sd(1), k.S(2));
    c.op(Mnemonic::Mov, 1, k.Qd(7), k.S(4));
    c.op(Mnemonic::Mov, 1, k.Sd(4), k.S(5));
    c.op(Mnemonic::Mov, 1, k.Sd(5), k.Q(7));
    c.cmp(1, kcode::kL, k.S(1), kcode::udimm(3));
    c.jump_if(kill);
    c.bind(skip);
  }
  // The fan: vertex Q.6 of S.1.
  k.ff_sync();
  const e::Label emit = c.label(), last = c.label();
  c.op(Mnemonic::Mov, 1, k.Qd(6), kcode::udimm(0));
  c.bind(emit);
  k.read_entry(k.S(4), k.Q(6), k.Qd(0));
  c.op(Mnemonic::Mov, 1, kcode::ud(r.header, 8), kcode::udimm(uint32_t(e::prim::kTriFan) << 2));
  c.cmp(1, kcode::kZ, k.Q(6), kcode::udimm(0));
  c.op_pred(Mnemonic::Or, 1, kcode::ud(r.header, 8), kcode::scalar(r.header, 2, Type::UD), kcode::udimm(2));
  c.op(Mnemonic::Add, 1, k.Qd(7), k.Q(6), kcode::udimm(1));
  c.cmp(1, kcode::kZ, k.Q(7), k.S(1));
  c.op_pred(Mnemonic::Or, 1, kcode::ud(r.header, 8), kcode::scalar(r.header, 2, Type::UD), kcode::udimm(1));
  c.jump_if(last);
  k.write_vertex(k.Q(0), false);
  c.op(Mnemonic::Add, 1, k.Qd(6), k.Q(6), kcode::udimm(1));
  c.jump(emit);
  c.bind(last);
  k.write_vertex(k.Q(0), true);
}

void lines(ClipCode& k, const Regs& r, uint32_t planes, e::Label kill) {
  Code& c = k.c_;
  // S.7 = endpoint A, Q.0 = endpoint B.
  c.op(Mnemonic::Mov, 1, k.Sd(7), kcode::udimm(32u * r.pool));
  c.op(Mnemonic::Mov, 1, k.Qd(0), kcode::udimm(32u * (r.pool + r.nr)));
  c.op(Mnemonic::Mov, 1, k.Sd(6), kcode::udimm(32u * (r.pool + 2 * r.nr)));
  for (uint32_t p = 0; p < planes; ++p) {
    const e::Label skip = c.label(), a_in = c.label();
    k.skip_unless_masked(p, skip);
    k.distance(k.S(7), p, k.Qd(1, Type::F));
    k.distance(k.Q(0), p, k.Qd(2, Type::F));
    k.inside(k.Q(1, Type::F));
    c.jump_if(a_in);
    k.inside(k.Q(2, Type::F));
    c.jump_if(kill, true);            // both outside
    k.intersect();                    // A outside: A = the intersection
    c.op(Mnemonic::Mov, 1, k.Sd(7), k.Q(4));
    c.jump(skip);
    c.bind(a_in);
    k.inside(k.Q(2, Type::F));
    c.jump_if(skip);
    k.intersect();                    // B outside: B = the intersection
    c.op(Mnemonic::Mov, 1, k.Qd(0), k.Q(4));
    c.bind(skip);
  }
  k.ff_sync();
  k.set_dw2(e::prim::kLineStrip, true, false);
  k.write_vertex(k.S(7), false);
  k.set_dw2(e::prim::kLineStrip, false, true);
  k.write_vertex(k.Q(0), true);
}

void points(ClipCode& k, const Regs& r, uint32_t planes, e::Label kill) {
  Code& c = k.c_;
  c.op(Mnemonic::Mov, 1, k.Sd(7), kcode::udimm(32u * r.pool));
  for (uint32_t p = 0; p < planes; ++p) {
    const e::Label skip = c.label();
    k.skip_unless_masked(p, skip);
    k.distance(k.S(7), p, k.Qd(1, Type::F));
    k.inside(k.Q(1, Type::F));
    c.jump_if(kill, true);
    c.bind(skip);
  }
  k.ff_sync();
  k.set_dw2(e::prim::kPointList, true, true);
  k.write_vertex(k.S(7), true);
}

}  // namespace

KernelStatus build_clip_kernel(allocators::IAllocator& allocator, Group group, const ClipKernelDesc& desc, IntelGen4FfKernel& out) {
  const e::DeviceTraits device = eu_device(group);
  const e::Generation g = device.generation;
  if (desc.vue_slots < 3 || desc.vue_slots > 28 || desc.user_planes > e::clip_user_plane_limit(g) || (desc.flat_slots & 7u) != 0 ||
      static_cast<uint8_t>(desc.primitive) > static_cast<uint8_t>(e::ClipPrimitive::Triangle)) [[unlikely]]
    return KernelStatus::BadArgument;
  Regs r;
  r.nr = e::ff_vertex_registers(desc.vue_slots);
  uint32_t next = 1;
  r.planes = static_cast<uint16_t>(next);
  next += clip_constant_registers(desc);
  r.pool = static_cast<uint16_t>(next);
  next += clip_pool_vertices(desc) * r.nr;
  r.header = static_cast<uint16_t>(next++);
  r.response = static_cast<uint16_t>(next++);
  r.s = static_cast<uint16_t>(next++);
  r.q = static_cast<uint16_t>(next++);
  r.pos = static_cast<uint16_t>(next++);
  r.r1 = static_cast<uint16_t>(next++);
  r.r2 = static_cast<uint16_t>(next++);
  r.x = static_cast<uint16_t>(next++);
  r.inv = static_cast<uint16_t>(next++);
  if (desc.primitive == e::ClipPrimitive::Triangle) {
    r.list_a = static_cast<uint16_t>(next);
    next += kListRegisters;
    r.list_b = static_cast<uint16_t>(next);
    next += kListRegisters;
  }
  r.total = next;
  if (r.total > 128) [[unlikely]] return KernelStatus::BadArgument;

  e::KernelBuilder builder(allocator, device);
  Code c(builder);
  ClipCode k(c, desc, r, g);
  c.op(Mnemonic::Mov, 8, kcode::ud(r.header, 0), kcode::reg(0));
  // The plane mask: fixed outcodes (r0 DW2 31:26) in bits 5:0, the user outcodes (from bit 14) from bit 6.
  c.op(Mnemonic::Shr, 1, k.Sd(0), kcode::scalar(0, 2, Type::UD), kcode::udimm(26));
  if (desc.user_planes) {
    c.op(Mnemonic::Shr, 1, k.Qd(5), kcode::scalar(0, 2, Type::UD), kcode::udimm(14));
    c.op(Mnemonic::And, 1, k.Qd(5), k.Q(5), kcode::udimm((1u << desc.user_planes) - 1u));
    c.op(Mnemonic::Shl, 1, k.Qd(5), k.Q(5), kcode::udimm(6));
    c.op(Mnemonic::Or, 1, k.Sd(0), k.S(0), k.Q(5));
  }
  // The fixed outcodes cannot be trusted with the Gen4 negative 1/W flag (bit 20) or the bad-outcodes flag (bit 13): every fixed plane is
  // then clipped against, which gives the same result as clipping against the crossed ones only (a plane no vertex is outside of leaves
  // the primitive as it is).
  c.test(1, kcode::scalar(0, 2, Type::UD), kcode::udimm(g == e::Generation::Gen4 ? (1u << 20) | (1u << 13) : (1u << 13)));
  c.op_pred(Mnemonic::Or, 1, k.Sd(0), k.S(0), kcode::udimm(0x3F));
  // The flat-shading copy from the provoking vertex.
  const uint32_t inputs = inputs_of(desc), provoking = clip_provoking_vertex(desc);
  for (uint32_t slot = 3; slot < desc.vue_slots && slot < 32; ++slot) {
    if (!((desc.flat_slots >> slot) & 1u)) continue;
    const uint32_t row = slot / 2;
    const uint8_t at = static_cast<uint8_t>((slot & 1u) * 16);
    for (uint32_t v = 0; v < inputs; ++v) {
      if (v == provoking) continue;
      c.op(Mnemonic::Mov, 4, kcode::ud(static_cast<uint16_t>(r.pool + v * r.nr + row), at),
           kcode::ud(static_cast<uint16_t>(r.pool + provoking * r.nr + row), at, 4));
    }
  }
  const e::Label kill = c.label();
  const uint32_t planes = planes_of(desc);
  if (desc.primitive == e::ClipPrimitive::Triangle) triangles(k, r, planes, kill);
  else if (desc.primitive == e::ClipPrimitive::Line) lines(k, r, planes, kill);
  else points(k, r, planes, kill);
  c.bind(kill);
  k.empty_end();

  const KernelStatus status = c.assemble(out.code);
  if (status != KernelStatus::Ok) [[unlikely]] return status;
  out.grf_registers = r.total;
  out.vertex_read_length = r.nr;
  out.output_vertices = 0;
  return KernelStatus::Ok;
}

}  // namespace hardware::intel_gen4
