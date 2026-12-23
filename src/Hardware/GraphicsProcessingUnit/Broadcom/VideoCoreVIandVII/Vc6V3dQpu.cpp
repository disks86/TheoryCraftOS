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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dQpu.hpp"

namespace hardware::vc6_v3d::qpu {

namespace {

constexpr uint8_t version_number(Version v) { return v == Version::V42 ? 42 : 71; }

ArrayView<const OpcodeRow> add_rows(Version v) {
  return v == Version::V42 ? ArrayView<const OpcodeRow>(kAdd42, sizeof(kAdd42) / sizeof(kAdd42[0]))
                           : ArrayView<const OpcodeRow>(kAdd71, sizeof(kAdd71) / sizeof(kAdd71[0]));
}
ArrayView<const OpcodeRow> mul_rows(Version v) {
  return v == Version::V42 ? ArrayView<const OpcodeRow>(kMul42, sizeof(kMul42) / sizeof(kMul42[0]))
                           : ArrayView<const OpcodeRow>(kMul71, sizeof(kMul71) / sizeof(kMul71[0]));
}
const uint32_t* signal_table(Version v) { return v == Version::V42 ? kSignals42 : kSignals71; }

bool row_has_version(const OpcodeRow& r, Version v) {
  const uint8_t n = version_number(v);
  return r.first_version <= n && n <= r.last_version;
}

// ---- modifier codes of the fields (Operand encodings: unpack and pack)

int f32_code2(Unpack u) {
  switch (u) {
    case Unpack::Abs: return 0;
    case Unpack::None: return 1;
    case Unpack::L: return 2;
    case Unpack::H: return 3;
    default: return -1;
  }
}
int f32_code3(Unpack u) {
  switch (u) {
    case Unpack::Sat: return 4;
    case Unpack::Nsat: return 5;
    case Unpack::Max0: return 6;
    default: return f32_code2(u);
  }
}
int i32_code(Unpack u) {
  switch (u) {
    case Unpack::None: return 0;
    case Unpack::Ul16: return 1;
    case Unpack::Uh16: return 2;
    case Unpack::Il16: return 3;
    case Unpack::Ih16: return 4;
    default: return -1;
  }
}
int f16_code(Unpack u) {
  switch (u) {
    case Unpack::None: return 0;
    case Unpack::Replicate32: return 1;
    case Unpack::ReplicateL: return 2;
    case Unpack::ReplicateH: return 3;
    case Unpack::Swap: return 4;
    default: return -1;
  }
}
constexpr Unpack kF32Unpack[8] = {Unpack::Abs, Unpack::None, Unpack::L, Unpack::H, Unpack::Sat, Unpack::Nsat, Unpack::Max0, Unpack::None};
constexpr Unpack kI32Unpack[8] = {Unpack::None, Unpack::Ul16, Unpack::Uh16, Unpack::Il16, Unpack::Ih16, Unpack::None, Unpack::None, Unpack::None};
constexpr Unpack kF16Unpack[8] = {Unpack::None, Unpack::Replicate32, Unpack::ReplicateL, Unpack::ReplicateH, Unpack::Swap, Unpack::None, Unpack::None, Unpack::None};
constexpr bool kF32Valid[8] = {true, true, true, true, true, true, true, false};
constexpr bool kSmallValid[8] = {true, true, true, true, true, false, false, false};
constexpr Pack kPacks[4] = {Pack::None, Pack::L, Pack::H, Pack::None};

// How an op folds its modifiers into the opcode and selector.
enum class Cls : uint8_t { Fixed, Float2, Vfpack, Vf16a, Raw, Float1, FloatToInt, IntToFloat, FmovAdd, MovAdd, Fmul, FmovMul, MovMul, LdvpmIn, LdvpmOut, Stvpm };

Cls add_class(AddOp op) {
  switch (op) {
    case AddOp::Fadd: case AddOp::Faddnf: case AddOp::Fsub: case AddOp::Fmin: case AddOp::Fmax: case AddOp::Fcmp: return Cls::Float2;
    case AddOp::Vfpack: return Cls::Vfpack;
    case AddOp::Vfmin: case AddOp::Vfmax: case AddOp::Vfadd: return Cls::Vf16a;
    case AddOp::Vfsub: case AddOp::Vfcmp: return Cls::Raw;
    case AddOp::Fround: case AddOp::Ftrunc: case AddOp::Ffloor: case AddOp::Fceil: case AddOp::Fdx: case AddOp::Fdy: return Cls::Float1;
    case AddOp::Ftoin: case AddOp::Ftoiz: case AddOp::Ftouz: case AddOp::Ftoc: return Cls::FloatToInt;
    case AddOp::Itof: case AddOp::Utof: return Cls::IntToFloat;
    case AddOp::Fmov: return Cls::FmovAdd;
    case AddOp::Mov: return Cls::MovAdd;
    case AddOp::LdvpmvIn: case AddOp::LdvpmdIn: case AddOp::LdvpmgIn: return Cls::LdvpmIn;
    case AddOp::LdvpmvOut: case AddOp::LdvpmdOut: case AddOp::LdvpmgOut: return Cls::LdvpmOut;
    case AddOp::Stvpmv: case AddOp::Stvpmd: case AddOp::Stvpmp: return Cls::Stvpm;
    default: return Cls::Fixed;
  }
}
Cls mul_class(Version v, MulOp op) {
  switch (op) {
    case MulOp::Fmul: return Cls::Fmul;
    case MulOp::Vfmul: return Cls::Vf16a;
    case MulOp::Fmov: return Cls::FmovMul;
    case MulOp::Mov: return v == Version::V71 ? Cls::MovMul : Cls::Fixed;
    default: return Cls::Fixed;
  }
}

AddOp ldvpm_in_of(AddOp op) {
  switch (op) {
    case AddOp::LdvpmvOut: return AddOp::LdvpmvIn;
    case AddOp::LdvpmdOut: return AddOp::LdvpmdIn;
    case AddOp::LdvpmgOut: return AddOp::LdvpmgIn;
    default: return op;
  }
}
AddOp ldvpm_out_of(AddOp op) {
  switch (op) {
    case AddOp::LdvpmvIn: return AddOp::LdvpmvOut;
    case AddOp::LdvpmdIn: return AddOp::LdvpmdOut;
    case AddOp::LdvpmgIn: return AddOp::LdvpmgOut;
    default: return op;
  }
}

// The lowest selector of an op's rows (the base its modifiers are added to on 7.1).
uint8_t lowest_selector(ArrayView<const OpcodeRow> rows, Version v, uint8_t op) {
  uint8_t lowest = 0xFF;
  for (const OpcodeRow& r : rows)
    if (r.op == op && row_has_version(r, v) && r.sel_lo < lowest) lowest = r.sel_lo;
  return lowest;
}

// The row of `op` that holds (opcode, sel, sel2); null when none does.
const OpcodeRow* find_row(ArrayView<const OpcodeRow> rows, Version v, uint8_t op, uint32_t opcode, uint32_t sel, uint32_t sel2) {
  for (const OpcodeRow& r : rows) {
    if (r.op != op || !row_has_version(r, v)) continue;
    if (opcode < r.op_lo || opcode > r.op_hi) continue;
    if (!r.sel_any && (sel < r.sel_lo || sel > r.sel_hi)) continue;
    if (!r.sel2_any && (sel2 < r.sel2_lo || sel2 > r.sel2_hi)) continue;
    return &r;
  }
  return nullptr;
}
const OpcodeRow* first_row(ArrayView<const OpcodeRow> rows, Version v, uint8_t op) {
  for (const OpcodeRow& r : rows)
    if (r.op == op && row_has_version(r, v)) return &r;
  return nullptr;
}

// ---- operand keys for the fadd/faddnf and fmin/fmax order rule

uint32_t key42(Mux mux, Unpack unpack) { return static_cast<uint32_t>(f32_code2(unpack)) * 8 + static_cast<uint32_t>(mux); }
uint32_t key71(bool small_imm, uint8_t raddr, Unpack unpack) {
  return (small_imm ? 256u : 0u) + static_cast<uint32_t>(f32_code2(unpack)) * 64 + raddr;
}

// The fields one ALU contributes to the word.
struct AluFields {
  uint32_t opcode = 0;
  uint32_t sel = 0;     // 4.2: the B mux field; 7.1: raddr_b / raddr_d
  uint32_t sel2 = 0;    // 4.2: the A mux field
  bool sel_is_selector = false;
  uint32_t waddr = kWaddrNop;
  bool magic = true;
};

bool swap_needed(bool want_greater, uint32_t ka, uint32_t kb, EncodeError* error) {
  if (want_greater) {
    if (ka == kb) [[unlikely]] {
      *error = EncodeError::BadModifier;
      return false;
    }
    return ka < kb;
  }
  return ka > kb;
}

// Orders the operands of fadd/faddnf/fmin/fmax as their shared opcode range requires (swapping them; both ops are commutative).
bool order_add_operands(Version v, Instruction& w, EncodeError* error) {
  const AddOp op = w.add.op;
  if (op != AddOp::Fadd && op != AddOp::Faddnf && op != AddOp::Fmin && op != AddOp::Fmax) return true;
  if (f32_code2(w.add.a_unpack) < 0 || f32_code2(w.add.b_unpack) < 0) [[unlikely]] {
    *error = EncodeError::BadModifier;
    return false;
  }
  const bool greater = op == AddOp::Faddnf || op == AddOp::Fmax;
  uint32_t ka, kb;
  if (v == Version::V42) {
    ka = key42(w.add.a, w.add.a_unpack);
    kb = key42(w.add.b, w.add.b_unpack);
  } else {
    ka = key71((w.sig & kSigSmallImmA) != 0, w.raddr[0], w.add.a_unpack);
    kb = key71((w.sig & kSigSmallImmB) != 0, w.raddr[1], w.add.b_unpack);
  }
  EncodeError e = EncodeError::None;
  const bool swap = swap_needed(greater, ka, kb, &e);
  if (e != EncodeError::None) [[unlikely]] {
    *error = e;
    return false;
  }
  if (!swap) return true;
  const Mux m = w.add.a;
  w.add.a = w.add.b;
  w.add.b = m;
  const Unpack u = w.add.a_unpack;
  w.add.a_unpack = w.add.b_unpack;
  w.add.b_unpack = u;
  if (v == Version::V71) {
    const uint8_t r = w.raddr[0];
    w.raddr[0] = w.raddr[1];
    w.raddr[1] = r;
    const uint32_t sa = w.sig & kSigSmallImmA, sb = w.sig & kSigSmallImmB;
    w.sig = (w.sig & ~(kSigSmallImmA | kSigSmallImmB)) | (sa ? kSigSmallImmB : 0u) | (sb ? kSigSmallImmA : 0u);
  }
  return true;
}

bool modifiers_none(Unpack a, Unpack b, Pack p) { return a == Unpack::None && b == Unpack::None && p == Pack::None; }

// The opcode and selector of the add ALU's op.
EncodeError add_fields(Version v, const Instruction& w, AluFields* f) {
  const AddAlu& a = w.add;
  const ArrayView<const OpcodeRow> rows = add_rows(v);
  const Cls cls = add_class(a.op);
  const uint8_t op = static_cast<uint8_t>(a.op);
  const uint32_t oa = v == Version::V42 ? static_cast<uint32_t>(a.a) : w.raddr[0];
  const uint32_t ob = v == Version::V42 ? static_cast<uint32_t>(a.b) : w.raddr[1];
  const OpInfo info = kAddOpInfo[op];
  f->waddr = a.waddr;
  f->magic = a.magic;
  if (!info.result) {
    f->waddr = kWaddrNop;
    f->magic = true;
  }
  const OpcodeRow* r = first_row(rows, v, op);
  if (!r) [[unlikely]] return EncodeError::BadOp;
  uint32_t opcode = r->op_lo, sel = r->sel_any ? ob : r->sel_lo, sel2 = r->sel2_any ? oa : r->sel2_lo;
  const bool pack_ok = static_cast<uint8_t>(a.pack) <= 2;
  if (!pack_ok) [[unlikely]] return EncodeError::BadModifier;
  const uint32_t pk = static_cast<uint32_t>(a.pack);
  switch (cls) {
    case Cls::Float2: {
      const int ca = f32_code2(a.a_unpack), cb = f32_code2(a.b_unpack);
      if (ca < 0 || cb < 0) [[unlikely]] return EncodeError::BadModifier;
      opcode = r->op_lo + (pk << 4 | static_cast<uint32_t>(ca) << 2 | static_cast<uint32_t>(cb));
      break;
    }
    case Cls::Vfpack: {
      const int ca = f32_code2(a.a_unpack), cb = f32_code2(a.b_unpack);
      if (ca < 0 || cb < 0 || a.pack != Pack::None) [[unlikely]] return EncodeError::BadModifier;
      opcode = 48 + (static_cast<uint32_t>(ca) << 2 | static_cast<uint32_t>(cb));
      break;
    }
    case Cls::Vf16a: {
      const int ca = f16_code(a.a_unpack);
      if (ca < 0 || a.b_unpack != Unpack::None || a.pack != Pack::None) [[unlikely]] return EncodeError::BadModifier;
      opcode = r->op_lo + static_cast<uint32_t>(ca);
      break;
    }
    case Cls::Raw:
      if (!modifiers_none(a.a_unpack, a.b_unpack, a.pack)) [[unlikely]] return EncodeError::BadModifier;
      opcode = r->op_lo + a.raw;
      break;
    case Cls::Float1:
    case Cls::FloatToInt: {
      const int ca = f32_code2(a.a_unpack);
      if (ca < 0 || a.b_unpack != Unpack::None || (cls == Cls::FloatToInt && a.pack != Pack::None)) [[unlikely]] return EncodeError::BadModifier;
      if (v == Version::V42) {
        // Opcode bits 3:2 hold the A unpack; abs (0) would make 241-243, which are vfmax.
        if (ca == 0) [[unlikely]] return EncodeError::BadModifier;
        opcode = r->op_lo;   // the row check runs on the canonical opcode; the unpack goes into bits 3:2 after it
        sel = r->sel_lo + (cls == Cls::Float1 ? pk : 0);
      } else {
        sel = lowest_selector(rows, v, op) + static_cast<uint32_t>(ca) * 4 + (cls == Cls::Float1 ? pk : 0);
      }
      f->sel_is_selector = true;
      break;
    }
    case Cls::IntToFloat:
      if (a.a_unpack != Unpack::None || a.b_unpack != Unpack::None) [[unlikely]] return EncodeError::BadModifier;
      sel = lowest_selector(rows, v, op) + pk;
      f->sel_is_selector = true;
      break;
    case Cls::FmovAdd: {
      const int ca = f32_code3(a.a_unpack);
      if (ca < 0 || a.b_unpack != Unpack::None) [[unlikely]] return EncodeError::BadModifier;
      sel = static_cast<uint32_t>(ca) << 2 | pk;
      f->sel_is_selector = true;
      break;
    }
    case Cls::MovAdd: {
      const int ca = i32_code(a.a_unpack);
      if (ca < 0 || a.b_unpack != Unpack::None || a.pack != Pack::None) [[unlikely]] return EncodeError::BadModifier;
      sel = static_cast<uint32_t>(ca) << 2 | 3;
      f->sel_is_selector = true;
      break;
    }
    case Cls::LdvpmIn:
    case Cls::LdvpmOut:
      if (!modifiers_none(a.a_unpack, a.b_unpack, a.pack) || a.magic) [[unlikely]] return EncodeError::BadModifier;
      f->magic = cls == Cls::LdvpmOut;
      f->sel_is_selector = !r->sel_any;
      break;
    case Cls::Stvpm:
      if (!modifiers_none(a.a_unpack, a.b_unpack, a.pack)) [[unlikely]] return EncodeError::BadModifier;
      f->waddr = a.op == AddOp::Stvpmv ? 0 : a.op == AddOp::Stvpmd ? 1 : 2;
      f->magic = false;
      break;
    default:
      if (!modifiers_none(a.a_unpack, a.b_unpack, a.pack)) [[unlikely]] return EncodeError::BadModifier;
      f->sel_is_selector = !r->sel_any;
      break;
  }
  // The row that holds the encoding; the Fixed ops with several rows (the 7.1 selector ops) take the first whose fixed selector holds.
  const OpcodeRow* row = find_row(rows, v, op, opcode, sel, sel2);
  if (!row) [[unlikely]] return EncodeError::BadModifier;
  if (!row->sel_any) f->sel_is_selector = true;
  if (cls == Cls::Float1 || cls == Cls::FloatToInt) {
    if (v == Version::V42) opcode = (r->op_lo & ~0xCu) | static_cast<uint32_t>(f32_code2(a.a_unpack)) << 2;
  }
  f->opcode = opcode;
  f->sel = sel;
  f->sel2 = sel2;
  return EncodeError::None;
}

EncodeError mul_fields(Version v, const Instruction& w, AluFields* f) {
  const MulAlu& m = w.mul;
  if (m.op == MulOp::Umul24Rtop0) [[unlikely]] return EncodeError::BadOp;   // shares opcode 3 with umul24; no distinction documented
  const ArrayView<const OpcodeRow> rows = mul_rows(v);
  const Cls cls = mul_class(v, m.op);
  const uint8_t op = static_cast<uint8_t>(m.op);
  const uint32_t oa = v == Version::V42 ? static_cast<uint32_t>(m.a) : w.raddr[2];
  const uint32_t ob = v == Version::V42 ? static_cast<uint32_t>(m.b) : w.raddr[3];
  const OpInfo info = kMulOpInfo[op];
  f->waddr = info.result ? m.waddr : kWaddrNop;
  f->magic = info.result ? m.magic : true;
  const OpcodeRow* r = first_row(rows, v, op);
  if (!r) [[unlikely]] return EncodeError::BadOp;
  if (static_cast<uint8_t>(m.pack) > 2) [[unlikely]] return EncodeError::BadModifier;
  const uint32_t pk = static_cast<uint32_t>(m.pack);
  uint32_t opcode = r->op_lo, sel = r->sel_any ? ob : r->sel_lo, sel2 = r->sel2_any ? oa : r->sel2_lo;
  switch (cls) {
    case Cls::Fmul: {
      const int ca = f32_code2(m.a_unpack), cb = f32_code2(m.b_unpack);
      if (ca < 0 || cb < 0) [[unlikely]] return EncodeError::BadModifier;
      opcode = (pk + 1) << 4 | static_cast<uint32_t>(ca) << 2 | static_cast<uint32_t>(cb);
      break;
    }
    case Cls::Vf16a: {
      const int ca = f16_code(m.a_unpack);
      if (ca < 0 || m.b_unpack != Unpack::None || m.pack != Pack::None) [[unlikely]] return EncodeError::BadModifier;
      opcode = r->op_lo + static_cast<uint32_t>(ca);
      break;
    }
    case Cls::FmovMul:
      if (m.b_unpack != Unpack::None) [[unlikely]] return EncodeError::BadModifier;
      if (v == Version::V42) {
        const int ca = f32_code2(m.a_unpack);
        if (ca < 0) [[unlikely]] return EncodeError::BadModifier;
        opcode = 14 | (pk >> 1 & 1);
        sel = (pk & 1) << 2 | static_cast<uint32_t>(ca);
      } else {
        const int ca = f32_code3(m.a_unpack);
        if (ca < 0) [[unlikely]] return EncodeError::BadModifier;
        sel = static_cast<uint32_t>(ca) << 2 | pk;
      }
      f->sel_is_selector = true;
      break;
    case Cls::MovMul: {
      const int ca = i32_code(m.a_unpack);
      if (ca < 0 || m.b_unpack != Unpack::None || m.pack != Pack::None) [[unlikely]] return EncodeError::BadModifier;
      sel = static_cast<uint32_t>(ca) << 2 | 3;
      f->sel_is_selector = true;
      break;
    }
    default:
      if (!modifiers_none(m.a_unpack, m.b_unpack, m.pack)) [[unlikely]] return EncodeError::BadModifier;
      break;
  }
  const OpcodeRow* row = find_row(rows, v, op, opcode, sel, sel2);
  if (!row) [[unlikely]] return EncodeError::BadModifier;
  if (!row->sel_any) f->sel_is_selector = true;
  f->opcode = opcode;
  f->sel = sel;
  f->sel2 = sel2;
  return EncodeError::None;
}

// ---- decoding one ALU

// Picks among the rows that hold (opcode, sel, sel2): the most specific (fixed selectors over operand fields), then the latest version.
const OpcodeRow* best_row(ArrayView<const OpcodeRow> rows, Version v, uint32_t opcode, uint32_t sel, uint32_t sel2) {
  const OpcodeRow* best = nullptr;
  int best_score = -1;
  for (const OpcodeRow& r : rows) {
    if (!row_has_version(r, v)) continue;
    if (opcode < r.op_lo || opcode > r.op_hi) continue;
    if (!r.sel_any && (sel < r.sel_lo || sel > r.sel_hi)) continue;
    if (!r.sel2_any && (sel2 < r.sel2_lo || sel2 > r.sel2_hi)) continue;
    const int score = (r.sel_any ? 0 : 512) + (r.sel2_any ? 0 : 256) + r.first_version;
    if (score > best_score) {
      best = &r;
      best_score = score;
    }
  }
  return best;
}

bool decode_add(Version v, uint32_t opcode, uint32_t sel, uint32_t sel2, bool ma, uint32_t waddr, Instruction* out) {
  const ArrayView<const OpcodeRow> rows = add_rows(v);
  uint32_t canonical = opcode;
  const OpcodeRow* r = best_row(rows, v, canonical, sel, sel2);
  if (!r && v == Version::V42 && opcode >= 249 && (opcode & 3) != 0) {
    // 249-251 and 253-255 are 245-247 with the L and H unpack in bits 3:2.
    canonical = (opcode & ~0xCu) | 4;
    r = best_row(rows, v, canonical, sel, sel2);
    if (r) {
      const Cls c = add_class(static_cast<AddOp>(r->op));
      if (c != Cls::Float1 && c != Cls::FloatToInt) r = nullptr;
    }
  }
  if (!r) [[unlikely]] return false;
  AddAlu& a = out->add;
  a = AddAlu{};
  AddOp op = static_cast<AddOp>(r->op);
  Cls cls = add_class(op);
  if (cls == Cls::LdvpmIn || cls == Cls::LdvpmOut) {
    // the ma bit picks the variant; a version without the _out op has only the _in one
    const AddOp want = ma ? ldvpm_out_of(op) : ldvpm_in_of(op);
    if (!find_row(rows, v, static_cast<uint8_t>(want), canonical, sel, sel2)) [[unlikely]] return false;
    op = want;
    cls = add_class(op);
  } else if (cls == Cls::Stvpm) {
    if (waddr > 2) [[unlikely]] return false;
    op = waddr == 0 ? AddOp::Stvpmv : waddr == 1 ? AddOp::Stvpmd : AddOp::Stvpmp;
  }
  a.op = op;
  const OpInfo info = kAddOpInfo[static_cast<uint8_t>(op)];
  if (info.result && cls != Cls::Stvpm) {
    a.waddr = static_cast<uint8_t>(waddr);
    a.magic = (cls == Cls::LdvpmIn || cls == Cls::LdvpmOut) ? false : ma;
  }
  if (v == Version::V42) {
    if (info.operands >= 1) a.a = static_cast<Mux>(sel2 & 7);
    if (info.operands >= 2) a.b = static_cast<Mux>(sel & 7);
  }
  const uint32_t low = opcode - r->op_lo;
  switch (cls) {
    case Cls::Float2:
      a.pack = kPacks[low >> 4 & 3];
      a.a_unpack = kF32Unpack[low >> 2 & 3];
      a.b_unpack = kF32Unpack[low & 3];
      if ((low >> 4 & 3) == 3) [[unlikely]] return false;
      break;
    case Cls::Vfpack:
      a.a_unpack = kF32Unpack[opcode >> 2 & 3];
      a.b_unpack = kF32Unpack[opcode & 3];
      break;
    case Cls::Vf16a:
      if (!kSmallValid[low & 7] || low > 4) [[unlikely]] return false;
      a.a_unpack = kF16Unpack[low];
      break;
    case Cls::Raw:
      a.raw = static_cast<uint8_t>(low);
      break;
    case Cls::Float1:
    case Cls::FloatToInt:
      if (v == Version::V42) {
        a.a_unpack = kF32Unpack[opcode >> 2 & 3];
        if (cls == Cls::Float1) a.pack = kPacks[(sel - r->sel_lo) & 3];
      } else {
        const uint32_t d = sel - lowest_selector(rows, v, r->op);
        a.a_unpack = kF32Unpack[d >> 2 & 3];
        if (cls == Cls::Float1) a.pack = kPacks[d & 3];
      }
      break;
    case Cls::IntToFloat:
      a.pack = kPacks[(sel - lowest_selector(rows, v, r->op)) & 3];
      break;
    case Cls::FmovAdd:
      if (!kF32Valid[sel >> 2 & 7]) [[unlikely]] return false;
      a.a_unpack = kF32Unpack[sel >> 2 & 7];
      a.pack = kPacks[sel & 3];
      break;
    case Cls::MovAdd:
      if (!kSmallValid[sel >> 2 & 7]) [[unlikely]] return false;
      a.a_unpack = kI32Unpack[sel >> 2 & 7];
      break;
    default:
      break;
  }
  // fadd/faddnf and fmin/fmax: told apart by the operand order.
  if (op == AddOp::Fadd || op == AddOp::Faddnf || op == AddOp::Fmin || op == AddOp::Fmax) {
    uint32_t ka, kb;
    if (v == Version::V42) {
      ka = key42(a.a, a.a_unpack);
      kb = key42(a.b, a.b_unpack);
    } else {
      ka = key71((out->sig & kSigSmallImmA) != 0, out->raddr[0], a.a_unpack);
      kb = key71((out->sig & kSigSmallImmB) != 0, out->raddr[1], a.b_unpack);
    }
    const bool greater = ka > kb;
    if (op == AddOp::Fadd || op == AddOp::Faddnf) a.op = greater ? AddOp::Faddnf : AddOp::Fadd;
    else a.op = greater ? AddOp::Fmax : AddOp::Fmin;
  }
  return true;
}

bool decode_mul(Version v, uint32_t opcode, uint32_t sel, uint32_t sel2, bool mm, uint32_t waddr, Instruction* out) {
  const ArrayView<const OpcodeRow> rows = mul_rows(v);
  const OpcodeRow* r = best_row(rows, v, opcode, sel, sel2);
  if (!r) [[unlikely]] return false;
  MulAlu& m = out->mul;
  m = MulAlu{};
  MulOp op = static_cast<MulOp>(r->op);
  if (op == MulOp::Umul24Rtop0) op = MulOp::Umul24;
  m.op = op;
  const OpInfo info = kMulOpInfo[static_cast<uint8_t>(op)];
  if (info.result) {
    m.waddr = static_cast<uint8_t>(waddr);
    m.magic = mm;
  }
  if (v == Version::V42) {
    if (info.operands >= 1) m.a = static_cast<Mux>(sel2 & 7);
    if (info.operands >= 2) m.b = static_cast<Mux>(sel & 7);
  }
  const Cls cls = mul_class(v, op);
  switch (cls) {
    case Cls::Fmul: {
      const uint32_t p = (opcode >> 4 & 3) - 1;
      m.pack = kPacks[p & 3];
      m.a_unpack = kF32Unpack[opcode >> 2 & 3];
      m.b_unpack = kF32Unpack[opcode & 3];
      break;
    }
    case Cls::Vf16a: {
      const uint32_t low = opcode - r->op_lo;
      if (low > 4) [[unlikely]] return false;
      m.a_unpack = kF16Unpack[low];
      break;
    }
    case Cls::FmovMul:
      if (v == Version::V42) {
        m.pack = kPacks[((opcode & 1) << 1 | (sel >> 2 & 1)) & 3];
        m.a_unpack = kF32Unpack[sel & 3];
      } else {
        if (!kF32Valid[sel >> 2 & 7]) [[unlikely]] return false;
        m.a_unpack = kF32Unpack[sel >> 2 & 7];
        m.pack = kPacks[sel & 3];
      }
      break;
    case Cls::MovMul:
      if (!kSmallValid[sel >> 2 & 7]) [[unlikely]] return false;
      m.a_unpack = kI32Unpack[sel >> 2 & 7];
      break;
    default:
      break;
  }
  return true;
}

uint32_t signal_value(Version v, uint32_t sig) {
  const uint32_t* t = signal_table(v);
  for (uint32_t i = 0; i < 32; ++i)
    if (t[i] == sig) return i;
  return 0xFFFFFFFFu;
}

bool used_operand_reads(Version v, const Instruction& i, bool* reads_a, bool* reads_b) {
  *reads_a = *reads_b = false;
  if (v != Version::V42) return true;
  const uint8_t ao = kAddOpInfo[static_cast<uint8_t>(i.add.op)].operands, mo = kMulOpInfo[static_cast<uint8_t>(i.mul.op)].operands;
  const Mux muxes[4] = {i.add.a, i.add.b, i.mul.a, i.mul.b};
  const bool used[4] = {ao >= 1, ao >= 2, mo >= 1, mo >= 2};
  for (uint32_t k = 0; k < 4; ++k) {
    if (!used[k]) continue;
    *reads_a |= muxes[k] == Mux::A;
    *reads_b |= muxes[k] == Mux::B;
  }
  return true;
}

}  // namespace

bool magic_reserved(Version version, uint8_t waddr) {
  if (waddr > 63) return true;
  if (version == Version::V42)
    return waddr == 10 || waddr == 14 || waddr == 15 || (waddr >= 25 && waddr <= 31) || (waddr >= 47 && waddr <= 54) || waddr >= 56;
  return waddr <= 4 || waddr == 10 || waddr == 14 || waddr == 15 || (waddr >= 19 && waddr <= 31) || waddr >= 47;
}

const char* encode_error_name(EncodeError error) {
  static constexpr const char* kNames[] = {"none", "bad signal", "bad flags", "bad op", "bad modifier", "bad address", "bad immediate", "bad branch",
                                           "not round trip"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

bool pack_cond(Cond ac, Cond mc, PushFlag apf, PushFlag mpf, UpdateFlag auf, UpdateFlag muf, uint8_t* field) {
  const uint32_t a = static_cast<uint32_t>(ac), m = static_cast<uint32_t>(mc), ap = static_cast<uint32_t>(apf), mp = static_cast<uint32_t>(mpf);
  const uint32_t au = static_cast<uint32_t>(auf), mu = static_cast<uint32_t>(muf);
  if (a > 4 || m > 4 || ap > 3 || mp > 3 || au > 12 || mu > 12) [[unlikely]] return false;
  const uint32_t present = (a != 0) | (m != 0) << 1 | (ap != 0) << 2 | (mp != 0) << 3 | (au != 0) << 4 | (mu != 0) << 5;
  switch (present) {
    case 0: *field = 0; return true;
    case 1 << 2: *field = static_cast<uint8_t>(ap); return true;                            // apf
    case 1 << 4: *field = static_cast<uint8_t>(au + 3); return true;                        // auf
    case 1 << 3: *field = static_cast<uint8_t>(16 | mp); return true;                       // mpf
    case 1 << 5: *field = static_cast<uint8_t>(16 | (mu + 3)); return true;                 // muf
    case 1: case 1 | 1 << 3: *field = static_cast<uint8_t>(32 | (a - 1) << 2 | mp); return true;   // ac [, mpf]
    case 2: case 2 | 1 << 2: *field = static_cast<uint8_t>(48 | (m - 1) << 2 | ap); return true;   // mc [, apf]
    case 3: *field = static_cast<uint8_t>(64 | (m - 1) << 4 | (a - 1)); return true;                  // mc, ac
    case 2 | 1 << 4: *field = static_cast<uint8_t>(64 | (m - 1) << 4 | (au + 3)); return true;       // mc, auf
    default: return false;
  }
}

bool unpack_cond(uint8_t field, Cond* ac, Cond* mc, PushFlag* apf, PushFlag* mpf, UpdateFlag* auf, UpdateFlag* muf) {
  *ac = *mc = Cond::None;
  *apf = *mpf = PushFlag::None;
  *auf = *muf = UpdateFlag::None;
  const uint32_t f = field & 0x7F;
  if (f == 0) return true;
  if (f < 4) {
    *apf = static_cast<PushFlag>(f);
    return true;
  }
  if (f < 16) {
    *auf = static_cast<UpdateFlag>(f - 3);
    return true;
  }
  if (f == 16) [[unlikely]] return false;
  if (f < 20) {
    *mpf = static_cast<PushFlag>(f & 3);
    return true;
  }
  if (f < 32) {
    *muf = static_cast<UpdateFlag>((f & 15) - 3);
    return true;
  }
  if (f < 48) {
    *ac = static_cast<Cond>((f >> 2 & 3) + 1);
    *mpf = static_cast<PushFlag>(f & 3);
    return true;
  }
  if (f < 64) {
    *mc = static_cast<Cond>((f >> 2 & 3) + 1);
    *apf = static_cast<PushFlag>(f & 3);
    return true;
  }
  *mc = static_cast<Cond>((f >> 4 & 3) + 1);
  if ((f & 0xC) == 0) *ac = static_cast<Cond>((f & 3) + 1);
  else *auf = static_cast<UpdateFlag>((f & 15) - 3);
  return true;
}

bool small_immediate_index(uint32_t value, uint8_t* index) {
  for (uint32_t i = 0; i < 48; ++i) {
    if (kSmallImmediates[i] == value) {
      *index = static_cast<uint8_t>(i);
      return true;
    }
  }
  return false;
}

EncodeError encode(Version version, const Instruction& instruction, uint64_t* word) {
  if (instruction.branch) {
    const Instruction& b = instruction;
    const uint32_t cond = static_cast<uint32_t>(b.bcond);
    if (cond == 1 || cond > 7 || static_cast<uint32_t>(b.msfign) > 2 || (b.offset & 7) != 0 || static_cast<uint32_t>(b.bdi) > 3 ||
        static_cast<uint32_t>(b.bdu) > 3 || b.branch_raddr > 63) [[unlikely]]
      return EncodeError::BadBranch;
    uint64_t w = 0;
    w |= uint64_t(2) << 56;
    w |= uint64_t(b.offset >> 3 & 0x1FFFFF) << 35;
    w |= uint64_t(cond) << 32;
    w |= uint64_t(b.offset >> 24 & 0xFF) << 24;
    w |= uint64_t(static_cast<uint32_t>(b.msfign)) << 21;
    w |= uint64_t(b.ub ? static_cast<uint32_t>(b.bdu) : 0u) << 15;
    w |= uint64_t(b.ub ? 1u : 0u) << 14;
    w |= uint64_t(static_cast<uint32_t>(b.bdi)) << 12;
    const bool uses_raddr = b.bdi == BranchDest::Register || (b.ub && b.bdu == BranchDest::Register);
    w |= uint64_t(uses_raddr ? b.branch_raddr : 0u) << 6;
    *word = w;
    return EncodeError::None;
  }

  Instruction w = instruction;
  EncodeError error = EncodeError::None;
  if (!order_add_operands(version, w, &error)) [[unlikely]] return error;

  const uint32_t sig = signal_value(version, w.sig);
  if (sig == 0xFFFFFFFFu) [[unlikely]] return EncodeError::BadSignal;

  // Small immediates.
  const uint32_t imm_bits = w.sig & (kSigSmallImmA | kSigSmallImmB | kSigSmallImmC | kSigSmallImmD);
  if (imm_bits) {
    if ((imm_bits & (imm_bits - 1)) != 0) [[unlikely]] return EncodeError::BadImmediate;
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(imm_bits)) - static_cast<uint32_t>(__builtin_ctz(kSigSmallImmA));
    if (w.raddr[slot] > 47) [[unlikely]] return EncodeError::BadImmediate;
    if (version == Version::V71) {
      const bool add_side = slot < 2;
      if (add_side ? w.add.op == AddOp::Nop : w.mul.op == MulOp::Nop) [[unlikely]] return EncodeError::BadImmediate;
    }
  }
  for (uint32_t k = 0; k < 4; ++k)
    if (w.raddr[k] > 63) [[unlikely]] return EncodeError::BadAddress;

  AluFields af, mf;
  if (const EncodeError e = add_fields(version, w, &af); e != EncodeError::None) [[unlikely]] return e;
  if (const EncodeError e = mul_fields(version, w, &mf); e != EncodeError::None) [[unlikely]] return e;
  if (af.waddr > 63 || mf.waddr > 63) [[unlikely]] return EncodeError::BadAddress;
  const bool add_magic_dest = af.magic && add_class(w.add.op) != Cls::LdvpmOut;
  if (add_magic_dest && kAddOpInfo[static_cast<uint8_t>(w.add.op)].result && magic_reserved(version, static_cast<uint8_t>(af.waddr))) [[unlikely]]
    return EncodeError::BadAddress;
  if (mf.magic && kMulOpInfo[static_cast<uint8_t>(w.mul.op)].result && magic_reserved(version, static_cast<uint8_t>(mf.waddr))) [[unlikely]]
    return EncodeError::BadAddress;

  uint8_t cond = 0;
  if (sig_writes_address(w.sig)) {
    if (w.ac != Cond::None || w.mc != Cond::None || w.apf != PushFlag::None || w.mpf != PushFlag::None || w.auf != UpdateFlag::None ||
        w.muf != UpdateFlag::None) [[unlikely]]
      return EncodeError::BadFlags;
    if (w.sig_addr > 63) [[unlikely]] return EncodeError::BadAddress;
    if (w.sig_magic && magic_reserved(version, w.sig_addr)) [[unlikely]] return EncodeError::BadAddress;
    cond = static_cast<uint8_t>((w.sig_magic ? 64u : 0u) | w.sig_addr);
  } else if (!pack_cond(w.ac, w.mc, w.apf, w.mpf, w.auf, w.muf, &cond)) [[unlikely]] {
    return EncodeError::BadFlags;
  }

  uint64_t out = 0;
  out |= uint64_t(mf.opcode & 63) << 58;
  out |= uint64_t(sig & 31) << 53;
  out |= uint64_t(cond & 127) << 46;
  out |= uint64_t(mf.magic ? 1u : 0u) << 45;
  out |= uint64_t(af.magic ? 1u : 0u) << 44;
  out |= uint64_t(mf.waddr & 63) << 38;
  out |= uint64_t(af.waddr & 63) << 32;
  out |= uint64_t(af.opcode & 255) << 24;
  if (version == Version::V42) {
    out |= uint64_t(mf.sel & 7) << 21;
    out |= uint64_t(mf.sel2 & 7) << 18;
    out |= uint64_t(af.sel & 7) << 15;
    out |= uint64_t(af.sel2 & 7) << 12;
    // raddr_a and raddr_b only matter where a mux names them (or the small immediate); keep them as given.
    out |= uint64_t(w.raddr[0] & 63) << 6;
    out |= uint64_t(w.raddr[1] & 63);
  } else {
    const uint32_t raddr_c = w.raddr[2], raddr_d = mf.sel_is_selector ? mf.sel : w.raddr[3];
    const uint32_t raddr_a = w.raddr[0], raddr_b = af.sel_is_selector ? af.sel : w.raddr[1];
    out |= uint64_t(raddr_c & 63) << 18;
    out |= uint64_t(raddr_d & 63) << 12;
    out |= uint64_t(raddr_a & 63) << 6;
    out |= uint64_t(raddr_b & 63);
  }
  Instruction back;
  if (!decode(version, out, &back) || !equivalent(version, back, w)) [[unlikely]] return EncodeError::NotRoundTrip;
  *word = out;
  return EncodeError::None;
}

bool decode(Version version, uint64_t word, Instruction* out) {
  *out = Instruction{};
  const uint32_t op_mul = static_cast<uint32_t>(word >> 58 & 63);
  const uint32_t sig = static_cast<uint32_t>(word >> 53 & 31);
  if (op_mul == 0) {
    if ((sig >> 3) != 2) [[unlikely]] return false;
    Instruction& b = *out;
    b.branch = true;
    const uint32_t cond = static_cast<uint32_t>(word >> 32 & 7);
    const uint32_t msfign = static_cast<uint32_t>(word >> 21 & 3);
    if (cond == 1 || msfign == 3) [[unlikely]] return false;
    b.bcond = static_cast<BranchCond>(cond);
    b.msfign = static_cast<MsfIgn>(msfign);
    b.offset = static_cast<uint32_t>(word >> 35 & 0x1FFFFF) << 3 | static_cast<uint32_t>(word >> 24 & 0xFF) << 24;
    b.ub = (word >> 14 & 1) != 0;
    b.bdu = b.ub ? static_cast<BranchDest>(word >> 15 & 3) : BranchDest::Relative;
    if (b.ub && (word >> 17 & 1)) [[unlikely]] return false;   // bdu is a 2-bit encoding in a 3-bit field
    b.bdi = static_cast<BranchDest>(word >> 12 & 3);
    const bool uses_raddr = b.bdi == BranchDest::Register || (b.ub && b.bdu == BranchDest::Register);
    b.branch_raddr = uses_raddr ? static_cast<uint8_t>(word >> 6 & 63) : 0;
    return true;
  }
  const uint32_t sigs = signal_table(version)[sig];
  if (sigs == kSigReserved) [[unlikely]] return false;
  out->sig = sigs;
  const uint32_t cond = static_cast<uint32_t>(word >> 46 & 127);
  if (sig_writes_address(sigs)) {
    out->sig_magic = (cond & 64) != 0;
    out->sig_addr = static_cast<uint8_t>(cond & 63);
  } else if (!unpack_cond(static_cast<uint8_t>(cond), &out->ac, &out->mc, &out->apf, &out->mpf, &out->auf, &out->muf)) [[unlikely]] {
    return false;
  }
  const bool mm = (word >> 45 & 1) != 0, ma = (word >> 44 & 1) != 0;
  const uint32_t waddr_m = static_cast<uint32_t>(word >> 38 & 63), waddr_a = static_cast<uint32_t>(word >> 32 & 63);
  const uint32_t op_add = static_cast<uint32_t>(word >> 24 & 255);
  if (version == Version::V42) {
    out->raddr[0] = static_cast<uint8_t>(word >> 6 & 63);
    out->raddr[1] = static_cast<uint8_t>(word & 63);
    const uint32_t mul_b = static_cast<uint32_t>(word >> 21 & 7), mul_a = static_cast<uint32_t>(word >> 18 & 7);
    const uint32_t add_b = static_cast<uint32_t>(word >> 15 & 7), add_a = static_cast<uint32_t>(word >> 12 & 7);
    if (!decode_add(version, op_add, add_b, add_a, ma, waddr_a, out)) [[unlikely]] return false;
    if (!decode_mul(version, op_mul, mul_b, mul_a, mm, waddr_m, out)) [[unlikely]] return false;
  } else {
    out->raddr[0] = static_cast<uint8_t>(word >> 6 & 63);
    out->raddr[1] = static_cast<uint8_t>(word & 63);
    out->raddr[2] = static_cast<uint8_t>(word >> 18 & 63);
    out->raddr[3] = static_cast<uint8_t>(word >> 12 & 63);
    if (!decode_add(version, op_add, out->raddr[1], 0, ma, waddr_a, out)) [[unlikely]] return false;
    if (!decode_mul(version, op_mul, out->raddr[3], 0, mm, waddr_m, out)) [[unlikely]] return false;
  }
  // What the encoder refuses is no instruction either: a small-immediate index past the table, (7.1) one on an ALU with no op, and a write to a
  // reserved magic address.
  const uint32_t imm_bits = sigs & (kSigSmallImmA | kSigSmallImmB | kSigSmallImmC | kSigSmallImmD);
  if (imm_bits) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(imm_bits)) - static_cast<uint32_t>(__builtin_ctz(kSigSmallImmA));
    if (out->raddr[slot] > 47) [[unlikely]] return false;
    if (version == Version::V71 && (slot < 2 ? out->add.op == AddOp::Nop : out->mul.op == MulOp::Nop)) [[unlikely]] return false;
  }
  const Cls acls = add_class(out->add.op);
  if (kAddOpInfo[static_cast<uint8_t>(out->add.op)].result && out->add.magic && acls != Cls::Stvpm && acls != Cls::LdvpmIn && acls != Cls::LdvpmOut &&
      magic_reserved(version, out->add.waddr)) [[unlikely]]
    return false;
  if (kMulOpInfo[static_cast<uint8_t>(out->mul.op)].result && out->mul.magic && magic_reserved(version, out->mul.waddr)) [[unlikely]] return false;
  if (sig_writes_address(sigs) && out->sig_magic && magic_reserved(version, out->sig_addr)) [[unlikely]] return false;
  return true;
}

