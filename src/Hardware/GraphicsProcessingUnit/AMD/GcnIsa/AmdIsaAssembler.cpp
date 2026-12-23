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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint32_t kNoMsb = 4;   // operand() slot index for fields that hold no VGPR MSBs

// Format prefixes (5.2).
constexpr uint32_t kSop2 = 0x2u << 30, kSopk = 0xBu << 28, kSop1 = 0x17Du << 23, kSopc = 0x17Eu << 23, kSopp = 0x17Fu << 23;
constexpr uint32_t kSmrd = 0x18u << 27, kSmemGfx8 = 0x30u << 26, kSmemGfx10 = 0x3Du << 26;
constexpr uint32_t kVop1 = 0x3Fu << 25, kVopc = 0x3Eu << 25;
constexpr uint32_t kVop3Gfx6 = 0x34u << 26, kVop3Gfx10 = 0x35u << 26;
constexpr uint32_t kVop3pGfx9 = 0x1A7u << 23, kVop3pGfx10 = 0xCCu << 24;

constexpr bool fits_signed(int64_t v, uint32_t bits) { return v >= -(int64_t{1} << (bits - 1)) && v < (int64_t{1} << (bits - 1)); }

// gfx1251 DPALU_DPP (GcnShaderIsa.Gfx125Gfx13.md, "Instructions added by gfx1251"): DPP16 with row_share only, on the 64-bit VALU
// instructions and 32-bit multiplies the LLVM tests show; gfx1250 encodes these instructions but refuses any DPP on them.
constexpr Vop1 kDpaluVop1[] = {Vop1::v_cvt_f64_f32, Vop1::v_cvt_f64_i32, Vop1::v_cvt_f64_u32, Vop1::v_mov_b64};
constexpr Vop3 kDpaluVop3[] = {Vop3::v_ashrrev_i64, Vop3::v_div_fixup_f64, Vop3::v_div_scale_f64, Vop3::v_fma_f64,  Vop3::v_lshrrev_b64,
                               Vop3::v_mad_i64_i32, Vop3::v_mad_u64_u32,   Vop3::v_maximum_f64,   Vop3::v_minimum_f64, Vop3::v_mul_hi_i32,
                               Vop3::v_mul_hi_u32,  Vop3::v_mul_lo_u32};

bool dpalu_instruction(Format format, uint16_t index) {
  if (format == Format::Vop1) {
    for (const Vop1 op : kDpaluVop1)
      if (static_cast<uint16_t>(op) == index) return true;
  } else if (format == Format::Vop3) {
    for (const Vop3 op : kDpaluVop3)
      if (static_cast<uint16_t>(op) == index) return true;
  }
  return false;
}

// Whether the extension word is allowed on this instruction under the GFX12.5 DPALU rule (true where the rule does not apply).
bool dpalu_allows(const IsaTarget& t, Format format, uint16_t index, const VopExtension& ext) {
  if (t.level != GfxLevel::Gfx12_5 || ext.kind == VopExtension::Kind::None || !dpalu_instruction(format, index)) return true;
  if ((t.quirks & kQuirkGfx1251) == 0 || ext.kind != VopExtension::Kind::Dpp16) return false;
  return ext.dpp16.ctrl >= 0x150 && ext.dpp16.ctrl <= 0x15F;   // row_share
}

}  // namespace

