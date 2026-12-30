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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6SolKernel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"

namespace hardware::intel_gen6 {

namespace e = intel_eu;

namespace {

// URB write header DW2 (ExecutionUnitIsa.md 11.12.10): bit 0 primitive end, bit 1 primitive start, bits 6:2 the topology.
constexpr uint32_t kPrimEnd = 1u, kPrimStart = 2u;
constexpr uint32_t kTopologyMask = 0x1Fu;
constexpr uint32_t kEdge0 = 1u << 8, kEdge1 = 1u << 9;   // r0 DW2: a decomposed polygon's first and last triangle
constexpr uint8_t kCondEq = 1, kCondNz = 2, kCondLe = 6;   // ExecutionUnitIsa.md 6.5
// The message registers: m0 the URB header, m1 onward the vertex data; the streamed vertex buffer write is the header alone, in m1
// (11.10.1: a Gen6 SEND payload is in the MRF).
constexpr uint16_t kUrbMrf = 0, kSvbMrf = 1, kMrfCount = 16;

e::Operand ud_dst(uint32_t reg, uint32_t dword) { return e::grf_dst(static_cast<uint16_t>(reg), static_cast<uint8_t>(4 * dword), e::Type::UD); }
e::Operand ud_src(uint32_t reg, uint32_t dword) {
  return e::grf(static_cast<uint16_t>(reg), static_cast<uint8_t>(4 * dword), e::Type::UD, e::kScalarRegion);
}
e::Operand f_dst(uint32_t reg, uint32_t dword) { return e::grf_dst(static_cast<uint16_t>(reg), static_cast<uint8_t>(4 * dword), e::Type::F); }
e::Operand f_src(uint32_t reg, uint32_t dword) {
  return e::grf(static_cast<uint16_t>(reg), static_cast<uint8_t>(4 * dword), e::Type::F, e::kScalarRegion);
}
e::Operand whole(uint32_t reg) { return e::grf(static_cast<uint16_t>(reg), 0, e::Type::UD, {8, 8, 1}); }
e::Operand whole_dst(uint32_t reg) { return e::grf_dst(static_cast<uint16_t>(reg), 0, e::Type::UD); }
e::Operand mrf_dst(uint16_t m) {
  e::Operand o = e::grf_dst(m, 0, e::Type::UD);
  o.file = e::RegFile::Mrf;
  return o;
}
e::Operand mrf_src(uint16_t m) {
  e::Operand o = e::grf(m, 0, e::Type::UD, {8, 8, 1});
  o.file = e::RegFile::Mrf;
  return o;
}
e::Operand imm(uint32_t v) { return e::immediate(e::Type::UD, v); }

// The emitter: every instruction NoMask and Align1; the first failure is kept.
class Emitter {
 public:
  explicit Emitter(e::KernelBuilder& b) : b_(b) {}
  bool ok() const { return ok_; }
  void fail() { ok_ = false; }