bool equivalent(Version version, const Instruction& a, const Instruction& b) {
  if (a.branch != b.branch) return false;
  if (a.branch) {
    if (a.bcond != b.bcond || a.msfign != b.msfign || a.bdi != b.bdi || a.ub != b.ub || a.offset != b.offset) return false;
    if (a.ub && a.bdu != b.bdu) return false;
    const bool uses_raddr = a.bdi == BranchDest::Register || (a.ub && a.bdu == BranchDest::Register);
    return !uses_raddr || a.branch_raddr == b.branch_raddr;
  }
  if (a.sig != b.sig) return false;
  if (sig_writes_address(a.sig)) {
    if (a.sig_addr != b.sig_addr || a.sig_magic != b.sig_magic) return false;
  } else if (a.ac != b.ac || a.mc != b.mc || a.apf != b.apf || a.mpf != b.mpf || a.auf != b.auf || a.muf != b.muf) {
    return false;
  }
  // add ALU
  if (a.add.op != b.add.op) return false;
  const OpInfo ai = kAddOpInfo[static_cast<uint8_t>(a.add.op)];
  const Cls acls = add_class(a.add.op);
  if (ai.result && acls != Cls::Stvpm) {
    if (a.add.waddr != b.add.waddr) return false;
    if (acls != Cls::LdvpmIn && acls != Cls::LdvpmOut && a.add.magic != b.add.magic) return false;
  }
  if (a.add.a_unpack != b.add.a_unpack || a.add.b_unpack != b.add.b_unpack || a.add.pack != b.add.pack || a.add.raw != b.add.raw) return false;
  // mul ALU
  if (a.mul.op != b.mul.op) return false;
  const OpInfo mi = kMulOpInfo[static_cast<uint8_t>(a.mul.op)];
  if (mi.result && (a.mul.waddr != b.mul.waddr || a.mul.magic != b.mul.magic)) return false;
  if (a.mul.a_unpack != b.mul.a_unpack || a.mul.b_unpack != b.mul.b_unpack || a.mul.pack != b.mul.pack) return false;
  // operands
  if (version == Version::V42) {
    if (ai.operands >= 1 && a.add.a != b.add.a) return false;
    if (ai.operands >= 2 && a.add.b != b.add.b) return false;
    if (mi.operands >= 1 && a.mul.a != b.mul.a) return false;
    if (mi.operands >= 2 && a.mul.b != b.mul.b) return false;
    bool ra = false, rb = false;
    (void)used_operand_reads(version, a, &ra, &rb);
    if (ra && a.raddr[0] != b.raddr[0]) return false;
    if (rb && a.raddr[1] != b.raddr[1]) return false;
    return true;
  }
  const bool used[4] = {ai.operands >= 1, ai.operands >= 2, mi.operands >= 1, mi.operands >= 2};
  for (uint32_t k = 0; k < 4; ++k)
    if (used[k] && a.raddr[k] != b.raddr[k]) return false;
  return true;
}

