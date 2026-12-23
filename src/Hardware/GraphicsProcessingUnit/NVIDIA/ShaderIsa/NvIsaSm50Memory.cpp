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

// The SM 5.x / 6.x memory, constant, attribute, interpolation and system-value instructions (NAK tables Ld, Ldc, St, Atom, AL2P, ALd, ASt,
// Ipa, CCtl, MemBar, Isberd, PixLd, S2R, CS2R and Out of docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md). Where the NAK table is cut or
// flattened (the atomic data types, the compare-and-swap form, IPA's indexed and saturating forms) the GM107 codegen table of the same file
// gives the value, and each such value is checked against both tables at compile time.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Writer.hpp"

namespace hardware::nv_isa {

using namespace sm50_writer;

namespace {

constexpr const char* kMemType = "set_mem_type (SM50Encoder)";
static_assert(sm50_value(kMemType, "always", "mem_type", "U8") == uint32_t(Sm70MemType::U8) &&
              sm50_value(kMemType, "always", "mem_type", "I8") == uint32_t(Sm70MemType::I8) &&
              sm50_value(kMemType, "always", "mem_type", "U16") == uint32_t(Sm70MemType::U16) &&
              sm50_value(kMemType, "always", "mem_type", "I16") == uint32_t(Sm70MemType::I16) &&
              sm50_value(kMemType, "always", "mem_type", "B32") == uint32_t(Sm70MemType::B32) &&
              sm50_value(kMemType, "always", "mem_type", "B64") == uint32_t(Sm70MemType::B64) &&
              sm50_value(kMemType, "always", "mem_type", "B128") == uint32_t(Sm70MemType::B128));
constexpr const char* kAtomOp = "set_atom_op (SM50Encoder)";
static_assert(sm50_value(kAtomOp, "always", "atom_op", "Add") == uint32_t(Sm70AtomOp::Add) &&
              sm50_value(kAtomOp, "always", "atom_op", "Min") == uint32_t(Sm70AtomOp::Min) &&
              sm50_value(kAtomOp, "always", "atom_op", "Max") == uint32_t(Sm70AtomOp::Max) &&
              sm50_value(kAtomOp, "always", "atom_op", "Inc") == uint32_t(Sm70AtomOp::Inc) &&
              sm50_value(kAtomOp, "always", "atom_op", "Dec") == uint32_t(Sm70AtomOp::Dec) &&
              sm50_value(kAtomOp, "always", "atom_op", "And") == uint32_t(Sm70AtomOp::And) &&
              sm50_value(kAtomOp, "always", "atom_op", "Or") == uint32_t(Sm70AtomOp::Or) &&
              sm50_value(kAtomOp, "always", "atom_op", "Xor") == uint32_t(Sm70AtomOp::Xor) &&
              sm50_value(kAtomOp, "always", "atom_op", "Exch") == uint32_t(Sm70AtomOp::Exch));

// set_mem_access: the address type at 45 and the memory type at 50:48.
constexpr BitRange kAccessAddr64 = sm50_field("set_mem_access (SM50Encoder)", "always", "access.space.addr_type()");
constexpr BitRange kAccessType = sm50_field("set_mem_access (SM50Encoder)", "always", "set_mem_type");

// The registers a value of the memory type takes.
constexpr uint32_t type_registers(Sm70MemType type) { return type == Sm70MemType::B128 ? 4 : type == Sm70MemType::B64 ? 2 : 1; }
constexpr uint32_t type_bytes(Sm70MemType type) {
  constexpr uint8_t kBytes[] = {1, 1, 2, 2, 4, 8, 16};
  return kBytes[static_cast<uint32_t>(type)];
}
bool type_ok(Sm70MemType type) { return static_cast<uint32_t>(type) <= static_cast<uint32_t>(Sm70MemType::B128); }
constexpr bool same(BitRange a, BitRange b) { return a.lo == b.lo && a.width == b.width; }
bool is_reg(const Sm70Src& s) { return Writer::is_reg(s) && Writer::no_modifiers(s); }

// Writes an address register (a pair for a 64-bit address) and the address-type bit when there is one (width 0: 32-bit only).
void address(Writer& w, BitRange addr_type, const Sm50Address& a) {
  if (!is_reg(a.addr)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  if (a.addr_64 && addr_type.width == 0) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.gpr_vec(kSrc0, a.addr, a.addr_64 ? 2 : 1);
  if (addr_type.width != 0) w.flag(addr_type, a.addr_64);
}

// --- atomics: the data types (codegen ATOM / ATOMS / RED; the NAK table writes "data_type" without its values) ---

constexpr uint32_t kNoType = 0xff;
uint32_t global_atom_type(Sm70AtomType type) {
  switch (type) {
    case Sm70AtomType::U32: return codegen_number("ATOM", "otherwise; dType is TYPE_U32", "-");
    case Sm70AtomType::I32: return codegen_number("ATOM", "otherwise; dType is TYPE_S32", "-");
    case Sm70AtomType::U64: return codegen_number("ATOM", "otherwise; dType is TYPE_U64", "-");
    case Sm70AtomType::F32: return codegen_number("ATOM", "otherwise; dType is TYPE_F32", "-");
    case Sm70AtomType::I64: return codegen_number("ATOM", "otherwise; dType is TYPE_S64", "-");
    case Sm70AtomType::F64:
    case Sm70AtomType::F16x2: break;
  }
  return kNoType;
}
static_assert(codegen_number("RED", "dType is TYPE_U32", "-") == 0 && codegen_number("RED", "dType is TYPE_S32", "-") == 1 &&
              codegen_number("RED", "dType is TYPE_U64", "-") == 2 && codegen_number("RED", "dType is TYPE_F32", "-") == 3 &&
              codegen_number("RED", "dType is TYPE_S64", "-") == 5 && codegen_number("ATOM", "otherwise; dType is TYPE_S64", "-") == 5);
uint32_t shared_atom_type(Sm70AtomType type) {
  switch (type) {
    case Sm70AtomType::U32: return codegen_number("ATOMS", "otherwise; dType is TYPE_U32", "-");
    case Sm70AtomType::I32: return codegen_number("ATOMS", "otherwise; dType is TYPE_S32", "-");
    case Sm70AtomType::U64: return codegen_number("ATOMS", "otherwise; dType is TYPE_U64", "-");
    case Sm70AtomType::I64: return codegen_number("ATOMS", "otherwise; dType is TYPE_S64", "-");
    case Sm70AtomType::F32:
    case Sm70AtomType::F64:
    case Sm70AtomType::F16x2: break;
  }
  return kNoType;
}
bool is_64(Sm70AtomType type) { return type == Sm70AtomType::U64 || type == Sm70AtomType::I64 || type == Sm70AtomType::F64; }

}  // namespace

Sm50Status Sm50Encoder::encode(const Sm50Ld& op, InstructionBits* out) const {
  constexpr BitRange kCache = sm50_field("Ld", "always", "set_ld_cache_op");
  constexpr BitRange kOffset = sm50_field("Ld", "always", "offset");
  static_assert(sm50_field("Ld", "always", "dst").lo == kDst && sm50_field("Ld", "always", "addr").lo == kSrc0 && kOffset.width == 24);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type), Sm70Status::OutOfRange)) return w.finish(out);
  const bool global = op.space == Sm70MemSpace::Global;
  // Local and shared accesses have 32-bit addresses and the default cache operation (see the Open gaps on the LDL cache field).
  if (!global && op.cache != Sm50LdCache::CacheAll) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global: w.opcode(opcode_after("Ld", "always", "MemSpace::Global(_) =>")); break;
    case Sm70MemSpace::Local: w.opcode(opcode_after("Ld", "always", "MemSpace::Local =>")); break;
    case Sm70MemSpace::Shared: w.opcode(opcode_after("Ld", "always", "MemSpace::Shared =>")); break;
    default: w.fail(Sm70Status::OutOfRange); break;
  }
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  address(w, global ? kAccessAddr64 : BitRange{}, op.address);
  if (!global) w.flag(kAccessAddr64, false);
  w.signed_field(kOffset, op.address.offset);
  w.field(kAccessType, static_cast<uint32_t>(op.type));
  w.field(kCache, static_cast<uint32_t>(op.cache));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50St& op, InstructionBits* out) const {
  constexpr BitRange kCache = sm50_field("St", "always", "set_st_cache_op");
  constexpr BitRange kOffset = sm50_field("St", "always", "offset");
  static_assert(sm50_field("St", "always", "data").lo == kDst && sm50_field("St", "always", "addr").lo == kSrc0 && kOffset.width == 24);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type), Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  const bool global = op.space == Sm70MemSpace::Global;
  if (!global && op.cache != Sm50StCache::WriteBack) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global: w.opcode(opcode_after("St", "always", "MemSpace::Global(_) =>")); break;
    case Sm70MemSpace::Local: w.opcode(opcode_after("St", "always", "MemSpace::Local =>")); break;
    case Sm70MemSpace::Shared: w.opcode(opcode_after("St", "always", "MemSpace::Shared =>")); break;
    default: w.fail(Sm70Status::OutOfRange); break;
  }
  w.gpr_vec(kDst, op.data, type_registers(op.type));
  address(w, global ? kAccessAddr64 : BitRange{}, op.address);
  if (!global) w.flag(kAccessAddr64, false);
  w.signed_field(kOffset, op.address.offset);
  w.field(kAccessType, static_cast<uint32_t>(op.type));
  w.field(kCache, static_cast<uint32_t>(op.cache));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Atom& op, InstructionBits* out) const {
  // Global.
  constexpr const char* kRed = "mem_space is Global(addr_type); if dst.is_none()";
  constexpr const char* kCas = "mem_space is Global(addr_type); else if let CmpExch(cmp_src) = atom_op";
  constexpr const char* kCasRest = "mem_space is Global(addr_type)";
  constexpr uint32_t kRedOpcode = sm50_opcode("Atom", kRed);
  constexpr uint32_t kCasOpcode = sm50_opcode("Atom", kCas);
  constexpr uint32_t kAtomOpcode = sm50_opcode("Atom", "otherwise");
  static_assert(kRedOpcode == codegen_opcode16("RED") && kCasOpcode == codegen_opcode16("ATOM", "if subOp == ATOM_CAS") &&
                kAtomOpcode == codegen_opcode16("ATOM", "otherwise"));
  constexpr BitRange kRedType = sm50_field("Atom", kRed, "data_type");
  constexpr BitRange kRedOp = sm50_field("Atom", kRed, "set_atom_op");
  static_assert(sm50_field("Atom", kRed, "data:").lo == kDst && same(kRedType, codegen_field("RED", "always", "22:20")) &&
                same(kRedOp, codegen_field("RED", "always", "25:23")));
  constexpr BitRange kCasData = sm50_field("Atom", kCasRest, "data_src");
  constexpr BitRange kCasType = sm50_field("Atom", kCasRest, "data_type");
  constexpr BitRange kCasLayout = sm50_field("Atom", kCasRest, "data_layout");
  constexpr BitRange kCasSubop = sm50_field_at("Atom", kCasRest, "55:52", "15");
  static_assert(literal("Atom", kCasRest, "55:52") == codegen_number("ATOM", "if subOp == ATOM_CAS", "-"));
  static_assert(codegen_number("ATOM", "if subOp == ATOM_CAS; dType is TYPE_U32", "-") == 0 &&
                codegen_number("ATOM", "if subOp == ATOM_CAS; dType is TYPE_U64", "-") == 1);
  // The codegen CAS writes its 0/1 type over 51:49: the layout bits 51:50 are 0 (the packed compare and new value).
  static_assert(codegen_field("ATOM", "always", "51:49").lo == kCasType.lo && kCasLayout.lo == kCasType.lo + 1);
  constexpr BitRange kAtomData = sm50_field("Atom", "otherwise", "data:");
  constexpr BitRange kAtomType = sm50_field("Atom", "otherwise", "data_type");
  constexpr BitRange kAtomOp = sm50_field("Atom", "otherwise", "set_atom_op");
  static_assert(same(kAtomType, codegen_field("ATOM", "always", "51:49")) && same(kAtomOp, codegen_field("ATOM", "always", "55:52")));
  constexpr BitRange kGlobalOffset = sm50_field("Atom", "always", "addr_offset");
  constexpr BitRange kGlobalAddr64 = sm50_field("Atom", "always", "addr_type");
  static_assert(sm50_field("Atom", "always", "addr:").lo == kSrc0 && kGlobalOffset.lo == 28 && kGlobalOffset.width == 20 &&
                same(kGlobalAddr64, codegen_field("ATOM", "always", "48")));
  // Shared.
  constexpr const char* kSCas = "is Shared; if let CmpExch(cmp_src) = atom_op";
  constexpr uint32_t kSharedCasOpcode = sm50_opcode("Atom", kSCas);
  constexpr uint32_t kSharedOpcode = sm50_opcode("Atom", "is Shared; otherwise");
  static_assert(kSharedCasOpcode == codegen_opcode16("ATOMS", "if subOp == ATOM_CAS") &&
                kSharedOpcode == codegen_opcode16("ATOMS", "otherwise"));
  constexpr BitRange kSCasSubop = sm50_field("Atom", kSCas, "subop");
  // The shared CAS sub-operation: 4, with the 64-bit type at bit 52 (codegen), i.e. 4 or 5 in 55:52.
  constexpr uint32_t kSCasBase = codegen_number("ATOMS", "if subOp == ATOM_CAS", "-");
  static_assert(codegen_field("ATOMS", "if subOp == ATOM_CAS", "52").lo == kSCasSubop.lo && (kSCasBase & 1) == 0);
  constexpr BitRange kSType = sm50_field("Atom", "is Shared; otherwise", "data_type");
  constexpr BitRange kSOp = sm50_field("Atom", "is Shared; otherwise", "set_atom_op");
  constexpr BitRange kSOffset = sm50_field("Atom", "is Shared", "addr_offset / 4");
  static_assert(sm50_field("Atom", "is Shared", "dst").lo == kDst && sm50_field("Atom", "is Shared", "addr:").lo == kSrc0 &&
                sm50_field("Atom", kSCas, "data:").lo == kSrcB && sm50_field("Atom", "is Shared; otherwise", "data:").lo == kSrcB &&
                kSOffset.lo == 30 && kSOffset.width == 22);
  static_assert(kCasData.lo == kSrcB && kAtomData.lo == kSrcB);

  Writer w(generation_, op.guard);
  const bool cas = op.op == Sm70AtomOp::CmpExch;
  const uint32_t value_regs = is_64(op.type) ? 2 : 1;
  if (!w.require(static_cast<uint32_t>(op.op) <= static_cast<uint32_t>(Sm70AtomOp::CmpExch), Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  // Float atomics: F32 add on global memory only; no F64 or F16x2 form (codegen has no such type value).
  if (op.type == Sm70AtomType::F32 && (op.space != Sm70MemSpace::Global || op.op != Sm70AtomOp::Add)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (op.type == Sm70AtomType::F64 || op.type == Sm70AtomType::F16x2) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (static_cast<uint32_t>(op.type) > static_cast<uint32_t>(Sm70AtomType::F16x2)) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  if (!w.good()) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global:
      if (cas) {
        if (!w.require(!op.dst.none)) break;   // a compare-and-swap has no reduction form
        w.opcode(kCasOpcode);
        w.dst_vec(kDst, op.dst, value_regs);
        w.gpr_vec(kCasData.lo, op.data, value_regs * 2);
        w.field(kCasType, is_64(op.type) ? 1 : 0);
        w.field(kCasLayout, 0);
        w.field(kCasSubop, literal("Atom", kCasRest, "55:52"));
      } else if (op.dst.none) {
        if (!w.require(op.op != Sm70AtomOp::Exch)) break;   // RED has no exchange (and 25:23 cannot hold 8)
        w.opcode(kRedOpcode);
        w.gpr_vec(kDst, op.data, value_regs);
        w.field(kRedType, global_atom_type(op.type));
        w.field(kRedOp, static_cast<uint32_t>(op.op));
      } else {
        w.opcode(kAtomOpcode);
        w.dst_vec(kDst, op.dst, value_regs);
        w.gpr_vec(kAtomData.lo, op.data, value_regs);
        w.field(kAtomType, global_atom_type(op.type));
        w.field(kAtomOp, static_cast<uint32_t>(op.op));
      }
      address(w, kGlobalAddr64, op.address);
      w.signed_field(kGlobalOffset, op.address.offset);
      break;
    case Sm70MemSpace::Shared:
      if (!w.require((op.address.offset & 3) == 0, Sm70Status::OutOfRange)) break;
      if (cas) {
        w.opcode(kSharedCasOpcode);
        w.gpr_vec(kSrcB, op.data, value_regs * 2);
        w.field(kSCasSubop, kSCasBase | (is_64(op.type) ? 1 : 0));
      } else {
        w.opcode(kSharedOpcode);
        w.gpr_vec(kSrcB, op.data, value_regs);
        w.field(kSType, shared_atom_type(op.type));
        w.field(kSOp, static_cast<uint32_t>(op.op));
      }
      w.dst_vec(kDst, op.dst, value_regs);
      address(w, BitRange{}, op.address);
      w.signed_field(kSOffset, op.address.offset / 4);
      break;
    default:
      w.fail(Sm70Status::BadOperand);   // no local atomics
      break;
  }
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Ldc& op, InstructionBits* out) const {
  constexpr BitRange kOffsetReg = sm50_field("Ldc", "always", "offset");
  constexpr BitRange kCbOff = sm50_field("Ldc", "always", "cb.offset");
  constexpr BitRange kCbIdx = sm50_field("Ldc", "always", "cb_idx");
  constexpr BitRange kMode = sm50_field("Ldc", "always", "mode");
  constexpr BitRange kType = sm50_field("Ldc", "always", "set_mem_type");
  static_assert(sm50_value("Ldc", "always", "mode", "IndexedLinear") == uint32_t(Sm70LdcMode::IndexedLinear) &&
                sm50_value("Ldc", "always", "mode", "IndexedSegmented") == uint32_t(Sm70LdcMode::IndexedSegmented) &&
                sm50_value("Ldc", "always", "mode", "IndexedSegmentedLinear") == uint32_t(Sm70LdcMode::IndexedSegmentedLinear));
  static_assert(kOffsetReg.lo == kSrc0 && kCbOff.lo == 20 && kCbOff.width == 16 && kCbIdx.lo == 36 && kType.lo == 48 &&
                same(kMode, codegen_field("LDC", "always", "45:44")) && codegen_opcode16("LDC") == sm50_opcode("Ldc", "always"));
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.mode) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(op.cb.kind == Sm70Src::Kind::CBuf && Writer::no_modifiers(op.cb) && is_reg(op.offset))) return w.finish(out);
  if (op.cb.cb_index >= (1u << kCbIdx.width) || op.cb.cb_offset % type_bytes(op.type) != 0) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  w.opcode(sm50_opcode("Ldc", "always"));
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  w.gpr(kOffsetReg.lo, op.offset);
  w.field(kCbOff, op.cb.cb_offset);
  w.field(kCbIdx, op.cb.cb_index);
  w.field(kMode, static_cast<uint32_t>(op.mode));
  w.field(kType, static_cast<uint32_t>(op.type));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Cctl& op, InstructionBits* out) const {
  constexpr const char* kG = "mem_space is Global(addr_type)";
  constexpr BitRange kGOffset = sm50_field("CCtl", kG, "addr_offset / 4");
  constexpr BitRange kGAddr64 = sm50_field("CCtl", kG, "addr_type");
  constexpr BitRange kSOffset = sm50_field("CCtl", "mem_space is Shared", "addr_offset / 4");
  constexpr BitRange kOp = sm50_field("CCtl", "always", "op");
  static_assert(sm50_value("CCtl", "always", "op", "Qry1") == uint32_t(Sm50CctlOp::Qry1) &&
                sm50_value("CCtl", "always", "op", "PF1_5") == uint32_t(Sm50CctlOp::Pf1_5) &&
                sm50_value("CCtl", "always", "op", "PF2") == uint32_t(Sm50CctlOp::Pf2) &&
                sm50_value("CCtl", "always", "op", "WB") == uint32_t(Sm50CctlOp::Wb) &&
                sm50_value("CCtl", "always", "op", "IVAll") == uint32_t(Sm50CctlOp::IvAll) &&
                sm50_value("CCtl", "always", "op", "RS") == uint32_t(Sm50CctlOp::Rs));
  static_assert(sm50_field("CCtl", "always", "addr").lo == kSrc0 && kGOffset.width == 30 && kSOffset.width == 22 && kGOffset.lo == kSOffset.lo);
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.op) <= 7 && (op.address.offset & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global:
      w.opcode(sm50_opcode("CCtl", kG));
      address(w, kGAddr64, op.address);
      w.signed_field(kGOffset, op.address.offset / 4);
      break;
    case Sm70MemSpace::Shared:
      w.opcode(sm50_opcode("CCtl", "mem_space is Shared"));
      address(w, BitRange{}, op.address);
      w.signed_field(kSOffset, op.address.offset / 4);
      break;
    default:
      w.fail(Sm70Status::BadOperand);
      break;
  }
  w.field(kOp, static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50MemBar& op, InstructionBits* out) const {
  static_assert(sm50_value("MemBar", "always", "scope", "CTA") == uint32_t(Sm70MemScope::Cta) &&
                sm50_value("MemBar", "always", "scope", "GPU") == uint32_t(Sm70MemScope::Gpu) &&
                sm50_value("MemBar", "always", "scope", "System") == uint32_t(Sm70MemScope::System));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.scope) <= 2, Sm70Status::OutOfRange);
  w.opcode(sm50_opcode("MemBar", "always"));
  w.field(sm50_field("MemBar", "always", "scope"), static_cast<uint32_t>(op.scope));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50AL2P& op, InstructionBits* out) const {
  constexpr BitRange kAddr = sm50_field("AL2P", "always", "addr");
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.offset))) return w.finish(out);
  w.require((op.addr & 3) == 0, Sm70Status::OutOfRange);
  w.opcode(sm50_opcode("AL2P", "always"));
  w.dst(kDst, op.dst);
  w.gpr(sm50_field("AL2P", "always", "offset").lo, op.offset);
  w.field(kAddr, op.addr);
  w.flag(sm50_field("AL2P", "always", "output"), op.output);
  w.field(sm50_field("AL2P", "always", "0"), literal("AL2P", "always", "48:47"));
  w.pred_dst(sm50_field("AL2P", "always", "unused"), kSm70True);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50ALd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.vertex) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm50_opcode("ALd", "always"));
  w.dst_vec(kDst, op.dst, op.comps);
  w.gpr(sm50_field("ALd", "always", "offset").lo, op.offset);
  w.gpr(sm50_field("ALd", "always", "vtx").lo, op.vertex);
  w.field(sm50_field("ALd", "always", "addr"), op.addr);
  w.flag(sm50_field("ALd", "always", "patch"), op.patch);
  w.flag(sm50_field("ALd", "always", "output"), op.output);
  w.field(sm50_field("ALd", "always", "comps - 1"), op.comps - 1u);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50ASt& op, InstructionBits* out) const {
  static_assert(literal("ASt", "always", "32") == 1);
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.data) && is_reg(op.vertex) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm50_opcode("ASt", "always"));
  w.gpr_vec(kDst, op.data, op.comps);
  w.gpr(sm50_field("ASt", "always", "offset").lo, op.offset);
  w.gpr(sm50_field("ASt", "always", "vtx").lo, op.vertex);
  w.field(sm50_field("ASt", "always", "addr"), op.addr);
  w.flag(sm50_field("ASt", "always", "patch"), op.patch);
  w.at(32, 1, literal("ASt", "always", "32"));
  w.field(sm50_field("ASt", "always", "comps - 1"), op.comps - 1u);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Ipa& op, InstructionBits* out) const {
  constexpr BitRange kIndex = sm50_field("Ipa", "always", "0: GPR");
  constexpr BitRange kInvW = sm50_field("Ipa", "always", "inv_w");
  constexpr BitRange kOffset = sm50_field("Ipa", "always", "offset");
  constexpr BitRange kAddr = sm50_field("Ipa", "always", "addr");
  constexpr BitRange kIndexed = codegen_field("IPA", "if (code[0] & 0x0000ff00) != 0x0000ff00", "38");
  constexpr BitRange kSat = codegen_field("IPA", "always", "51");
  constexpr BitRange kLoc = sm50_field("Ipa", "always", "loc");
  constexpr BitRange kFreq = sm50_field("Ipa", "always", "freq");
  static_assert(same(sm50_field_at("Ipa", "always", "38", "false"), kIndexed) && same(sm50_field_at("Ipa", "always", "51", "false"), kSat));
  static_assert(kIndex.lo == kSrc0 && same(codegen_field("IPA", "always", "55:54"), kFreq) && same(codegen_field("IPA", "always", "53:52"), kLoc));
  static_assert(sm50_value("Ipa", "always", "loc", "Centroid") == uint32_t(Sm70IpaLoc::Centroid) &&
                sm50_value("Ipa", "always", "loc", "Offset") == uint32_t(Sm70IpaLoc::Offset) &&
                sm50_value("Ipa", "always", "freq", "PassMulW") == uint32_t(Sm50IpaFreq::PassMulW) &&
                sm50_value("Ipa", "always", "freq", "Constant") == uint32_t(Sm50IpaFreq::Constant) &&
                sm50_value("Ipa", "always", "freq", "State") == uint32_t(Sm50IpaFreq::State));
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.index) && is_reg(op.inv_w) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(static_cast<uint32_t>(op.loc) <= 2 && static_cast<uint32_t>(op.freq) <= 3 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  // The 1/w source only for PassMulW, the offset only for the Offset location: elsewhere both slots hold RZ (codegen).
  const bool wants_w = op.freq == Sm50IpaFreq::PassMulW, wants_offset = op.loc == Sm70IpaLoc::Offset;
  if (wants_w != (op.inv_w.kind == Sm70Src::Kind::Gpr) || wants_offset != (op.offset.kind == Sm70Src::Kind::Gpr)) [[unlikely]] {
    w.fail(Sm70Status::BadOperand);
    return w.finish(out);
  }
  w.opcode(sm50_opcode("Ipa", "always"));
  w.dst(kDst, op.dst);
  w.gpr(kIndex.lo, op.index);
  w.gpr(kInvW.lo, op.inv_w);
  w.gpr(kOffset.lo, op.offset);
  w.field(kAddr, op.addr);
  w.flag(kIndexed, op.index.kind == Sm70Src::Kind::Gpr);
  w.pred_dst(sm50_field("Ipa", "always", "unused"), kSm70True);
  w.flag(kSat, op.saturate);
  w.field(kLoc, static_cast<uint32_t>(op.loc));
  w.field(kFreq, static_cast<uint32_t>(op.freq));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Isberd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.offset))) return w.finish(out);
  w.opcode(sm50_opcode("Isberd", "always"));
  w.dst(sm50_field("Isberd", "always", "dst").lo, op.dst);
  w.gpr(sm50_field("Isberd", "always", "offset").lo, op.offset);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50PixLd& op, InstructionBits* out) const {
  static_assert(sm50_value("PixLd", "always", "val", "CovMask") == uint32_t(Sm50PixVal::CovMask) &&
                sm50_value("PixLd", "always", "val", "Covered") == uint32_t(Sm50PixVal::Covered) &&
                sm50_value("PixLd", "always", "val", "Offset") == uint32_t(Sm50PixVal::Offset) &&
                sm50_value("PixLd", "always", "val", "CentroidOffset") == uint32_t(Sm50PixVal::CentroidOffset) &&
                sm50_value("PixLd", "always", "val", "MyIndex") == uint32_t(Sm50PixVal::MyIndex));
  Writer w(generation_, op.guard);
  const uint32_t val = static_cast<uint32_t>(op.val);
  w.require(val >= 1 && val <= 5, Sm70Status::OutOfRange);   // "other = not encodable"
  w.opcode(sm50_opcode("PixLd", "always"));
  w.dst(kDst, op.dst);
  w.gpr(sm50_field("PixLd", "always", "0: GPR").lo, Sm70Src::zero());
  w.field(sm50_field("PixLd", "always", "val"), val);
  w.pred_dst(sm50_field("PixLd", "always", "unused"), kSm70True);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50S2R& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.opcode(sm50_opcode("S2R", "always"));
  w.dst(sm50_field("S2R", "always", "dst").lo, op.dst);
  w.field(sm50_field("S2R", "always", "idx"), op.index);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50CS2R& op, InstructionBits* out) const {
  static_assert(codegen_opcode16("CS2R") == sm50_opcode("CS2R", "always") && codegen_opcode16("S2R") == sm50_opcode("S2R", "always"));
  Writer w(generation_, op.guard);
  w.opcode(sm50_opcode("CS2R", "always"));
  w.dst(sm50_field("CS2R", "always", "dst").lo, op.dst);
  w.field(sm50_field("CS2R", "always", "idx"), op.index);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Out& op, InstructionBits* out) const {
  static constexpr Forms kForms = forms("Out", "stream is GPR or RZ", "stream is immediate", "stream is c[] constant");
  static_assert(sm50_value("Out", "always", "out_type", "Emit") == uint32_t(Sm70OutType::Emit) &&
                sm50_value("Out", "always", "out_type", "Cut") == uint32_t(Sm70OutType::Cut) &&
                sm50_value("Out", "always", "out_type", "EmitThenCut") == uint32_t(Sm70OutType::EmitThenCut));
  Writer w(generation_, op.guard);
  const uint32_t type = static_cast<uint32_t>(op.type);
  if (!w.require(type >= 1 && type <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.handle))) return w.finish(out);
  w.b_slot(kForms, op.stream);
  w.field(sm50_field("Out", "always", "out_type"), type);
  w.gpr(sm50_field("Out", "always", "handle").lo, op.handle);
  w.dst(sm50_field("Out", "always", "dst").lo, op.dst);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