  void op(e::Mnemonic m, uint8_t n, const e::Operand& dst, const e::Operand& s0, const e::Operand& s1 = e::null_operand(),
          uint8_t cond = 0, bool predicated = false) {
    e::Instruction i;
    i.op = m;
    i.exec_size = n;
    i.no_mask = true;
    i.dst = dst;
    i.src[0] = s0;
    i.src[1] = s1;
    i.cond_modifier = cond;
    i.pred_control = predicated ? 1 : 0;
    if (ok_) ok_ = b_.emit(i);
  }
  void mov(uint8_t n, const e::Operand& dst, const e::Operand& src, bool predicated = false) {
    op(e::Mnemonic::Mov, n, dst, src, e::null_operand(), 0, predicated);
  }
  // f0.0 = (a cond b) for channel 0.
  void compare(uint8_t cond, const e::Operand& a, const e::Operand& b) { op(e::Mnemonic::Cmp, 1, e::null_operand(e::Type::UD), a, b, cond); }
  // f0.0 = (a & mask) != 0.
  void test(const e::Operand& a, uint32_t mask) { op(e::Mnemonic::And, 1, e::null_operand(e::Type::UD), a, imm(mask), kCondNz); }
  // JMPI to `target` when f0.0's channel 0 is clear (`when_clear`) or set.
  void jump(e::Label target, bool when_clear) {
    e::Instruction i;
    i.op = e::Mnemonic::Jmpi;
    i.exec_size = 1;
    i.no_mask = true;
    i.pred_control = 1;
    i.pred_inv = when_clear;
    if (ok_) ok_ = b_.emit_branch(i, target);
  }
  e::Label label() {
    const e::Label l = b_.create_label();
    if (!l.valid()) ok_ = false;
    return l;
  }
  void bind(e::Label l) {
    if (ok_) ok_ = b_.bind(l);
  }
  // A SEND from message register `mrf` with the message `m`; the response (when its descriptor has one) into `response`.
  void send(const Optional<e::FfMessage>& m, uint16_t mrf, uint32_t response) {
    if (!m.has_value()) [[unlikely]] {
      ok_ = false;
      return;
    }
    e::SendRequest r;
    r.sfid = m.value().sfid;
    r.desc = m.value().descriptor;
    r.payload.src0 = mrf_src(mrf);
    r.response = m.value().descriptor.rlen != 0 ? e::grf_dst(static_cast<uint16_t>(response), 0, e::Type::UW) : e::null_operand(e::Type::UW);
    r.exec_size = 8;
    r.no_mask = true;
    r.eot = m.value().eot;
    const Optional<e::Instruction> i = e::build_send(b_.device(), r);
    if (!i.has_value()) [[unlikely]] {
      ok_ = false;
      return;
    }
    if (ok_) ok_ = b_.emit(i.value());
  }
  void send_descriptor(const Optional<e::Descriptor>& d, uint8_t sfid, uint16_t mrf, uint32_t response) {
    if (!d.has_value()) [[unlikely]] {
      ok_ = false;
      return;
    }
    e::FfMessage m;
    m.sfid = sfid;
    m.descriptor = d.value();
    send(m, mrf, response);
  }