// ---- validator

namespace {

bool add_is_sfu(AddOp op) {
  return op == AddOp::Recip || op == AddOp::Rsqrt || op == AddOp::Exp || op == AddOp::Log || op == AddOp::Sin || op == AddOp::Rsqrt2;
}

struct Facts {
  bool thrsw = false, branch = false, sfu = false, ldvary = false, ldunif_implicit = false;
  bool reads_r4 = false, writes_r4 = false;
  uint32_t units = 0;
  bool tlb_write = false, setmsf = false, msf_read = false, msf_branch = false;
  bool vpm_write = false, vpmwt = false, tmuwt = false, multop = false, umul24 = false;
  bool reserved = false;
  uint64_t rf_writes = 0;       // bit n: rf n written (either ALU or a signal)
  uint64_t alu_rf_writes = 0;   // by the ALUs only
  uint64_t sfu_dest = 0;        // 7.1: the register an SFU op writes
  uint64_t rf_reads = 0;        // registers read as operands
  bool small_imm_bad = false;
};

Facts facts_of(Version v, const Instruction& i) {
  Facts f;
  if (i.branch) {
    f.branch = true;
    f.msf_branch = i.msfign != MsfIgn::None && i.bcond != BranchCond::Always && i.bcond != BranchCond::A0 && i.bcond != BranchCond::Na0;
    return f;
  }
  f.thrsw = (i.sig & kSigThrsw) != 0;
  f.ldvary = (i.sig & kSigLdvary) != 0;
  f.ldunif_implicit = (i.sig & (kSigLdunif | kSigLdunifa)) != 0;
  const OpInfo ai = kAddOpInfo[static_cast<uint8_t>(i.add.op)], mi = kMulOpInfo[static_cast<uint8_t>(i.mul.op)];
  const Cls acls = add_class(i.add.op);
  const bool add_writes = ai.result && acls != Cls::Stvpm;
  const bool add_magic = add_writes && i.add.magic && acls != Cls::LdvpmIn && acls != Cls::LdvpmOut;
  const bool mul_writes = mi.result;
  uint32_t units = 0;
  auto magic_write = [&](uint8_t w) {
    if (magic_reserved(v, w)) f.reserved = true;
    if (magic_is_tmu(w)) ++units;
    if (v == Version::V42 && magic_is_sfu(w)) {
      ++units;
      f.sfu = true;
    }
    if (magic_is_vpm(w)) {
      ++units;
      f.vpm_write = true;
    }
    if (magic_is_tlb(w)) {
      ++units;
      f.tlb_write = true;
    }
    if (magic_is_sync(w)) ++units;
    if (v == Version::V42 && w == kWaddrR4) f.writes_r4 = true;
  };
  if (add_writes) {
    if (add_magic) magic_write(i.add.waddr);
    else {
      f.rf_writes |= 1ull << i.add.waddr;
      f.alu_rf_writes |= 1ull << i.add.waddr;
    }
  }
  if (mul_writes) {
    if (i.mul.magic) magic_write(i.mul.waddr);
    else {
      f.rf_writes |= 1ull << i.mul.waddr;
      f.alu_rf_writes |= 1ull << i.mul.waddr;
    }
  }
  if (sig_writes_address(i.sig)) {
    if (i.sig_magic) {
      if (magic_reserved(v, i.sig_addr)) f.reserved = true;
      if (v == Version::V42 && i.sig_addr == kWaddrR4) f.writes_r4 = true;
    } else {
      f.rf_writes |= 1ull << i.sig_addr;
    }
  }
  if (add_is_sfu(i.add.op)) {
    f.sfu = true;
    ++units;
    if (!i.add.magic) f.sfu_dest |= 1ull << i.add.waddr;
  }
  if (acls == Cls::Stvpm) {
    ++units;
    f.vpm_write = true;
  }
  if (i.sig & (kSigLdtlb | kSigLdtlbu)) ++units;
  if (i.sig & kSigLdvpm) ++units;
  if (v == Version::V42 && (i.sig & kSigLdtmu)) ++units;
  f.units = units;
  f.setmsf = i.add.op == AddOp::Setmsf;
  f.msf_read = i.add.op == AddOp::Msf;
  f.vpmwt = i.add.op == AddOp::Vpmwt;
  f.tmuwt = i.add.op == AddOp::Tmuwt;
  f.multop = i.mul.op == MulOp::Multop;
  f.umul24 = i.mul.op == MulOp::Umul24;
  if (v == Version::V42) {
    const Mux m[4] = {i.add.a, i.add.b, i.mul.a, i.mul.b};
    const bool used[4] = {ai.operands >= 1, ai.operands >= 2, mi.operands >= 1, mi.operands >= 2};
    for (uint32_t k = 0; k < 4; ++k) {
      if (!used[k]) continue;
      f.reads_r4 |= m[k] == Mux::R4;
      if (m[k] == Mux::A) f.rf_reads |= 1ull << i.raddr[0];
      if (m[k] == Mux::B && !(i.sig & kSigSmallImmB)) f.rf_reads |= 1ull << i.raddr[1];
    }
  } else {
    const bool used[4] = {ai.operands >= 1, ai.operands >= 2, mi.operands >= 1, mi.operands >= 2};
    const uint32_t imm[4] = {kSigSmallImmA, kSigSmallImmB, kSigSmallImmC, kSigSmallImmD};
    for (uint32_t k = 0; k < 4; ++k)
      if (used[k] && !(i.sig & imm[k])) f.rf_reads |= 1ull << i.raddr[k];
    const uint32_t bits = i.sig & (kSigSmallImmA | kSigSmallImmB | kSigSmallImmC | kSigSmallImmD);
    if ((bits & (bits - 1)) != 0) f.small_imm_bad = true;
    if ((bits & (kSigSmallImmA | kSigSmallImmB)) && i.add.op == AddOp::Nop) f.small_imm_bad = true;
    if ((bits & (kSigSmallImmC | kSigSmallImmD)) && i.mul.op == MulOp::Nop) f.small_imm_bad = true;
  }
  return f;
}

}  // namespace