const char* encode_status_name(EncodeStatus status) {
  static constexpr const char* kNames[] = {"ok",           "out of memory", "not on this generation", "bad operand",
                                           "literal not allowed", "two literals", "field out of range", "VGPR MSB mismatch",
                                           "VOPD pairing rule"};
  const uint32_t i = static_cast<uint8_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

const char* vopd_violation_name(VopdViolation v) {
  static constexpr const char* kNames[] = {"none", "not on this generation", "not a VGPR", "destinations of equal parity",
                                           "destinations overlap", "src0 in one bank", "vsrc1 in one bank", "accumulators of equal parity",
                                           "src0 of equal parity", "vsrc1 of equal parity", "literal", "too many scalar values",
                                           "missing or extra K"};
  const uint32_t i = static_cast<uint8_t>(v);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

namespace {

// What the VOPD rules need to know about a half's operation.
struct VopdOp {
  bool takes_k;       // v_dual_fmaak_f32 / v_dual_fmamk_f32: a literal K
  bool accumulates;   // v_dual_fmac_f32 / v_dual_dot2acc_*: src2 is the destination
  bool mov;           // v_dual_mov_b32: no vsrc1
  bool reads_vcc;     // v_dual_cndmask_b32
};
template <typename Op>
constexpr VopdOp vopd_op(Op op) {
  return VopdOp{op == Op::v_dual_fmaak_f32 || op == Op::v_dual_fmamk_f32,
                op == Op::v_dual_fmac_f32 || op == Op::v_dual_dot2acc_f32_f16 || op == Op::v_dual_dot2acc_f32_bf16, op == Op::v_dual_mov_b32,
                op == Op::v_dual_cndmask_b32};
}

constexpr bool is_scalar(const Operand& op) {
  return op.kind != OperandKind::None && op.kind != OperandKind::Vgpr && op.kind != OperandKind::InlineInt && op.kind != OperandKind::InlineFloat;
}
constexpr bool same_operand(const Operand& a, const Operand& b) {
  return a.kind == b.kind && a.index == b.index && a.value == b.value && a.value_hi == b.value_hi && a.high == b.high;
}

// The distinct scalar values a pair reads (rule 5): at most two, and at most one per half.
struct ScalarSet {
  Operand values[4];
  uint32_t count = 0;
  void add(const Operand& op) {
    for (uint32_t i = 0; i < count; ++i)
      if (same_operand(values[i], op)) return;
    if (count < 4) values[count++] = op;
  }
};

}  // namespace

VopdViolation vopd_check(const IsaTarget& t, VopdX opx, const VopdHalf& x, VopdY opy, const VopdHalf& y, const Operand& k) {
  if (below(t, GfxLevel::Gfx11)) [[unlikely]] return VopdViolation::NotOnTarget;
  const OpcodeColumn column = opcode_column(t.level);
  if (opcode_of(opx, column) == kNo || opcode_of(opy, column) == kNo) [[unlikely]] return VopdViolation::NotOnTarget;
  const VopdOp ox = vopd_op(opx), oy = vopd_op(opy);
  if (x.dst.kind != OperandKind::Vgpr || y.dst.kind != OperandKind::Vgpr) [[unlikely]] return VopdViolation::NotVgpr;
  if ((!ox.mov && x.vsrc1.kind != OperandKind::Vgpr) || (!oy.mov && y.vsrc1.kind != OperandKind::Vgpr)) [[unlikely]] return VopdViolation::NotVgpr;
  if ((ox.mov && x.vsrc1.kind != OperandKind::None) || (oy.mov && y.vsrc1.kind != OperandKind::None)) [[unlikely]] return VopdViolation::NotVgpr;
  // Rule 1.
  if (x.dst.index == y.dst.index) [[unlikely]] return VopdViolation::DstOverlap;
  if (((x.dst.index ^ y.dst.index) & 1u) == 0) [[unlikely]] return VopdViolation::DstParity;
  // K, then rule 5: one literal value for the pair, one scalar value per half, two per pair.
  const bool needs_k = ox.takes_k || oy.takes_k;
  if (needs_k != (k.kind == OperandKind::Literal)) [[unlikely]] return VopdViolation::MissingK;
  const Operand* literals[3] = {&x.src0, &y.src0, &k};
  const Operand* first_literal = nullptr;
  for (const Operand* l : literals) {
    if (l->kind == OperandKind::Literal64) [[unlikely]] return VopdViolation::Literal;
    if (l->kind != OperandKind::Literal) continue;
    if (first_literal == nullptr) first_literal = l;
    else if (l->value != first_literal->value) [[unlikely]] return VopdViolation::Literal;
  }
  // A literal src0 equal to K is one value, as in VOP2.
  const auto half_scalars = [&](const VopdHalf& h, const VopdOp& o, ScalarSet* set) {
    if (is_scalar(h.src0)) set->add(h.src0);
    if (o.takes_k) set->add(k);
    if (o.reads_vcc) set->add(vcc());
  };
  ScalarSet sx, sy, pair;
  half_scalars(x, ox, &sx);
  half_scalars(y, oy, &sy);
  if (sx.count > 1 || sy.count > 1) [[unlikely]] return VopdViolation::ScalarCount;
  half_scalars(x, ox, &pair);
  half_scalars(y, oy, &pair);
  if (pair.count > 2) [[unlikely]] return VopdViolation::ScalarCount;
  // Rules 2 to 4: the source ports.
  const bool skip_sources = ox.mov && oy.mov && at_least(t, GfxLevel::Gfx11_7);
  if (!skip_sources) {
    const bool interlock = t.level == GfxLevel::Gfx11 || t.level == GfxLevel::Gfx11_5;   // rule 3
    const bool shared_read = t.level == GfxLevel::Gfx12;                                // rule 4, second half
    const auto port = [&](const Operand& a, const Operand& b, VopdViolation bank, VopdViolation parity) {
      if (a.kind != OperandKind::Vgpr || b.kind != OperandKind::Vgpr) return VopdViolation::None;
      if (shared_read && a.index == b.index) return VopdViolation::None;
      if ((a.index & 3u) == (b.index & 3u)) return bank;
      if (interlock && ((a.index ^ b.index) & 1u) == 0) return parity;
      return VopdViolation::None;
    };
    VopdViolation v = port(x.src0, y.src0, VopdViolation::Src0Bank, VopdViolation::Src0Parity);
    if (v != VopdViolation::None) [[unlikely]] return v;
    v = port(x.vsrc1, y.vsrc1, VopdViolation::Vsrc1Bank, VopdViolation::Vsrc1Parity);
    if (v != VopdViolation::None) [[unlikely]] return v;
    if (ox.accumulates && oy.accumulates && ((x.dst.index ^ y.dst.index) & 1u) == 0) [[unlikely]] return VopdViolation::Src2Parity;
  }
  return VopdViolation::None;
}

bool dpp::valid(const IsaTarget& t, uint16_t ctrl) {
  if (below(t, GfxLevel::Gfx8)) return false;
  const bool gcn = below(t, GfxLevel::Gfx10);
  if (ctrl <= 0xFF) return true;
  if ((ctrl > 0x100 && ctrl <= 0x10F) || (ctrl > 0x110 && ctrl <= 0x11F) || (ctrl > 0x120 && ctrl <= 0x12F)) return true;
  if (ctrl == 0x140 || ctrl == 0x141) return true;
  if (ctrl == 0x130 || ctrl == 0x134 || ctrl == 0x138 || ctrl == 0x13C || ctrl == 0x142 || ctrl == 0x143) return gcn;
  if (ctrl >= 0x150 && ctrl <= 0x16F) return !gcn;
  return false;
}

uint16_t vop3_promoted_opcode(const IsaTarget& t, Vop3Opcode op) {
  const OpcodeColumn column = opcode_column(t.level);
  const uint16_t base = table_opcode(op.format, op.index, column);
  if (base == kNo) return kNo;
  const Vop3Family family = vop3_family(t.level);
  switch (op.format) {
    case Format::Vop3: return base;
    case Format::Vopc: return base;
    case Format::Vop2: return static_cast<uint16_t>(base + 0x100);
    case Format::Vop1: return static_cast<uint16_t>(base + (family == Vop3Family::Gfx8 ? 0x140 : 0x180));
    case Format::Vintrp:
      // GFX8/9 add 0x270 (Linux SQ_V_INTRP_OFFSET); GFX10/10.3 follow LLVM's 0x200 (GcnShaderIsa.md 5.2.3); GFX6/7 and GFX11+ have none.
      if (family == Vop3Family::Gfx8) return static_cast<uint16_t>(base + 0x270);
      if (t.level == GfxLevel::Gfx10 || t.level == GfxLevel::Gfx10_3) return static_cast<uint16_t>(base + 0x200);
      return kNo;
    default: return kNo;
  }
}

bool AmdIsaAssembler::fail(EncodeStatus status) {
  if (status_ == EncodeStatus::Ok) {
    status_ = status;
    error_at_ = size();
  }
  return false;
}

uint16_t AmdIsaAssembler::column_opcode(Format format, uint32_t index) {
  const uint16_t opcode = table_opcode(format, index, opcode_column(target_.level));
  if (opcode != kNo || target_.level != GfxLevel::Gfx12_5 || (target_.quirks & kQuirkGfx1251) == 0) return opcode;
  return gfx1251_opcode(format, index);   // the instructions gfx1251 adds to gfx1250
}

bool AmdIsaAssembler::operand(const Operand& op, Slot slot, uint32_t msb_slot, Literal* lit, uint16_t* code) {
  EncodedOperand e;
  const OperandStatus st = encode_operand(target_, op, slot, &e);
  if (st != OperandStatus::Ok) [[unlikely]] return fail(st == OperandStatus::NotOnTarget ? EncodeStatus::NotOnTarget : EncodeStatus::BadOperand);
  if (op.kind == OperandKind::Vgpr && target_.level == GfxLevel::Gfx12_5) {
    if (!msb_known_) [[unlikely]] return fail(EncodeStatus::VgprMsb);
    const uint32_t expected = msb_slot < kNoMsb ? msb_[msb_slot] : 0u;
    if (vgpr_msb(op) != expected) [[unlikely]] return fail(EncodeStatus::VgprMsb);
  }
  if (e.literal_dwords != 0) {
    if (!lit) [[unlikely]] return fail(EncodeStatus::LiteralNotAllowed);
    const uint32_t hi = e.literal_dwords == 2 ? op.value_hi : 0u;
    if (lit->dwords == 0) {
      lit->dwords = e.literal_dwords;
      lit->lo = op.value;
      lit->hi = hi;
    } else if (lit->dwords != e.literal_dwords || lit->lo != op.value || lit->hi != hi) [[unlikely]] {
      return fail(EncodeStatus::TwoLiterals);
    }
  }
  *code = e.code;
  return true;
}

bool AmdIsaAssembler::put(ArrayView<const uint32_t> words, const Literal& lit) {
  uint32_t buffer[8];
  uint32_t n = 0;
  for (const uint32_t w : words) buffer[n++] = w;
  if (lit.dwords >= 1) buffer[n++] = lit.lo;
  if (lit.dwords == 2) buffer[n++] = lit.hi;
  if (!words_.append(ArrayView<const uint32_t>(buffer, n))) [[unlikely]] return fail(EncodeStatus::OutOfMemory);
  return true;
}

void AmdIsaAssembler::emit(uint32_t word) {
  if (!ok()) return;
  const uint32_t w[1] = {word};
  (void)put(ArrayView<const uint32_t>(w, 1), Literal{});
}

// ---------------------------------------------------------------- scalar ALU

void AmdIsaAssembler::sop2(Sop2 op, const Operand& sdst, const Operand& src0, const Operand& src1) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Sop2, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x7F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  Literal lit;
  uint16_t d = 0, s0 = 0, s1 = 0;
  if (!operand(sdst, Slot::ScalarDst, kNoMsb, nullptr, &d) || !operand(src0, Slot::ScalarSrc, kNoMsb, &lit, &s0) ||
      !operand(src1, Slot::ScalarSrc, kNoMsb, &lit, &s1)) [[unlikely]]
    return;
  const uint32_t w[1] = {kSop2 | uint32_t{opc} << 23 | uint32_t{d} << 16 | uint32_t{s1} << 8 | s0};
  (void)put(ArrayView<const uint32_t>(w, 1), lit);
}

void AmdIsaAssembler::sop1(Sop1 op, const Operand& sdst, const Operand& src0) {
  if (!ok()) return;
  if (op == Sop1::s_setpc_b64 || op == Sop1::s_swappc_b64 || op == Sop1::s_set_pc_i64 || op == Sop1::s_swap_pc_i64) zero_vgpr_msb();
  const uint16_t opc = column_opcode(Format::Sop1, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  Literal lit;
  uint16_t d = 0, s0 = 0;
  // Some SOP1 instructions have no destination (s_setpc_b64, s_set_gpr_idx_idx ...): an unused sdst field is 0.
  if (sdst.kind != OperandKind::None && !operand(sdst, Slot::ScalarDst, kNoMsb, nullptr, &d)) [[unlikely]] return;
  if (!operand(src0, Slot::ScalarSrc, kNoMsb, &lit, &s0)) [[unlikely]] return;
  const uint32_t w[1] = {kSop1 | uint32_t{d} << 16 | uint32_t{opc} << 8 | s0};
  (void)put(ArrayView<const uint32_t>(w, 1), lit);
}

void AmdIsaAssembler::sopc(Sopc op, const Operand& src0, const Operand& src1) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Sopc, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x7F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  Literal lit;
  uint16_t s0 = 0, s1 = 0;
  if (!operand(src0, Slot::ScalarSrc, kNoMsb, &lit, &s0) || !operand(src1, Slot::ScalarSrc, kNoMsb, &lit, &s1)) [[unlikely]] return;
  const uint32_t w[1] = {kSopc | uint32_t{opc} << 16 | uint32_t{s1} << 8 | s0};
  (void)put(ArrayView<const uint32_t>(w, 1), lit);
}

void AmdIsaAssembler::sopk(Sopk op, const Operand& sdst, uint16_t simm16) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Sopk, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x1F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (op == Sopk::s_setreg_imm32_b32) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }   // needs its literal: sopk_literal
  if (op == Sopk::s_call_b64 || op == Sopk::s_call_i64) zero_vgpr_msb();
  uint16_t d = 0;
  if (sdst.kind != OperandKind::None && !operand(sdst, Slot::ScalarDst, kNoMsb, nullptr, &d)) [[unlikely]] return;
  const uint32_t w[1] = {kSopk | uint32_t{opc} << 23 | uint32_t{d} << 16 | simm16};
  if (!put(ArrayView<const uint32_t>(w, 1), Literal{})) [[unlikely]] return;
  if (op == Sopk::s_setreg_b32) track_setreg(simm16, nullptr);
}