 private:
  e::KernelBuilder& b_;
  bool ok_ = true;
};

bool request_valid(const SolKernelRequest& r) {
  if (r.vertices == 0 || r.vertices > 3 || r.vue_slots == 0 || r.vue_slots > kSolMaxVueSlots || r.entries.size() > kSolMaxEntries ||
      (r.polygon_edges && r.vertices != 3)) [[unlikely]]
    return false;
  for (const SolEntry& entry : r.entries) {
    const bool range = entry.count != 0 && entry.first < 4 && entry.count <= 4u - entry.first;
    if (!range || (!entry.missing && entry.slot >= r.vue_slots)) [[unlikely]] return false;
  }
  return true;
}

// Steps 2 to 4: the stream-output block.
void emit_stream_output(Emitter& x, const SolKernelRequest& r, const e::FfGsLayout& l) {
  const uint32_t header = l.urb_header.first, temp = l.temporary.first, svbi = l.svbi.first, dest = l.destination_indices.first;
  const uint32_t n = r.vertices;
  const e::Label skip = x.label();
  // Room: SVBI 0 + n <= max index (r1 DW4). The device keeps SVBI 0 at most the maximum, which is below 2^31, so the sum cannot wrap.
  x.op(e::Mnemonic::Add, 1, ud_dst(temp, 0), ud_src(svbi, 0), imm(n));
  x.compare(kCondLe, ud_src(temp, 0), ud_src(svbi, 4));
  x.jump(skip, true);
  // Destination indices.
  for (uint32_t v = 0; v < n; ++v) x.op(e::Mnemonic::Add, 1, ud_dst(dest, v), ud_src(svbi, 0), imm(v));
  if (n == 3) {
    x.op(e::Mnemonic::And, 1, ud_dst(temp, 1), ud_src(0, 2), imm(kTopologyMask));
    x.compare(kCondEq, ud_src(temp, 1), imm(e::prim::kTriStripReverse));
    // (0, 2, 1) with the first vertex provoking, (1, 0, 2) with the last: two predicated moves each.
    const bool first = r.provoking == e::ProvokingVertex::First;
    const uint32_t a = first ? 1u : 0u, b = first ? 2u : 1u;
    x.op(e::Mnemonic::Add, 1, ud_dst(dest, a), ud_src(svbi, 0), imm(b), 0, true);
    x.op(e::Mnemonic::Add, 1, ud_dst(dest, b), ud_src(svbi, 0), imm(a), 0, true);
  }
  const uint32_t entries = static_cast<uint32_t>(r.entries.size());
  for (uint32_t v = 0; v < n; ++v) {
    const Optional<uint32_t> base = e::ff_gs_vertex_register(l, v);
    if (!base.has_value()) [[unlikely]] {
      x.fail();
      return;
    }
    x.mov(1, ud_dst(header, 5), ud_src(dest, v));
    for (uint32_t k = 0; k < entries; ++k) {
      const SolEntry& entry = r.entries[k];
      for (uint32_t i = 0; i < entry.count; ++i) {
        const uint32_t c = entry.first + i;
        const uint32_t reg = base.value() + entry.slot / 2u, dword = (entry.slot & 1u) * 4u + c;
        if (entry.missing) {
          x.mov(1, ud_dst(header, i), imm(0));
        } else if (entry.negate_y && c == 1) {
          e::Operand s = f_src(reg, dword);
          s.negate = true;
          x.mov(1, f_dst(header, i), s);
        } else {
          x.mov(1, ud_dst(header, i), ud_src(reg, dword));
        }
      }
      const bool last = v + 1 == n && k + 1 == entries;
      x.mov(8, mrf_dst(kSvbMrf), whole(header));
      x.send(e::sol_write(e::Generation::Gen6, k, last), kSvbMrf, temp);
    }
  }
  x.bind(skip);
  // The header from r0 again, then a read of the commit's register, which waits for the last write (ExecutionUnitIsa.md 11.12.10).
  x.mov(8, whole_dst(header), whole(0));
  x.mov(8, whole_dst(temp), whole(temp));
}

// Step 5: FF_SYNC and the vertices to the URB.
void emit_urb_output(Emitter& x, const SolKernelRequest& r, const e::FfGsLayout& l) {
  const uint32_t header = l.urb_header.first, temp = l.temporary.first;
  // The topology base of DW2 is kept in the destination index register's DW4 (the allocate responses overwrite the temporary).
  const uint32_t base_reg = l.destination_indices.first, base_dw = 4;
  const uint32_t n = r.vertices, nr = l.vertex_registers;
  // FF_SYNC: header DW1 = one primitive; the response's DW0 is the first output handle.
  x.mov(1, ud_dst(header, 1), imm(e::kFfGsPrimitives));
  x.mov(8, mrf_dst(kUrbMrf), whole(header));
  x.send_descriptor(e::ff_sync_descriptor(e::Generation::Gen6), static_cast<uint8_t>(e::enums::kSfidUrb), kUrbMrf, temp);
  x.mov(1, ud_dst(header, 0), ud_src(temp, 0));
  // r0's topology << 2: the base of every vertex's DW2.
  x.op(e::Mnemonic::And, 1, ud_dst(base_reg, base_dw), ud_src(0, 2), imm(kTopologyMask));
  x.op(e::Mnemonic::Shl, 1, ud_dst(base_reg, base_dw), ud_src(base_reg, base_dw), imm(2));
  const e::Label after_first_two = r.polygon_edges ? x.label() : e::Label{};
  if (r.polygon_edges) {
    x.test(ud_src(0, 2), kEdge0);
    x.jump(after_first_two, true);
  }
  for (uint32_t v = 0; v < n; ++v) {
    if (r.polygon_edges && v == 2) x.bind(after_first_two);
    const bool last = v + 1 == n;
    uint32_t flags = (v == 0 ? kPrimStart : 0u) | (last ? kPrimEnd : 0u);
    if (r.polygon_edges && last) {
      // The last vertex ends the primitive only on the polygon's last triangle.
      flags &= ~kPrimEnd;
      x.op(e::Mnemonic::Or, 1, ud_dst(header, 2), ud_src(base_reg, base_dw), imm(flags));
      x.test(ud_src(0, 2), kEdge1);
      x.op(e::Mnemonic::Or, 1, ud_dst(header, 2), ud_src(base_reg, base_dw), imm(flags | kPrimEnd), 0, true);
    } else {
      x.op(e::Mnemonic::Or, 1, ud_dst(header, 2), ud_src(base_reg, base_dw), imm(flags));
    }
    const Optional<uint32_t> base = e::ff_gs_vertex_register(l, v);
    if (!base.has_value()) [[unlikely]] {
      x.fail();
      return;
    }
    const uint32_t parts = e::ff_gs_vertex_write_count(nr);
    for (uint32_t part = 0; part < parts; ++part) {
      const Optional<e::FfMessage> m = e::ff_gs_vertex_write(e::Generation::Gen6, nr, last, part, 0);
      if (!m.has_value() || 1u + m.value().data_registers > kMrfCount) [[unlikely]] {
        x.fail();
        return;
      }
      x.mov(8, mrf_dst(kUrbMrf), whole(header));
      for (uint32_t k = 0; k < m.value().data_registers; ++k) {
        const uint32_t reg = m.value().first_register + k;
        const uint16_t mrf = static_cast<uint16_t>(kUrbMrf + 1u + k);
        // (the padding register of the Gen6 even-length rule past the vertex's registers carries zeros)
        if (reg < nr) x.mov(8, mrf_dst(mrf), whole(base.value() + reg));
        else x.mov(8, mrf_dst(mrf), imm(0));
      }
      x.send(m, kUrbMrf, temp);
      if (m.value().descriptor.rlen != 0) x.mov(1, ud_dst(header, 0), ud_src(temp, 0));
    }
  }
}

}  // namespace

const char* sol_kernel_status_name(SolKernelStatus status) {
  static constexpr const char* kNames[] = {"ok", "bad request", "assembly", "out of memory"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

SolKernelStatus build_sol_kernel(allocators::IAllocator& allocator, const SolKernelRequest& r, List<uint64_t>& code, SolKernelFacts* facts) {
  if (facts == nullptr || !request_valid(r)) [[unlikely]] return SolKernelStatus::BadRequest;
  e::FfGsLayoutRequest lr;
  lr.vue_slots = static_cast<uint8_t>(r.vue_slots);
  lr.input_vertices = static_cast<uint8_t>(r.vertices);
  lr.stream_output = true;   // (the SVBI register is in the payload whenever the stage state enables it: always for this kernel)
  const Optional<e::FfGsLayout> layout = e::ff_gs_layout(e::Generation::Gen6, lr);
  if (!layout.has_value() || layout.value().total > 128) [[unlikely]] return SolKernelStatus::BadRequest;
  const e::FfGsLayout& l = layout.value();
  e::KernelBuilder builder(allocator, e::default_device_traits(e::Generation::Gen6));
  Emitter x(builder);
  x.mov(8, whole_dst(l.urb_header.first), whole(0));
  if (!r.entries.empty()) emit_stream_output(x, r, l);
  emit_urb_output(x, r, l);
  if (!x.ok()) [[unlikely]]
    return builder.status() == e::BuildStatus::OutOfMemory ? SolKernelStatus::OutOfMemory : SolKernelStatus::Assembly;
  e::AssembledKernel kernel(allocator);
  const e::AssembleStatus st = builder.assemble(e::AssembleOptions{}, kernel);
  if (st == e::AssembleStatus::OutOfMemory) [[unlikely]] return SolKernelStatus::OutOfMemory;
  if (st != e::AssembleStatus::Ok) [[unlikely]] return SolKernelStatus::Assembly;
  if (!code.resize(kernel.qwords.count())) [[unlikely]] return SolKernelStatus::OutOfMemory;
  for (uint32_t i = 0; i < kernel.qwords.count(); ++i) code[i] = kernel.qwords[i];
  facts->grf_start = l.vertices.first;
  facts->urb_read_length = l.vertex_registers;
  facts->binding_table_entries = static_cast<uint32_t>(r.entries.size());
  facts->vertices_per_primitive = e::sol_svbi_increment(r.vertices);
  facts->registers = l.total;
  return SolKernelStatus::Ok;
}

}  // namespace hardware::intel_gen6