const char* validate_error_name(ValidateError error) {
  static constexpr const char* kNames[] = {"none", "undecodable", "branch delay slot", "thrsw delay slot", "write after thread end", "SFU hazard",
                                           "ldunif after ldvary", "two units in one instruction", "MSF after the Z write", "small immediate",
                                           "rtop clobbered by thrsw", "tmuwt last (GFXH-1625)", "no vpmwt (GFXH-1684)", "no thread end",
                                           "reserved magic address"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

ValidateResult validate(Version version, ArrayView<const uint64_t> program, const ValidateOptions& options) {
  ValidateResult result;
  auto fail = [&](ValidateError e, uint32_t index) {
    result.error = e;
    result.index = index;
    return result;
  };
  const uint32_t n = static_cast<uint32_t>(program.size());
  if (n < 3) [[unlikely]] return fail(ValidateError::NoThreadEnd, 0);

  // Facts of every instruction (a ring of the last four is enough for the windows, but programs are small and the facts small too: decode
  // twice instead of keeping a list, so no allocation is needed).
  auto facts_at = [&](uint32_t index, Facts* f) -> bool {
    Instruction i;
    if (!decode(version, program[index], &i)) return false;
    *f = facts_of(version, i);
    return true;
  };

  int64_t last_thrsw = -1, previous_thrsw = -1;
  uint32_t switches = 0;
  int64_t last_vpm_write = -1, last_vpmwt = -1;
  bool z_written = false, rtop_pending = false, rtop_clobbered = false;
  for (uint32_t k = 0; k < n; ++k) {
    Facts f;
    if (!facts_at(k, &f)) [[unlikely]] return fail(ValidateError::Undecodable, k);
    if (f.reserved) [[unlikely]] return fail(ValidateError::ReservedMagic, k);
    if (f.units > 1) [[unlikely]] return fail(ValidateError::TooManyUnits, k);
    if (f.small_imm_bad) [[unlikely]] return fail(ValidateError::SmallImmediate, k);
    // 1: branch delay slots
    if (f.branch) {
      for (uint32_t d = 1; d <= 3 && k + d < n; ++d) {
        Facts g;
        if (!facts_at(k + d, &g)) [[unlikely]] return fail(ValidateError::Undecodable, k + d);
        if (g.branch || g.thrsw) [[unlikely]] return fail(ValidateError::BranchDelay, k + d);
      }
    }
    // 2: thrsw delay slots
    if (f.thrsw) {
      for (uint32_t d = 1; d <= 2 && k + d < n; ++d) {
        Facts g;
        if (!facts_at(k + d, &g)) [[unlikely]] return fail(ValidateError::Undecodable, k + d);
        if ((g.thrsw && d != 1) || g.branch || g.sfu) [[unlikely]] return fail(ValidateError::ThrswDelay, k + d);
        if (g.ldvary && (version == Version::V42 || d == 2)) [[unlikely]] return fail(ValidateError::ThrswDelay, k + d);
      }
      if (last_thrsw < 0 || last_thrsw != static_cast<int64_t>(k) - 1) ++switches;   // the second thrsw of a double is the same switch
      previous_thrsw = last_thrsw;
      last_thrsw = k;
      if (rtop_pending) rtop_clobbered = true;
    }
    // 4: SFU results
    if (f.sfu && k + 1 < n) {
      Facts g;
      if (!facts_at(k + 1, &g)) [[unlikely]] return fail(ValidateError::Undecodable, k + 1);
      if (g.sfu) [[unlikely]] return fail(ValidateError::SfuHazard, k + 1);
      if (version == Version::V42 && (g.reads_r4 || g.writes_r4)) [[unlikely]] return fail(ValidateError::SfuHazard, k + 1);
      if (version == Version::V71 && (g.rf_reads & f.sfu_dest)) [[unlikely]] return fail(ValidateError::SfuHazard, k + 1);
    }
    // 5: ldunif / ldunifa right after ldvary
    if (f.ldvary && k + 1 < n) {
      Facts g;
      if (!facts_at(k + 1, &g)) [[unlikely]] return fail(ValidateError::Undecodable, k + 1);
      if (g.ldunif_implicit) [[unlikely]] return fail(ValidateError::LdvaryLdunif, k + 1);
    }
    // 7: after the first TLB Z write
    if (options.stage == ProgramStage::Fragment && options.fragment_writes_z) {
      if (z_written && (f.setmsf || f.msf_read || f.msf_branch)) [[unlikely]] return fail(ValidateError::MsfAfterZ, k);
      if (f.tlb_write) z_written = true;
    }
    // 9: multop / umul24 across a thread switch
    if (f.umul24) {
      if (rtop_pending && rtop_clobbered) [[unlikely]] return fail(ValidateError::RtopClobbered, k);
      rtop_pending = false;
    }
    if (f.multop) {
      rtop_pending = true;
      rtop_clobbered = false;
    }
    if (f.vpm_write) last_vpm_write = k;
    if (f.vpmwt) last_vpmwt = k;
  }
  // 12: the program ends two instructions after the final thrsw; more than one switch needs the double thrsw at the end.
  if (last_thrsw != static_cast<int64_t>(n) - 3) [[unlikely]] return fail(ValidateError::NoThreadEnd, n - 1);
  if (switches > 1 && previous_thrsw != last_thrsw - 1) [[unlikely]] return fail(ValidateError::NoThreadEnd, static_cast<uint32_t>(last_thrsw));
  // 3: writes after thread end
  {
    Facts t;
    if (!facts_at(static_cast<uint32_t>(last_thrsw), &t)) [[unlikely]] return fail(ValidateError::Undecodable, static_cast<uint32_t>(last_thrsw));
    if (version == Version::V71 && t.alu_rf_writes) [[unlikely]] return fail(ValidateError::ThreadEndWrite, static_cast<uint32_t>(last_thrsw));
    for (uint32_t k = static_cast<uint32_t>(last_thrsw) + 1; k < n; ++k) {
      Facts g;
      if (!facts_at(k, &g)) [[unlikely]] return fail(ValidateError::Undecodable, k);
      const uint64_t forbidden = version == Version::V42 ? ~0ull : (1ull << 2 | 1ull << 3);
      if (g.rf_writes & forbidden) [[unlikely]] return fail(ValidateError::ThreadEndWrite, k);
    }
  }
  // 10: GFXH-1625
  if (version == Version::V42) {
    Facts g;
    if (!facts_at(n - 1, &g)) [[unlikely]] return fail(ValidateError::Undecodable, n - 1);
    if (g.tmuwt) [[unlikely]] return fail(ValidateError::TmuwtLast, n - 1);
  }
  // 11: GFXH-1684
  if (version == Version::V42 &&
      (options.stage == ProgramStage::Vertex || options.stage == ProgramStage::Coordinate || options.stage == ProgramStage::Geometry)) {
    if (last_vpmwt < 0 || last_vpmwt < last_vpm_write) [[unlikely]] return fail(ValidateError::NoVpmwt, n - 1);
  }
  return result;
}

}  // namespace hardware::vc6_v3d::qpu