void AmdIsaAssembler::sopk_literal(Sopk op, const Operand& sdst, uint16_t simm16, uint32_t literal_value) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Sopk, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (op != Sopk::s_setreg_imm32_b32) [[unlikely]] { fail(EncodeStatus::LiteralNotAllowed); return; }
  uint16_t d = 0;
  if (sdst.kind != OperandKind::None && !operand(sdst, Slot::ScalarDst, kNoMsb, nullptr, &d)) [[unlikely]] return;
  const uint32_t w[1] = {kSopk | uint32_t{opc} << 23 | uint32_t{d} << 16 | simm16};
  Literal lit;
  lit.dwords = 1;
  lit.lo = literal_value;
  if (!put(ArrayView<const uint32_t>(w, 1), lit)) [[unlikely]] return;
  track_setreg(simm16, &literal_value);
}

void AmdIsaAssembler::track_setreg(uint16_t simm16, const uint32_t* literal) {
  if (target_.level != GfxLevel::Gfx12_5) return;
  const uint32_t id = simm16 & 0x3Fu, offset = (simm16 >> 6) & 0x1Fu, size = ((simm16 >> 11) & 0x1Fu) + 1u;
  if (id != 1) return;   // MODE
  mode_setreg_end_ = this->size();
  // MODE [19:12] holds the MSBs: dst [13:12], src0 [15:14], src1 [17:16], src2 [19:18]. Only an immediate write of all eight bits
  // leaves them known (5.9.5: an s_setreg of MODE may clobber them).
  if (!literal || offset > 12 || offset + size < 20) {
    msb_known_ = false;
    return;
  }
  const uint32_t bits = (*literal >> (12 - offset)) & 0xFFu;
  for (uint32_t slot = 0; slot < 4; ++slot) msb_[slot] = static_cast<uint8_t>((bits >> (2 * slot)) & 3u);
  msb_known_ = true;
}

void AmdIsaAssembler::zero_vgpr_msb() {
  if (target_.level != GfxLevel::Gfx12_5) return;
  if (msb_known_ && (msb_[0] | msb_[1] | msb_[2] | msb_[3]) == 0) return;
  set_vgpr_msb(0, 0, 0, 0);
}

uint32_t AmdIsaAssembler::label() {
  if (ok()) zero_vgpr_msb();
  return size();
}

void AmdIsaAssembler::sopp(Sopp op, uint16_t simm16) {
  if (!ok()) return;
  // Branches leave with zero VGPR MSBs (GFX12.5, 5.9.5).
  if (static_cast<uint16_t>(op) >= static_cast<uint16_t>(Sopp::s_branch) && static_cast<uint16_t>(op) <= static_cast<uint16_t>(Sopp::s_cbranch_vccz)) {
    zero_vgpr_msb();
    if (!ok()) [[unlikely]] return;
  }
  const uint16_t opc = column_opcode(Format::Sopp, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x7F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  const uint32_t w[1] = {kSopp | uint32_t{opc} << 16 | simm16};
  (void)put(ArrayView<const uint32_t>(w, 1), Literal{});
}

void AmdIsaAssembler::branch(Sopp op, uint32_t target_dword) {
  if (!ok()) return;
  zero_vgpr_msb();   // before the offset is computed
  if (!ok()) [[unlikely]] return;
  const int64_t offset = int64_t{target_dword} - (int64_t{size()} + 1);
  if (!fits_signed(offset, 16)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  sopp(op, static_cast<uint16_t>(offset));
}

uint32_t AmdIsaAssembler::branch_forward(Sopp op) {
  if (ok()) zero_vgpr_msb();
  const uint32_t at = size();
  sopp(op, 0);
  return at;
}

void AmdIsaAssembler::patch_branch(uint32_t at, uint32_t target_dword) {
  if (!ok()) return;
  if (at >= size()) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  const int64_t offset = int64_t{target_dword} - (int64_t{at} + 1);
  if (!fits_signed(offset, 16)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  words_[at] = (words_[at] & 0xFFFF0000u) | static_cast<uint16_t>(offset);
}

// ---------------------------------------------------------------- scalar memory

void AmdIsaAssembler::smem(Smem op, const SmemArgs& a) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Smem, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if ((a.sbase & 1u) != 0 || a.sbase >= 128) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  const SmemFamily family = smem_family(target_.level);
  const bool gfx12_bits = a.scope != 0 || a.th != 0;
  const bool gfx125_bits = a.nv || a.scale_offset;
  if (family != SmemFamily::Gfx12 && gfx12_bits) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (gfx125_bits && below(target_, GfxLevel::Gfx12_5)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (a.scope > 3 || a.th > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  uint16_t sdata = 0;
  if (!operand(a.sdata, Slot::ScalarDst, kNoMsb, nullptr, &sdata)) [[unlikely]] return;
  const bool has_soffset = a.soffset.kind != OperandKind::None;
  uint16_t soffset = 0;
  if (has_soffset && !operand(a.soffset, Slot::ScalarDst, kNoMsb, nullptr, &soffset)) [[unlikely]] return;
  const uint32_t sbase = a.sbase >> 1;
  uint32_t w[2] = {0, 0};
  uint32_t n = 0;
  Literal lit;
  switch (family) {
    case SmemFamily::Smrd: {
      if (opc > 0x1F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      if (a.glc || a.dlc) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }   // SMEM glc exists from GFX8 on (5.7)
      uint32_t imm = 0, offset = 0;
      if (has_soffset) {
        if (a.offset != 0) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
        offset = soffset;
      } else {
        if (a.offset < 0 || (a.offset & 3) != 0) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
        const uint32_t dwords = static_cast<uint32_t>(a.offset) >> 2;
        if (dwords <= 0xFF) {
          imm = 1;
          offset = dwords;
        } else if (target_.level == GfxLevel::Gfx7) {
          offset = kOperandLiteral;   // GFX7: a literal dword offset follows
          lit.dwords = 1;
          lit.lo = dwords;
        } else {
          fail(EncodeStatus::FieldRange);
          return;
        }
      }
      w[n++] = kSmrd | uint32_t{opc} << 22 | uint32_t{sdata} << 15 | sbase << 9 | imm << 8 | offset;
      break;
    }
    case SmemFamily::Gfx8: {
      if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      if (a.dlc) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
      if (a.offset < 0 || a.offset > 0xFFFFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      uint32_t imm = 1, soe = 0, w1 = static_cast<uint32_t>(a.offset);
      if (has_soffset) {
        if (a.offset == 0) {
          imm = 0;
          w1 = soffset;
        } else if (target_.level == GfxLevel::Gfx9) {
          soe = 1;   // GFX9: an SGPR and an immediate offset
          w1 |= uint32_t{soffset} << 25;
        } else {
          fail(EncodeStatus::NotOnTarget);
          return;
        }
      }
      w[n++] = kSmemGfx8 | uint32_t{opc} << 18 | imm << 17 | uint32_t{a.glc} << 16 | soe << 14 | uint32_t{sdata} << 6 | sbase;
      w[n++] = w1;
      break;
    }
    case SmemFamily::Gfx10: {
      if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      if (!fits_signed(a.offset, 21)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      if (!has_soffset && !operand(null(), Slot::ScalarDst, kNoMsb, nullptr, &soffset)) [[unlikely]] return;
      const bool gfx11 = at_least(target_, GfxLevel::Gfx11);
      w[n++] = kSmemGfx10 | uint32_t{opc} << 18 | uint32_t{a.glc} << (gfx11 ? 14 : 16) | uint32_t{a.dlc} << (gfx11 ? 13 : 14) |
               uint32_t{sdata} << 6 | sbase;
      w[n++] = uint32_t{soffset} << 25 | (static_cast<uint32_t>(a.offset) & 0x1FFFFFu);
      break;
    }
    case SmemFamily::Gfx12: {
      if (opc > 0x3F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      if (a.glc || a.dlc) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
      if (!fits_signed(a.offset, 24)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
      if (!has_soffset && !operand(null(), Slot::ScalarDst, kNoMsb, nullptr, &soffset)) [[unlikely]] return;
      w[n++] = kSmemGfx10 | uint32_t{a.th} << 23 | uint32_t{a.scope} << 21 | uint32_t{a.nv} << 20 | uint32_t{opc} << 13 | uint32_t{sdata} << 6 |
               sbase;
      w[n++] = uint32_t{soffset} << 25 | uint32_t{a.scale_offset} << 24 | (static_cast<uint32_t>(a.offset) & 0xFFFFFFu);
      break;
    }
  }
  (void)put(ArrayView<const uint32_t>(w, n), lit);
}

// ---------------------------------------------------------------- vector ALU

bool AmdIsaAssembler::extension(const VopExtension& ext, const Operand& src0, bool vopc, uint16_t* src0_field, uint32_t* ext_word) {
  uint16_t r = 0;
  switch (ext.kind) {
    case VopExtension::Kind::None: return true;
    case VopExtension::Kind::Dpp16: {
      const Dpp16& d = ext.dpp16;
      if (below(target_, GfxLevel::Gfx8)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
      if (!dpp::valid(target_, d.ctrl)) [[unlikely]] return fail(EncodeStatus::FieldRange);
      if (d.fetch_inactive && below(target_, GfxLevel::Gfx11)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
      if (d.row_mask > 0xF || d.bank_mask > 0xF) [[unlikely]] return fail(EncodeStatus::FieldRange);
      if (!operand(src0, Slot::VgprOnly, 1, nullptr, &r)) [[unlikely]] return false;
      *src0_field = kOperandDpp16;
      *ext_word = uint32_t{d.row_mask} << 28 | uint32_t{d.bank_mask} << 24 | uint32_t{d.src1_abs} << 23 | uint32_t{d.src1_neg} << 22 |
                  uint32_t{d.src0_abs} << 21 | uint32_t{d.src0_neg} << 20 | uint32_t{d.bound_ctrl} << 19 | uint32_t{d.fetch_inactive} << 18 |
                  uint32_t{d.ctrl} << 8 | r;
      return true;
    }
    case VopExtension::Kind::Dpp8: {
      const Dpp8& d = ext.dpp8;
      if (below(target_, GfxLevel::Gfx10)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
      if (d.fetch_inactive && below(target_, GfxLevel::Gfx11)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
      uint32_t lanes = 0;
      for (uint32_t i = 0; i < 8; ++i) {
        if (d.lanes[i] > 7) [[unlikely]] return fail(EncodeStatus::FieldRange);
        lanes |= uint32_t{d.lanes[i]} << (3 * i);
      }
      if (!operand(src0, Slot::VgprOnly, 1, nullptr, &r)) [[unlikely]] return false;
      *src0_field = d.fetch_inactive ? kOperandDpp8Fi : kOperandDpp8;
      *ext_word = lanes << 8 | r;
      return true;
    }
    case VopExtension::Kind::Sdwa: {
      const Sdwa& s = ext.sdwa;
      if (below(target_, GfxLevel::Gfx8) || at_least(target_, GfxLevel::Gfx11)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
      if (s.dst_sel > 6 || s.src0_sel > 6 || s.src1_sel > 6 || s.dst_unused > 2 || s.omod > 3) [[unlikely]] return fail(EncodeStatus::FieldRange);
      uint32_t src0_sgpr = 0;
      if (src0.kind == OperandKind::Vgpr) {
        if (!operand(src0, Slot::VgprOnly, 1, nullptr, &r)) [[unlikely]] return false;
      } else {
        // An SGPR source in SDWA: GFX9 and later (LLVM); GFX8 SDWA reads VGPRs only.
        if (below(target_, GfxLevel::Gfx9)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
        if (!operand(src0, Slot::ScalarSrc, kNoMsb, nullptr, &r)) [[unlikely]] return false;
        src0_sgpr = 1;
      }
      uint32_t dst_bits = 0;
      if (vopc) {
        // VOPC: [15:8] hold the scalar destination (bit 15: write it instead of VCC); the destination selects, clamp and omod do not exist.
        if (s.dst_sel != 6 || s.dst_unused != 0 || s.clamp || s.omod != 0) [[unlikely]] return fail(EncodeStatus::FieldRange);
        if (s.vopc_sdst.kind != OperandKind::None) {
          uint16_t sd = 0;
          if (!operand(s.vopc_sdst, Slot::ScalarDst, kNoMsb, nullptr, &sd)) [[unlikely]] return false;
          dst_bits = (0x80u | sd) << 8;
        }
      } else {
        dst_bits = uint32_t{s.omod} << 14 | uint32_t{s.clamp} << 13 | uint32_t{s.dst_unused} << 11 | uint32_t{s.dst_sel} << 8;
      }
      *src0_field = kOperandSdwa;
      *ext_word = uint32_t{s.src1_abs} << 29 | uint32_t{s.src1_neg} << 28 | uint32_t{s.src1_sext} << 27 | uint32_t{s.src1_sel} << 24 |
                  src0_sgpr << 23 | uint32_t{s.src0_abs} << 21 | uint32_t{s.src0_neg} << 20 | uint32_t{s.src0_sext} << 19 |
                  uint32_t{s.src0_sel} << 16 | dst_bits | r;
      return true;
    }
  }
  return fail(EncodeStatus::BadOperand);
}

void AmdIsaAssembler::vop1(Vop1 op, const Operand& vdst, const Operand& src0, const VopExtension& ext) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Vop1, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (!dpalu_allows(target_, Format::Vop1, static_cast<uint16_t>(op), ext)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  Literal lit;
  uint16_t d = 0, s0 = 0;
  uint32_t ext_word = 0;
  // v_readfirstlane_b32 writes an SGPR through the vdst field.
  const Slot dst_slot = vdst.kind == OperandKind::Vgpr ? Slot::VgprOnly : Slot::ScalarDst;
  if (!operand(vdst, dst_slot, 0, nullptr, &d)) [[unlikely]] return;
  if (ext.kind == VopExtension::Kind::None) {
    if (!operand(src0, Slot::VectorSrc, 1, &lit, &s0)) [[unlikely]] return;
  } else if (!extension(ext, src0, false, &s0, &ext_word)) [[unlikely]] {
    return;
  }
  uint32_t w[2] = {kVop1 | uint32_t{d} << 17 | uint32_t{opc} << 9 | s0, ext_word};
  (void)put(ArrayView<const uint32_t>(w, ext.kind == VopExtension::Kind::None ? 1 : 2), lit);
}

namespace {
// The width of a VOP2 instruction's constant K in dwords: 0 for none.
uint32_t k_dwords(Vop2 op) {
  if (op == Vop2::v_fmamk_f64 || op == Vop2::v_fmaak_f64) return 2;
  const bool k32 = op == Vop2::v_madmk_f32 || op == Vop2::v_madak_f32 || op == Vop2::v_madmk_f16 || op == Vop2::v_madak_f16 ||
                   op == Vop2::v_fmamk_f32 || op == Vop2::v_fmaak_f32 || op == Vop2::v_fmamk_f16 || op == Vop2::v_fmaak_f16;
  return k32 ? 1u : 0u;
}
}  // namespace

void AmdIsaAssembler::vop2(Vop2 op, const Operand& vdst, const Operand& src0, const Operand& vsrc1, const VopExtension& ext) {
  if (!ok()) return;
  if (k_dwords(op) != 0) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }   // needs its K: vop2_k
  const uint16_t opc = column_opcode(Format::Vop2, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0x3F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (vsrc1.kind == OperandKind::LdsDirect) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  Literal lit;
  uint16_t d = 0, s0 = 0, s1 = 0;
  uint32_t ext_word = 0;
  if (!operand(vdst, Slot::VgprOnly, 0, nullptr, &d)) [[unlikely]] return;
  if (ext.kind == VopExtension::Kind::Sdwa && vsrc1.kind != OperandKind::Vgpr) {
    // SDWA src1 from an SGPR (GFX9+): the vsrc1 field holds its number and the SDWA dword bit 31 says so.
    if (below(target_, GfxLevel::Gfx9)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (!operand(vsrc1, Slot::ScalarSrc, kNoMsb, nullptr, &s1)) [[unlikely]] return;
    if (!extension(ext, src0, false, &s0, &ext_word)) [[unlikely]] return;
    ext_word |= 1u << 31;
  } else {
    if (!operand(vsrc1, Slot::VgprOnly, 2, nullptr, &s1)) [[unlikely]] return;
    if (ext.kind == VopExtension::Kind::None) {
      if (!operand(src0, Slot::VectorSrc, 1, &lit, &s0)) [[unlikely]] return;
    } else if (!extension(ext, src0, false, &s0, &ext_word)) [[unlikely]] {
      return;
    }
  }
  uint32_t w[2] = {uint32_t{opc} << 25 | uint32_t{d} << 17 | uint32_t{s1} << 9 | s0, ext_word};
  (void)put(ArrayView<const uint32_t>(w, ext.kind == VopExtension::Kind::None ? 1 : 2), lit);
}

void AmdIsaAssembler::vop2_k(Vop2 op, const Operand& vdst, const Operand& src0, const Operand& vsrc1, uint64_t k) {
  if (!ok()) return;
  const uint32_t dwords = k_dwords(op);
  if (dwords == 0) [[unlikely]] { fail(EncodeStatus::LiteralNotAllowed); return; }
  const uint16_t opc = column_opcode(Format::Vop2, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (dwords == 1 && (k >> 32) != 0) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  Literal lit;
  lit.dwords = static_cast<uint8_t>(dwords);
  lit.lo = static_cast<uint32_t>(k);
  lit.hi = static_cast<uint32_t>(k >> 32);
  uint16_t d = 0, s0 = 0, s1 = 0;
  if (!operand(vdst, Slot::VgprOnly, 0, nullptr, &d) || !operand(vsrc1, Slot::VgprOnly, 2, nullptr, &s1)) [[unlikely]] return;
  // src0 may itself be a literal only if it equals K (the one literal dword serves both).
  if (!operand(src0, Slot::VectorSrc, 1, &lit, &s0)) [[unlikely]] return;
  const uint32_t w[1] = {uint32_t{opc} << 25 | uint32_t{d} << 17 | uint32_t{s1} << 9 | s0};
  (void)put(ArrayView<const uint32_t>(w, 1), lit);
}

void AmdIsaAssembler::vopc(Vopc op, const Operand& src0, const Operand& vsrc1, const VopExtension& ext) {
  if (!ok()) return;
  const uint16_t opc = column_opcode(Format::Vopc, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (opc > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  Literal lit;
  uint16_t s0 = 0, s1 = 0;
  uint32_t ext_word = 0;
  if (ext.kind == VopExtension::Kind::Sdwa && vsrc1.kind != OperandKind::Vgpr) {
    if (below(target_, GfxLevel::Gfx9)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
    if (!operand(vsrc1, Slot::ScalarSrc, kNoMsb, nullptr, &s1)) [[unlikely]] return;
    if (!extension(ext, src0, true, &s0, &ext_word)) [[unlikely]] return;
    ext_word |= 1u << 31;
  } else {
    if (!operand(vsrc1, Slot::VgprOnly, 2, nullptr, &s1)) [[unlikely]] return;
    if (ext.kind == VopExtension::Kind::None) {
      if (!operand(src0, Slot::VectorSrc, 1, &lit, &s0)) [[unlikely]] return;
    } else if (!extension(ext, src0, true, &s0, &ext_word)) [[unlikely]] {
      return;
    }
  }
  uint32_t w[2] = {kVopc | uint32_t{opc} << 17 | uint32_t{s1} << 9 | s0, ext_word};
  (void)put(ArrayView<const uint32_t>(w, ext.kind == VopExtension::Kind::None ? 1 : 2), lit);
}

void AmdIsaAssembler::vop3(Vop3Opcode op, const Operand& dst, const Operand& src0, const Operand& src1, const Operand& src2, const Vop3Mods& mods,
                           const Operand& sdst, const VopExtension& ext) {
  if (!ok()) return;
  const uint16_t opc = vop3_promoted_opcode(target_, op);
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const Vop3Family family = vop3_family(target_.level);
  if (opc > (family == Vop3Family::Gfx6 ? 0x1FFu : 0x3FFu)) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (mods.abs > 7 || mods.neg > 7 || mods.opsel > 15 || mods.omod > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (mods.opsel != 0 && below(target_, GfxLevel::Gfx9)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (src1.kind == OperandKind::LdsDirect || src2.kind == OperandKind::LdsDirect) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  const bool vop3b = sdst.kind != OperandKind::None;
  if (vop3b && (mods.abs != 0 || mods.opsel != 0)) [[unlikely]] { fail(EncodeStatus::BadOperand); return; }
  if (vop3b && family == Vop3Family::Gfx6 && mods.clamp) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  const bool has_ext = ext.kind != VopExtension::Kind::None;
  if (has_ext && (below(target_, GfxLevel::Gfx11) || ext.kind == VopExtension::Kind::Sdwa)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (!dpalu_allows(target_, op.format, op.index, ext)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (ext.kind == VopExtension::Kind::Dpp16 && (ext.dpp16.src0_abs || ext.dpp16.src0_neg || ext.dpp16.src1_abs || ext.dpp16.src1_neg)) [[unlikely]] {
    fail(EncodeStatus::BadOperand);   // VOP3 DPP carries the modifiers in the VOP3 words
    return;
  }
  // Literals: none before GFX10, one 32-bit literal from GFX10 on (5.1); never with DPP.
  Literal lit;
  Literal* lit_ptr = (at_least(target_, GfxLevel::Gfx10) && !has_ext) ? &lit : nullptr;
  uint16_t d = 0, sd = 0, s[3] = {0, 0, 0};
  if (dst.kind == OperandKind::Vgpr) {
    if (!operand(dst, Slot::VgprOnly, 0, nullptr, &d)) [[unlikely]] return;
  } else if (!operand(dst, Slot::ScalarDst, kNoMsb, nullptr, &d)) [[unlikely]] {
    return;
  }
  if (vop3b && !operand(sdst, Slot::ScalarDst, kNoMsb, nullptr, &sd)) [[unlikely]] return;
  const Operand* sources[3] = {&src0, &src1, &src2};
  // Unused sources: 0 on every level, as LLVM writes them (the document gives inline 0 (128) for GFX10+; the field is not read either way,
  // see the status file's open gaps).
  constexpr uint16_t unused = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    if (sources[i]->kind == OperandKind::None) {
      s[i] = unused;
      continue;
    }
    if (i == 0 && has_ext) continue;
    if (!operand(*sources[i], Slot::VectorSrc, 1 + i, lit_ptr, &s[i])) [[unlikely]] return;
    if (lit.dwords == 2) [[unlikely]] { fail(EncodeStatus::LiteralNotAllowed); return; }   // VOP3-like formats take 32-bit literals only
  }
  uint32_t ext_word = 0;
  if (has_ext && !extension(ext, src0, false, &s[0], &ext_word)) [[unlikely]] return;
  uint32_t w0 = 0;
  if (family == Vop3Family::Gfx6) {
    w0 = kVop3Gfx6 | uint32_t{opc} << 17 | uint32_t{mods.clamp} << 11;
  } else {
    w0 = (family == Vop3Family::Gfx10 ? kVop3Gfx10 : kVop3Gfx6) | uint32_t{opc} << 16 | uint32_t{mods.clamp} << 15;
  }
  w0 |= vop3b ? uint32_t{sd} << 8 : (uint32_t{mods.opsel} << 11 | uint32_t{mods.abs} << 8);
  w0 |= d;
  const uint32_t w1 = uint32_t{mods.neg} << 29 | uint32_t{mods.omod} << 27 | uint32_t{s[2]} << 18 | uint32_t{s[1]} << 9 | s[0];
  const uint32_t w[3] = {w0, w1, ext_word};
  (void)put(ArrayView<const uint32_t>(w, has_ext ? 3 : 2), lit);
}

void AmdIsaAssembler::vop3p(Vop3p op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const Vop3pMods& mods,
                            const VopExtension& ext) {
  if (!ok()) return;
  if (below(target_, GfxLevel::Gfx9)) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  const uint16_t opc = column_opcode(Format::Vop3p, static_cast<uint32_t>(op));
  if (opc == kNo) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  (void)vop3p_words(opc, vdst, src0, src1, src2, mods, ext);
}

bool AmdIsaAssembler::vop3p_words(uint16_t opc, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
                                  const Vop3pMods& mods, const VopExtension& ext) {
  const bool gfx9 = target_.level == GfxLevel::Gfx9;
  if (opc > (gfx9 ? 0x7Fu : 0xFFu)) [[unlikely]] return fail(EncodeStatus::FieldRange);
  if (mods.neg_lo > 7 || mods.neg_hi > 7 || mods.opsel > 7 || mods.opsel_hi > 7) [[unlikely]] return fail(EncodeStatus::FieldRange);
  const bool has_ext = ext.kind != VopExtension::Kind::None;
  if (has_ext && (below(target_, GfxLevel::Gfx11) || ext.kind == VopExtension::Kind::Sdwa)) [[unlikely]] return fail(EncodeStatus::NotOnTarget);
  if (ext.kind == VopExtension::Kind::Dpp16 && (ext.dpp16.src0_abs || ext.dpp16.src0_neg || ext.dpp16.src1_abs || ext.dpp16.src1_neg)) [[unlikely]] {
    return fail(EncodeStatus::BadOperand);
  }
  if (src0.kind == OperandKind::LdsDirect || src1.kind == OperandKind::LdsDirect || src2.kind == OperandKind::LdsDirect) [[unlikely]] {
    return fail(EncodeStatus::BadOperand);
  }
  Literal lit;
  Literal* lit_ptr = (at_least(target_, GfxLevel::Gfx10) && !has_ext) ? &lit : nullptr;
  uint16_t d = 0, s[3] = {0, 0, 0};
  if (!operand(vdst, Slot::VgprOnly, 0, nullptr, &d)) [[unlikely]] return false;
  const Operand* sources[3] = {&src0, &src1, &src2};
  constexpr uint16_t unused = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    if (sources[i]->kind == OperandKind::None) {
      s[i] = unused;
      continue;
    }
    if (i == 0 && has_ext) continue;
    if (!operand(*sources[i], Slot::VectorSrc, 1 + i, lit_ptr, &s[i])) [[unlikely]] return false;
    if (lit.dwords == 2) [[unlikely]] return fail(EncodeStatus::LiteralNotAllowed);
  }
  uint32_t ext_word = 0;
  if (has_ext && !extension(ext, src0, false, &s[0], &ext_word)) [[unlikely]] return false;
  const uint32_t prefix = gfx9 ? kVop3pGfx9 : kVop3pGfx10;
  const uint32_t w0 = prefix | uint32_t{opc} << 16 | uint32_t{mods.clamp} << 15 | uint32_t{(mods.opsel_hi >> 2) & 1u} << 14 |
                      uint32_t{mods.opsel} << 11 | uint32_t{mods.neg_hi} << 8 | d;
  const uint32_t w1 = uint32_t{mods.neg_lo} << 29 | uint32_t{mods.opsel_hi & 3u} << 27 | uint32_t{s[2]} << 18 | uint32_t{s[1]} << 9 | s[0];
  const uint32_t w[3] = {w0, w1, ext_word};
  return put(ArrayView<const uint32_t>(w, has_ext ? 3 : 2), lit);
}

void AmdIsaAssembler::vopd(VopdX opx, const VopdHalf& x, VopdY opy, const VopdHalf& y, const Operand& k) {
  if (!ok()) return;
  const VopdViolation v = vopd_check(target_, opx, x, opy, y, k);
  if (v != VopdViolation::None) [[unlikely]] {
    vopd_violation_ = v;
    fail(v == VopdViolation::NotOnTarget ? EncodeStatus::NotOnTarget : EncodeStatus::VopdPairing);
    return;
  }
  const uint16_t opcode_x = column_opcode(Format::VopdX, static_cast<uint32_t>(opx));
  const uint16_t opcode_y = column_opcode(Format::VopdY, static_cast<uint32_t>(opy));
  if (opcode_x > 0xF || opcode_y > 0x1F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  Literal lit;
  uint16_t dx = 0, dy = 0, s0x = 0, s0y = 0, s1x = 0, s1y = 0, kc = 0;
  if (!operand(x.dst, Slot::VgprOnly, 0, nullptr, &dx) || !operand(y.dst, Slot::VgprOnly, 0, nullptr, &dy) ||
      !operand(x.src0, Slot::VectorSrc, 1, &lit, &s0x) || !operand(y.src0, Slot::VectorSrc, 1, &lit, &s0y)) [[unlikely]]
    return;
  if (x.vsrc1.kind != OperandKind::None && !operand(x.vsrc1, Slot::VgprOnly, 2, nullptr, &s1x)) [[unlikely]] return;
  if (y.vsrc1.kind != OperandKind::None && !operand(y.vsrc1, Slot::VgprOnly, 2, nullptr, &s1y)) [[unlikely]] return;
  if (k.kind == OperandKind::Literal && !operand(k, Slot::VectorSrc, kNoMsb, &lit, &kc)) [[unlikely]] return;
  const uint32_t w[2] = {0x32u << 26 | uint32_t{opcode_x} << 22 | uint32_t{opcode_y} << 17 | uint32_t{s1x} << 9 | s0x,
                         uint32_t{dx} << 24 | uint32_t(dy >> 1) << 17 | uint32_t{s1y} << 9 | s0y};
  (void)put(ArrayView<const uint32_t>(w, 2), lit);
}

void AmdIsaAssembler::vopd3(Vopd3X opx, const VopdHalf& x, Vopd3Y opy, const VopdHalf& y, uint8_t neg) {
  if (!ok()) return;
  const uint16_t opcode_x = column_opcode(Format::Vopd3X, static_cast<uint32_t>(opx));
  const uint16_t opcode_y = column_opcode(Format::Vopd3Y, static_cast<uint32_t>(opy));
  if (opcode_x == kNo || opcode_y == kNo) [[unlikely]] {
    vopd_violation_ = VopdViolation::NotOnTarget;
    fail(EncodeStatus::NotOnTarget);
    return;
  }
  if (opcode_x > 0x3F || opcode_y > 0x3F || neg > 0x3F) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (x.dst.kind != OperandKind::Vgpr || y.dst.kind != OperandKind::Vgpr) [[unlikely]] {
    vopd_violation_ = VopdViolation::NotVgpr;
    fail(EncodeStatus::VopdPairing);
    return;
  }
  // 5.9.4: the destinations need no parity but must not overlap (the f64 X operations write two registers).
  const bool x64 = opx == Vopd3X::v_dual_add_f64 || opx == Vopd3X::v_dual_fma_f64 || opx == Vopd3X::v_dual_mul_f64 ||
                   opx == Vopd3X::v_dual_max_num_f64 || opx == Vopd3X::v_dual_min_num_f64;
  const uint32_t xs = x.dst.index, xe = xs + (x64 ? 2u : 1u), ys = y.dst.index;
  if (ys >= xs && ys < xe) [[unlikely]] {
    vopd_violation_ = VopdViolation::DstOverlap;
    fail(EncodeStatus::VopdPairing);
    return;
  }
  uint16_t dx = 0, dy = 0, s0x = 0, s0y = 0, s1x = 0, s1y = 0, s2x = 0, s2y = 0;
  if (!operand(x.dst, Slot::VgprOnly, 0, nullptr, &dx) || !operand(y.dst, Slot::VgprOnly, 0, nullptr, &dy) ||
      !operand(x.src0, Slot::VectorSrc, 1, nullptr, &s0x) || !operand(y.src0, Slot::VectorSrc, 1, nullptr, &s0y)) [[unlikely]]
    return;
  const auto vsrc = [&](const Operand& op, uint32_t msb_slot, uint16_t* code) {
    return op.kind == OperandKind::None || operand(op, Slot::VgprOnly, msb_slot, nullptr, code);
  };
  if (!vsrc(x.vsrc1, 2, &s1x) || !vsrc(x.vsrc2, 3, &s2x) || !vsrc(y.vsrc1, 2, &s1y)) [[unlikely]] return;
  if (opy == Vopd3Y::v_dual_bitop2_b32) {
    // The Y half's vsrc2 field holds the bitop3 truth table: pass it as inline_int(0..255).
    if (y.vsrc2.kind != OperandKind::InlineInt || y.vsrc2.value > 0xFF) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
    s2y = static_cast<uint16_t>(y.vsrc2.value);
  } else if (!vsrc(y.vsrc2, 3, &s2y)) [[unlikely]] {
    return;
  }
  const uint32_t w[3] = {0xCFu << 24 | uint32_t{opcode_x} << 18 | uint32_t{opcode_y} << 12 | s0x,
                         uint32_t{s2x} << 24 | uint32_t{s1x} << 16 | uint32_t{neg} << 9 | s0y,
                         uint32_t{dy} << 24 | uint32_t{s2y} << 16 | uint32_t{s1y} << 8 | dx};
  (void)put(ArrayView<const uint32_t>(w, 3), Literal{});
}

void AmdIsaAssembler::set_vgpr_msb(uint32_t dst, uint32_t src0, uint32_t src1, uint32_t src2) {
  if (!ok()) return;
  if (target_.level != GfxLevel::Gfx12_5) [[unlikely]] { fail(EncodeStatus::NotOnTarget); return; }
  if (dst > 3 || src0 > 3 || src1 > 3 || src2 > 3) [[unlikely]] { fail(EncodeStatus::FieldRange); return; }
  if (mode_setreg_end_ == size()) {
    sopp(Sopp::s_nop, 0);   // gfx1250 drops an s_set_vgpr_msb directly after an s_setreg of MODE
    if (!ok()) [[unlikely]] return;
  }
  // 5.9.5: bits [7:0] the new value (src0 [1:0], src1 [3:2], src2 [5:4], dst [7:6]), bits [15:8] the value in force before.
  const uint32_t before = uint32_t{msb_[1]} | uint32_t{msb_[2]} << 2 | uint32_t{msb_[3]} << 4 | uint32_t{msb_[0]} << 6;
  const uint32_t after = src0 | src1 << 2 | src2 << 4 | dst << 6;
  sopp(Sopp::s_set_vgpr_msb, static_cast<uint16_t>(before << 8 | after));
  if (!ok()) [[unlikely]] return;
  msb_[0] = static_cast<uint8_t>(dst);
  msb_[1] = static_cast<uint8_t>(src0);
  msb_[2] = static_cast<uint8_t>(src1);
  msb_[3] = static_cast<uint8_t>(src2);
  msb_known_ = true;
}

}  // namespace hardware::amd_isa
