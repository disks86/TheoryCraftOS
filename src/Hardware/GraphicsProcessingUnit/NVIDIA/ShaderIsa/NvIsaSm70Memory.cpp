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

// The SM 7.0+ memory, constant, attribute and interpolation instructions (NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm70Volta.md, the
// memory-order rules of ShaderIsa.md 6.5). The values of every enumeration are checked against the document's text at compile time.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Writer.hpp"

namespace hardware::nv_isa {

using namespace sm70_writer;

namespace {

constexpr const char* kMemType = "set_mem_type (SM70Encoder)";
static_assert(sm70_value(kMemType, "always", "mem_type", "U8") == static_cast<uint32_t>(Sm70MemType::U8));
static_assert(sm70_value(kMemType, "always", "mem_type", "I8") == static_cast<uint32_t>(Sm70MemType::I8));
static_assert(sm70_value(kMemType, "always", "mem_type", "U16") == static_cast<uint32_t>(Sm70MemType::U16));
static_assert(sm70_value(kMemType, "always", "mem_type", "I16") == static_cast<uint32_t>(Sm70MemType::I16));
static_assert(sm70_value(kMemType, "always", "mem_type", "B32") == static_cast<uint32_t>(Sm70MemType::B32));
static_assert(sm70_value(kMemType, "always", "mem_type", "B64") == static_cast<uint32_t>(Sm70MemType::B64));
static_assert(sm70_value(kMemType, "always", "mem_type", "B128") == static_cast<uint32_t>(Sm70MemType::B128));

constexpr const char* kEviction = "set_eviction_priority (SM70Encoder)";
static_assert(sm70_value(kEviction, "always", "First", "First") == static_cast<uint32_t>(Sm70Eviction::First));
static_assert(sm70_value(kEviction, "always", "First", "Normal") == static_cast<uint32_t>(Sm70Eviction::Normal));
static_assert(sm70_value(kEviction, "always", "First", "Last") == static_cast<uint32_t>(Sm70Eviction::Last));
static_assert(sm70_value(kEviction, "always", "First", "LastUse") == static_cast<uint32_t>(Sm70Eviction::LastUse));
static_assert(sm70_value(kEviction, "always", "First", "Unchanged") == static_cast<uint32_t>(Sm70Eviction::Unchanged));
static_assert(sm70_value(kEviction, "always", "First", "NoAllocate") == static_cast<uint32_t>(Sm70Eviction::NoAllocate));

constexpr BitRange kEvictionField = sm70_field(kEviction, "always", "First");
constexpr const char* kMemAccess = "set_mem_access (SM70Encoder)";
constexpr BitRange kAccessType = sm70_field(kMemAccess, "always", "set_mem_type");
static_assert(sm70_field(kMemAccess, "always", "set_mem_order").lo == kCombinedSm80.lo);
static_assert(sm70_field(kMemAccess, "always", "set_eviction_priority").lo == kEvictionField.lo);

constexpr const char* kStride = "stride.encode_sm75()";
static_assert(static_cast<uint32_t>(Sm70Stride::X16) == 3);   // encode_sm75: X1 0, X4 1, X8 2, X16 3 (a selector table only)

bool is_zero(const Sm70Src& s) { return s.kind == Sm70Src::Kind::Zero; }

}  // namespace

Sm70Status Sm70Encoder::encode(const Sm70Ld& op, InstructionBits* out) const {
  constexpr uint32_t kGlobalU = sm70_opcode("Ld", "access.space is Global(_); if has_ugpr");
  constexpr uint32_t kGlobal = sm70_opcode("Ld", "access.space is Global(_); otherwise");
  constexpr uint32_t kLocal = sm70_opcode("Ld", "access.space is Local");
  constexpr uint32_t kShared = sm70_opcode("Ld", "access.space is Shared");
  constexpr const char* kGU = "access.space is Global(_); if has_ugpr";
  constexpr BitRange kAddr = sm70_field("Ld", kGU, "addr: address GPR");
  constexpr BitRange kAddr64U = sm70_field("Ld", kGU, "addr is 64-bit");
  constexpr BitRange kUAddr = sm70_field("Ld", kGU, "uniform_addr: address UGPR");
  constexpr BitRange kUAddr64 = sm70_field("Ld", kGU, "uniform_addr is 64-bit");
  constexpr BitRange kPred = sm70_field("Ld", kGU, "pred: predicate stored as 7 - index");
  constexpr BitRange kPredNot = sm70_field("Ld", kGU, "pred: invert");
  constexpr BitRange kAddr64 = sm70_field("Ld", "access.space is Global(_); otherwise", "addr is 64-bit");
  constexpr BitRange kUnused = sm70_field("Ld", "access.space is Global(_)", "unused");
  constexpr BitRange kLocalPriority = sm70_field("Ld", "access.space is Local", "1");
  constexpr BitRange kSharedStride = sm70_field("Ld", "access.space is Shared", kStride);
  constexpr BitRange kSharedFalse = sm70_field("Ld", "access.space is Shared", "false");
  constexpr BitRange kDst = sm70_field("Ld", "always", "dst");
  constexpr BitRange kOffset = sm70_field("Ld", "always", "offset");
  constexpr BitRange kHasUgpr = sm70_field("Ld", "always", "has_ugpr");
  static_assert(sm70_field("Ld", "access.space is Local", "addr").lo == kAddr.lo && sm70_field("Ld", "access.space is Shared", "addr").lo == kAddr.lo);
  static_assert(sm70_field("Ld", "access.space is Local; if has_ugpr", "uniform_addr").lo == kUAddr.lo);
  static_assert(sm70_field("Ld", "access.space is Local", "set_mem_type").lo == kAccessType.lo);
  Writer w(generation_, op.guard);
  const bool has_ugpr = generation_.sm >= 73;
  const Sm70Address& a = op.address;
  const bool global = op.access.space == Sm70MemSpace::Global;
  if ((!has_ugpr && !is_zero(a.uniform)) || (!(global && has_ugpr) && (op.pred.index != kSm70True || op.pred.invert))) [[unlikely]] {
    return Sm70Status::BadOperand;   // no uniform address before SM 7.3; a load predicate only in the SM 7.3+ global form
  }
  if (!global && (a.addr_64 || a.uniform_64)) [[unlikely]] return Sm70Status::BadOperand;   // local and shared addresses are 32-bit
  switch (op.access.space) {
    case Sm70MemSpace::Global:
      w.opcode(has_ugpr ? kGlobalU : kGlobal);
      w.gpr(kAddr.lo, a.addr);
      if (has_ugpr) {
        w.flag(kAddr64U, a.addr_64);
        w.ureg(kUAddr.lo, a.uniform);
        w.flag(kUAddr64, a.uniform_64);
        w.rev_pred_src(kPred, kPredNot, op.pred);
      } else {
        w.flag(kAddr64, a.addr_64);
      }
      w.pred_dst(kUnused, kSm70True);
      w.field(kAccessType, static_cast<uint32_t>(op.access.type));
      mem_order(w, generation_, op.access.order, op.access.scope);
      w.field(kEvictionField, static_cast<uint32_t>(op.access.eviction));
      break;
    case Sm70MemSpace::Local:
      w.opcode(kLocal);
      w.gpr(kAddr.lo, a.addr);
      if (has_ugpr) w.ureg(kUAddr.lo, a.uniform);
      w.field(kLocalPriority, 1);
      w.field(kAccessType, static_cast<uint32_t>(op.access.type));
      break;
    case Sm70MemSpace::Shared:
      w.opcode(kShared);
      w.gpr(kAddr.lo, a.addr);
      if (has_ugpr) w.ureg(kUAddr.lo, a.uniform);
      w.field(kAccessType, static_cast<uint32_t>(op.access.type));
      w.field(kSharedStride, static_cast<uint32_t>(op.access.stride));
      w.flag(kSharedFalse, false);
      break;
  }
  w.dst(kDst.lo, op.dst);
  w.signed_field(kOffset.lo, kOffset.width, a.offset);
  w.flag(kHasUgpr, has_ugpr);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70St& op, InstructionBits* out) const {
  constexpr uint32_t kGlobalU = sm70_opcode("St", "access.space is Global(_); if has_ugpr");
  constexpr uint32_t kGlobal = sm70_opcode("St", "access.space is Global(_); otherwise");
  constexpr uint32_t kLocalU = sm70_opcode("St", "access.space is Local; if has_ugpr");
  constexpr uint32_t kLocal = sm70_opcode("St", "access.space is Local; otherwise");
  constexpr uint32_t kSharedU = sm70_opcode("St", "access.space is Shared; if has_ugpr");
  constexpr uint32_t kShared = sm70_opcode("St", "access.space is Shared; otherwise");
  constexpr const char* kGU = "access.space is Global(_); if has_ugpr";
  constexpr BitRange kAddr = sm70_field("St", kGU, "addr: address GPR");
  constexpr BitRange kAddr64U = sm70_field("St", kGU, "addr is 64-bit");
  constexpr BitRange kUAddr = sm70_field("St", kGU, "uniform_addr: address UGPR");
  constexpr BitRange kUAddr64 = sm70_field("St", kGU, "uniform_addr is 64-bit");
  constexpr BitRange kAddr64 = sm70_field("St", "access.space is Global(_); otherwise", "addr is 64-bit");
  constexpr BitRange kLocalPriority = sm70_field("St", "access.space is Local", "1");
  constexpr BitRange kSharedStride = sm70_field("St", "access.space is Shared", kStride);
  constexpr BitRange kData = sm70_field("St", "always", "data");
  constexpr BitRange kOffset = sm70_field("St", "always", "offset");
  constexpr BitRange kHasUgpr = sm70_field("St", "always", "has_ugpr");
  static_assert(sm70_field("St", "access.space is Local; if has_ugpr", "uniform_addr").lo == kUAddr.lo);
  static_assert(sm70_field("St", "access.space is Shared; if has_ugpr", "uniform_addr").lo == kUAddr.lo);
  Writer w(generation_, op.guard);
  const bool has_ugpr = generation_.sm >= 73;
  const Sm70Address& a = op.address;
  if (!w.require(present_src(op.data))) return w.status();
  if (!has_ugpr && !is_zero(a.uniform)) [[unlikely]] return Sm70Status::BadOperand;
  if (op.access.space != Sm70MemSpace::Global && (a.addr_64 || a.uniform_64)) [[unlikely]] return Sm70Status::BadOperand;
  switch (op.access.space) {
    case Sm70MemSpace::Global:
      w.opcode(has_ugpr ? kGlobalU : kGlobal);
      w.gpr(kAddr.lo, a.addr);
      if (has_ugpr) {
        w.flag(kAddr64U, a.addr_64);
        w.ureg(kUAddr.lo, a.uniform);
        w.flag(kUAddr64, a.uniform_64);
      } else {
        w.flag(kAddr64, a.addr_64);
      }
      w.field(kAccessType, static_cast<uint32_t>(op.access.type));
      mem_order(w, generation_, op.access.order, op.access.scope);
      w.field(kEvictionField, static_cast<uint32_t>(op.access.eviction));
      break;
    case Sm70MemSpace::Local:
      w.opcode(has_ugpr ? kLocalU : kLocal);
      w.gpr(kAddr.lo, a.addr);
      if (has_ugpr) w.ureg(kUAddr.lo, a.uniform);
      w.field(kLocalPriority, 1);
      w.field(kAccessType, static_cast<uint32_t>(op.access.type));
      break;
    case Sm70MemSpace::Shared:
      w.opcode(has_ugpr ? kSharedU : kShared);
      w.gpr(kAddr.lo, a.addr);
      if (has_ugpr) w.ureg(kUAddr.lo, a.uniform);
      w.field(kAccessType, static_cast<uint32_t>(op.access.type));
      w.field(kSharedStride, static_cast<uint32_t>(op.access.stride));
      break;
  }
  w.gpr(kData.lo, op.data);
  w.signed_field(kOffset.lo, kOffset.width, a.offset);
  w.flag(kHasUgpr, has_ugpr);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Atom& op, InstructionBits* out) const {
  constexpr const char* kAtomOp = "set_atom_op (SM70Encoder)";
  constexpr const char* kAtomOpF = "set_atom_op_sm90_float (SM70Encoder)";
  constexpr const char* kAtomType = "set_atom_type (SM70Encoder)";
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Add") == static_cast<uint32_t>(Sm70AtomOp::Add));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Min") == static_cast<uint32_t>(Sm70AtomOp::Min));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Max") == static_cast<uint32_t>(Sm70AtomOp::Max));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Inc") == static_cast<uint32_t>(Sm70AtomOp::Inc));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Dec") == static_cast<uint32_t>(Sm70AtomOp::Dec));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "And") == static_cast<uint32_t>(Sm70AtomOp::And));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Or") == static_cast<uint32_t>(Sm70AtomOp::Or));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Xor") == static_cast<uint32_t>(Sm70AtomOp::Xor));
  static_assert(sm70_value(kAtomOp, "always", "atom_op", "Exch") == static_cast<uint32_t>(Sm70AtomOp::Exch));
  constexpr uint32_t kFloatAdd = sm70_value(kAtomOpF, "always", "atom_op", "Add");
  constexpr uint32_t kFloatMin = sm70_value(kAtomOpF, "always", "atom_op", "Min");
  constexpr uint32_t kFloatMax = sm70_value(kAtomOpF, "always", "atom_op", "Max");
  constexpr BitRange kType4 = sm70_field(kAtomType, "if sm >= 90 && !su", "atom_type");
  constexpr BitRange kType3 = sm70_field(kAtomType, "otherwise", "atom_type");

  constexpr const char* kRed = "mem_space is Global(_); if dst.is_none()";
  constexpr const char* kCas = "mem_space is Global(_); else if let CmpExch(cmp_src) = atom_op";
  constexpr const char* kAtomG = "mem_space is Global(_); otherwise";
  constexpr uint32_t kRedFloat = sm70_opcode("Atom", "mem_space is Global(_); if dst.is_none(); if e.sm >= 90 && atom_type.is_float()");
  constexpr uint32_t kRedInt = sm70_opcode("Atom", "mem_space is Global(_); if dst.is_none(); otherwise");
  constexpr BitRange kRedOpF = sm70_field("Atom", "mem_space is Global(_); if dst.is_none(); if e.sm >= 90 && atom_type.is_float()", "set_atom_op");
  constexpr BitRange kRedOp = sm70_field("Atom", "mem_space is Global(_); if dst.is_none(); otherwise", "set_atom_op");
  constexpr BitRange kRedData = sm70_field("Atom", kRed, "data");
  constexpr BitRange kRedOffset = sm70_field("Atom", kRed, "addr_offset");
  constexpr const char* kRedU = "mem_space is Global(_); if dst.is_none(); if has_ugpr";
  constexpr BitRange kRedAddr = sm70_field("Atom", kRedU, "addr: address GPR");
  constexpr BitRange kRedAddr64U = sm70_field("Atom", kRedU, "addr is 64-bit");
  constexpr BitRange kRedUAddr = sm70_field("Atom", kRedU, "uniform_address: address UGPR");
  constexpr BitRange kRedUAddr64 = sm70_field("Atom", kRedU, "uniform_address is 64-bit");
  constexpr BitRange kRedUBit = sm70_field("Atom", kRedU, "true");
  constexpr BitRange kRedAddr64 = sm70_field("Atom", "mem_space is Global(_); if dst.is_none(); otherwise", "addr is 64-bit");

  constexpr uint32_t kCasOp = sm70_opcode("Atom", kCas);
  constexpr BitRange kCasAddr64 = sm70_field("Atom", kCas, "addr is 64-bit");
  constexpr BitRange kCasCmp = sm70_field("Atom", kCas, "cmpr");
  constexpr BitRange kCasOffset = sm70_field("Atom", kCas, "addr_offset");
  constexpr BitRange kCasData = sm70_field("Atom", kCas, "data");
  constexpr BitRange kCasUnused = sm70_field("Atom", kCas, "unused");

  constexpr uint32_t kAtomFloat = sm70_opcode("Atom", "mem_space is Global(_); otherwise; if e.sm >= 90 && atom_type.is_float()");
  constexpr BitRange kAtomOpFField = sm70_field("Atom", "mem_space is Global(_); otherwise; if e.sm >= 90 && atom_type.is_float()", "set_atom_op");
  constexpr uint32_t kAtomU = sm70_opcode("Atom", "mem_space is Global(_); otherwise; otherwise; if has_ugpr");
  constexpr uint32_t kAtomPlain = sm70_opcode("Atom", "mem_space is Global(_); otherwise; otherwise; otherwise");
  constexpr BitRange kAtomOpField = sm70_field("Atom", "mem_space is Global(_); otherwise; otherwise", "set_atom_op");
  constexpr const char* kA100 = "mem_space is Global(_); otherwise; if e.sm >= 100";
  constexpr BitRange kA100Addr64 = sm70_field("Atom", kA100, "addr is 64-bit");
  constexpr BitRange kA100UAddr = sm70_field("Atom", kA100, "uniform_address: address UGPR");
  constexpr BitRange kA100UAddr64 = sm70_field("Atom", kA100, "uniform_address is 64-bit");
  constexpr BitRange kA100Offset = sm70_field("Atom", kA100, "addr_offset");
  constexpr const char* kAU = "mem_space is Global(_); otherwise; else if has_ugpr";
  constexpr BitRange kAUAddr64 = sm70_field("Atom", kAU, "addr is 64-bit");
  constexpr BitRange kAUUAddr = sm70_field("Atom", kAU, "uniform_address: address UGPR");
  constexpr BitRange kAUUAddr64 = sm70_field("Atom", kAU, "uniform_address is 64-bit");
  constexpr BitRange kAAddr64 = sm70_field("Atom", "mem_space is Global(_); otherwise; otherwise", "addr is 64-bit");
  constexpr BitRange kAOffset = sm70_field("Atom", "mem_space is Global(_); otherwise; otherwise", "addr_offset");
  constexpr BitRange kAData = sm70_field("Atom", kAtomG, "data");
  constexpr BitRange kAUnused = sm70_field("Atom", kAtomG, "unused");
  constexpr BitRange kAHasUgpr = sm70_field("Atom", kAtomG, "has_ugpr");
  constexpr BitRange kGOrder = sm70_field("Atom", "mem_space is Global(_)", "set_mem_order");
  constexpr BitRange kGEviction = sm70_field("Atom", "mem_space is Global(_)", "set_eviction_priority");
  static_assert(kGOrder.lo == kCombinedSm80.lo && kGEviction.lo == kEvictionField.lo);
  static_assert(sm70_field("Atom", kCas, "addr: address GPR").lo == kRedAddr.lo && sm70_field("Atom", kA100, "addr: address GPR").lo == kRedAddr.lo);

  constexpr uint32_t kSharedCas = sm70_opcode("Atom", "mem_space is Shared; if let CmpExch(cmp_src) = atom_op");
  constexpr BitRange kSCasCmp = sm70_field("Atom", "mem_space is Shared; if let CmpExch(cmp_src) = atom_op", "cmpr");
  constexpr BitRange kSCasData = sm70_field("Atom", "mem_space is Shared; if let CmpExch(cmp_src) = atom_op", "data");
  constexpr uint32_t kSharedU = sm70_opcode("Atom", "mem_space is Shared; otherwise; if has_ugpr");
  constexpr BitRange kSUAddr = sm70_field("Atom", "mem_space is Shared; otherwise; if has_ugpr", "uniform_address");
  constexpr BitRange kSUBit = sm70_field("Atom", "mem_space is Shared; otherwise; if has_ugpr", "true");
  constexpr uint32_t kShared = sm70_opcode("Atom", "mem_space is Shared; otherwise; otherwise");
  constexpr BitRange kSData = sm70_field("Atom", "mem_space is Shared; otherwise", "data");
  constexpr BitRange kSOp = sm70_field("Atom", "mem_space is Shared; otherwise", "set_atom_op");
  constexpr BitRange kSAddr = sm70_field("Atom", "mem_space is Shared", "addr:");
  constexpr BitRange kSOffset = sm70_field("Atom", "mem_space is Shared", "addr_offset");
  constexpr BitRange kSStride = sm70_field("Atom", "mem_space is Shared", "addr_stride");
  constexpr BitRange kDst = sm70_field("Atom", "always", "dst");

  Writer w(generation_, op.guard);
  const bool has_ugpr = generation_.sm >= 73;
  const bool sm90 = generation_.sm >= 90;
  const bool is_float = op.type == Sm70AtomType::F32 || op.type == Sm70AtomType::F64 || op.type == Sm70AtomType::F16x2;
  const bool cas = op.op == Sm70AtomOp::CmpExch;
  const Sm70Address& a = op.address;
  if (op.space == Sm70MemSpace::Local) [[unlikely]] return Sm70Status::BadOperand;   // no local atomics
  if (!w.require(present_src(op.data) && (!cas || present_src(op.cmp)))) return w.status();
  if (!has_ugpr && !is_zero(a.uniform)) [[unlikely]] return Sm70Status::BadOperand;
  if (cas && (is_float || !is_zero(a.uniform))) [[unlikely]] return Sm70Status::BadOperand;   // CAS: integer only, no uniform address
  if (op.space == Sm70MemSpace::Shared && (a.addr_64 || a.uniform_64)) [[unlikely]] return Sm70Status::BadOperand;
  // SM 9.0+: the 4-bit type table gives float values only for the float opcodes, which exist only for global memory (status file).
  if (sm90 && is_float && op.space == Sm70MemSpace::Shared) [[unlikely]] return Sm70Status::BadOperand;

  uint32_t type_value = 0;
  if (sm90) {
    switch (op.type) {
      case Sm70AtomType::F16x2: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "F16v2"); break;
      case Sm70AtomType::F32: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "F32 (.FTZ)"); break;
      case Sm70AtomType::F64: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "F64"); break;
      case Sm70AtomType::U32: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "U32"); break;
      case Sm70AtomType::I32: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "I32"); break;
      case Sm70AtomType::U64: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "U64"); break;
      case Sm70AtomType::I64: type_value = sm70_value(kAtomType, "if sm >= 90 && !su", "atom_type", "I64"); break;
    }
  } else {
    switch (op.type) {
      case Sm70AtomType::U32: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "U32"); break;
      case Sm70AtomType::I32: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "I32"); break;
      case Sm70AtomType::U64: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "U64"); break;
      case Sm70AtomType::F32: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "F32"); break;
      case Sm70AtomType::F16x2: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "F16v2"); break;
      case Sm70AtomType::I64: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "I64"); break;
      case Sm70AtomType::F64: type_value = sm70_value(kAtomType, "otherwise", "atom_type", "F64"); break;
    }
  }
  // The float opcodes of SM 9.0 take only add, min and max.
  uint32_t float_op = 0;
  const bool float_opcode = sm90 && is_float && !cas;
  if (float_opcode) {
    if (op.op == Sm70AtomOp::Add) {
      float_op = kFloatAdd;
    } else if (op.op == Sm70AtomOp::Min) {
      float_op = kFloatMin;
    } else if (op.op == Sm70AtomOp::Max) {
      float_op = kFloatMax;
    } else [[unlikely]] {
      return Sm70Status::BadOperand;
    }
  }
  const uint32_t int_op = static_cast<uint32_t>(op.op);

  if (op.space == Sm70MemSpace::Global) {
    if (op.dst.none && !cas) {
      // RED: no result.
      w.opcode(float_opcode ? kRedFloat : kRedInt);
      w.field(float_opcode ? kRedOpF : kRedOp, float_opcode ? float_op : int_op);
      w.gpr(kRedData.lo, op.data);
      w.signed_field(kRedOffset.lo, kRedOffset.width, a.offset);
      w.gpr(kRedAddr.lo, a.addr);
      if (has_ugpr) {
        w.flag(kRedAddr64U, a.addr_64);
        w.ureg(kRedUAddr.lo, a.uniform);
        w.flag(kRedUAddr64, a.uniform_64);
        w.flag(kRedUBit, true);
      } else {
        w.flag(kRedAddr64, a.addr_64);
      }
    } else if (cas) {
      w.opcode(kCasOp);
      w.gpr(kRedAddr.lo, a.addr);
      w.flag(kCasAddr64, a.addr_64);
      w.gpr(kCasCmp.lo, op.cmp);
      w.signed_field(kCasOffset.lo, kCasOffset.width, a.offset);
      w.gpr(kCasData.lo, op.data);
      w.pred_dst(kCasUnused, kSm70True);
    } else {
      w.opcode(float_opcode ? kAtomFloat : has_ugpr ? kAtomU : kAtomPlain);
      w.field(float_opcode ? kAtomOpFField : kAtomOpField, float_opcode ? float_op : int_op);
      w.gpr(kRedAddr.lo, a.addr);
      if (generation_.sm >= 100) {
        w.flag(kA100Addr64, a.addr_64);
        w.ureg(kA100UAddr.lo, a.uniform);
        w.flag(kA100UAddr64, a.uniform_64);
        w.signed_field(kA100Offset.lo, kA100Offset.width, a.offset);
      } else {
        if (has_ugpr) {
          w.flag(kAUAddr64, a.addr_64);
          w.ureg(kAUUAddr.lo, a.uniform);
          w.flag(kAUUAddr64, a.uniform_64);
        } else {
          w.flag(kAAddr64, a.addr_64);
        }
        w.signed_field(kAOffset.lo, kAOffset.width, a.offset);
      }
      w.gpr(kAData.lo, op.data);
      w.pred_dst(kAUnused, kSm70True);
      w.flag(kAHasUgpr, has_ugpr);
    }
    mem_order(w, generation_, op.order, op.scope);
    w.field(kGEviction, static_cast<uint32_t>(op.eviction));
  } else {
    if (cas) {
      w.opcode(kSharedCas);
      w.gpr(kSCasCmp.lo, op.cmp);
      w.gpr(kSCasData.lo, op.data);
    } else {
      w.opcode(has_ugpr ? kSharedU : kShared);
      if (has_ugpr) {
        w.ureg(kSUAddr.lo, a.uniform);
        w.flag(kSUBit, true);
      }
      w.gpr(kSData.lo, op.data);
      w.field(kSOp, int_op);
    }
    w.gpr(kSAddr.lo, a.addr);
    w.signed_field(kSOffset.lo, kSOffset.width, a.offset);
    w.field(kSStride, static_cast<uint32_t>(op.stride));
  }
  w.dst(kDst.lo, op.dst);
  w.field(sm90 ? kType4 : kType3, type_value);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Ldc& op, InstructionBits* out) const {
  constexpr const char* kBU100 = "cb.buf is Binding(idx); if is_uniform(); if e.sm >= 100";
  constexpr const char* kBU = "cb.buf is Binding(idx); if is_uniform(); otherwise";
  constexpr const char* kB = "cb.buf is Binding(idx); otherwise";
  constexpr uint32_t kBindU100 = sm70_opcode("Ldc", kBU100);
  constexpr BitRange kBindU100Bit = sm70_field("Ldc", kBU100, "true");
  constexpr BitRange kBindU100Offset = sm70_field("Ldc", kBU100, "offset");
  constexpr uint32_t kBindU = sm70_opcode("Ldc", kBU);
  constexpr BitRange kBindUBit = sm70_field("Ldc", kBU, "false");
  constexpr BitRange kBindUDst = sm70_field("Ldc", "cb.buf is Binding(idx); if is_uniform()", "dst");
  constexpr uint32_t kBind = sm70_opcode("Ldc", kB);
  constexpr BitRange kBindDst = sm70_field("Ldc", kB, "dst");
  constexpr BitRange kBindOffset = sm70_field("Ldc", kB, "offset");
  constexpr BitRange kBindMode = sm70_field("Ldc", kB, "mode");
  constexpr BitRange kBindBit = sm70_field("Ldc", kB, "false");
  constexpr BitRange kIndex = sm70_field("Ldc", "cb.buf is Binding(idx)", "idx");
  constexpr uint32_t kFreeU100 = sm70_opcode("Ldc", "cb.buf is BindlessUGPR(handle); if is_uniform(); if e.sm >= 100");
  constexpr uint32_t kFreeU = sm70_opcode("Ldc", "cb.buf is BindlessUGPR(handle); if is_uniform(); otherwise");
  constexpr BitRange kFreeUDst = sm70_field("Ldc", "cb.buf is BindlessUGPR(handle); if is_uniform()", "dst");
  constexpr BitRange kFreeU100Offset = sm70_field("Ldc", "cb.buf is BindlessUGPR(handle); if is_uniform(); else if e.sm >= 100", "offset");
  static_assert(sm70_field("Ldc", "cb.buf is BindlessUGPR(handle); if is_uniform(); if e.sm >= 120", "offset").lo == kFreeU100Offset.lo);
  constexpr uint32_t kFree = sm70_opcode("Ldc", "cb.buf is BindlessUGPR(handle); otherwise");
  constexpr BitRange kFreeDst = sm70_field("Ldc", "cb.buf is BindlessUGPR(handle); otherwise", "dst");
  constexpr BitRange kFreeOffset = sm70_field("Ldc", "cb.buf is BindlessUGPR(handle); otherwise", "offset");
  constexpr BitRange kHandle = sm70_field("Ldc", "cb.buf is BindlessUGPR(handle)", "handle");
  constexpr BitRange kFreeBit = sm70_field("Ldc", "cb.buf is BindlessUGPR(handle)", "true");
  constexpr BitRange kCbOffsetU100 = sm70_field("Ldc", "if e.sm >= 100 && is_uniform()", "cb.offset");
  constexpr BitRange kCbOffsetField = sm70_field("Ldc", "otherwise", "cb.offset");
  constexpr BitRange kType = sm70_field("Ldc", "always", "set_mem_type");
  constexpr BitRange kZero120 = sm70_field("Ldc", "if e.sm >= 120", "0");
  constexpr BitRange kFalse100 = sm70_field("Ldc", "else if e.sm >= 100", "false");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(op.uniform, UniformClass::Integer)) return w.status();
  const bool sm100 = generation_.sm >= 100;
  const bool bound = op.cb.kind == Sm70Src::Kind::CBuf;
  if (!bound && op.cb.kind != Sm70Src::Kind::BindlessCBuf) [[unlikely]] return Sm70Status::BadOperand;
  if (op.cb.neg || op.cb.abs || op.cb.swizzle != Sm70Swizzle::None) [[unlikely]] return Sm70Status::BadModifier;
  // Before SM 10.0 the uniform LDC takes no register offset (6.5: "LDC without a register offset").
  if (op.uniform && !sm100 && !is_zero(op.offset)) [[unlikely]] return Sm70Status::BadOperand;
  if (op.uniform && op.mode != Sm70LdcMode::Indexed) [[unlikely]] return Sm70Status::BadOperand;
  if (bound) {
    if (op.uniform) {
      if (sm100) {
        w.opcode(kBindU100);
        w.flag(kBindU100Bit, true);
        w.ureg(kBindU100Offset.lo, op.offset);
      } else {
        w.opcode(kBindU);
        w.flag(kBindUBit, false);
      }
      w.udst(kBindUDst.lo, op.dst);
    } else {
      w.opcode(kBind);
      w.dst(kBindDst.lo, op.dst);
      w.gpr(kBindOffset.lo, op.offset);
      w.field(kBindMode, static_cast<uint32_t>(op.mode));
      w.flag(kBindBit, false);
    }
    w.field(kIndex, op.cb.cb_index);
  } else {
    if (!generation_.uniform_datapath) [[unlikely]] return Sm70Status::WrongGeneration;
    if (op.uniform) {
      w.opcode(sm100 ? kFreeU100 : kFreeU);
      w.udst(kFreeUDst.lo, op.dst);
      if (sm100) w.ureg(kFreeU100Offset.lo, op.offset);
    } else {
      w.opcode(kFree);
      w.dst(kFreeDst.lo, op.dst);
      w.gpr(kFreeOffset.lo, op.offset);
      if (op.mode != Sm70LdcMode::Indexed) [[unlikely]] return Sm70Status::BadOperand;   // the bindless form has no mode field
    }
    w.ureg(kHandle.lo, Sm70Src::ur(op.cb.reg));
    w.flag(kFreeBit, true);
  }
  w.field(sm100 && op.uniform ? kCbOffsetU100 : kCbOffsetField, op.cb.cb_offset);
  w.field(kType, static_cast<uint32_t>(op.type));
  if (generation_.sm >= 120) {
    w.field(kZero120, 0);
  } else if (sm100) {
    w.flag(kFalse100, false);
  }
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Ldcg& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Ldcg", "otherwise");
  constexpr uint32_t kOp100 = sm70_opcode("Ldcg", "if e.sm >= 100");
  constexpr BitRange kDst = sm70_field("Ldcg", "always", "dst");
  constexpr BitRange kAddr = sm70_field("Ldcg", "always", "addr");
  constexpr BitRange kOffset = sm70_field("Ldcg", "always", "offset");
  constexpr BitRange kType = sm70_field("Ldcg", "always", "set_mem_type");
  constexpr BitRange kPred = sm70_field("Ldcg", "always", "pred: uniform predicate");
  constexpr BitRange kPredNot = sm70_field("Ldcg", "always", "pred: invert");
  constexpr BitRange kTrue = sm70_field("Ldcg", "always", "true");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(true, UniformClass::Integer)) return w.status();
  if (op.offset < INT32_MIN || op.offset > INT32_MAX) [[unlikely]] return Sm70Status::OutOfRange;
  w.opcode(generation_.sm >= 100 ? kOp100 : kOp);
  w.udst(kDst.lo, op.dst);
  w.ureg(kAddr.lo, op.addr);
  w.signed_field(kOffset.lo, kOffset.width, op.offset);
  w.field(kType, static_cast<uint32_t>(op.type));
  w.pred_src(kPred, kPredNot, op.pred);
  w.flag(kTrue, true);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Cctl& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("CCtl", "always");
  constexpr BitRange kAddr = sm70_field("CCtl", "always", "addr:");
  constexpr BitRange kOffset = sm70_field("CCtl", "always", "addr_offset");
  constexpr BitRange kCctlOp = sm70_field("CCtl", "always", "op");
  static_assert(sm70_value("CCtl", "always", "op", "WBAllP") == static_cast<uint32_t>(Sm70CctlOp::WbAllP));
  static_assert(sm70_value("CCtl", "always", "op", "IVAll") == static_cast<uint32_t>(Sm70CctlOp::IvAll));
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.gpr(kAddr.lo, op.addr);
  w.signed_field(kOffset.lo, kOffset.width, op.offset);
  w.field(kCctlOp, static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70MemBar& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("MemBar", "always");
  constexpr BitRange kFalse72 = sm70_field_at("MemBar", "always", "72", "false");
  constexpr BitRange kScope = sm70_field("MemBar", "always", "scope");
  constexpr BitRange kFalse80 = sm70_field_at("MemBar", "always", "80", "false");
  constexpr uint32_t kCta = sm70_value("MemBar", "always", "scope", "CTA");
  constexpr uint32_t kGpu = sm70_value("MemBar", "always", "scope", "GPU");
  constexpr uint32_t kSystem = sm70_value("MemBar", "always", "scope", "System");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.flag(kFalse72, false);
  w.field(kScope, op.scope == Sm70MemScope::Cta ? kCta : op.scope == Sm70MemScope::Gpu ? kGpu : kSystem);
  w.flag(kFalse80, false);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70AL2P& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("AL2P", "always");
  constexpr BitRange kDst = sm70_field("AL2P", "always", "dst");
  constexpr BitRange kOffset = sm70_field("AL2P", "always", "offset");
  constexpr BitRange kAddr = sm70_field("AL2P", "always", "addr");
  constexpr BitRange kZero = sm70_field("AL2P", "always", "0");
  constexpr BitRange kOutput = sm70_field("AL2P", "always", "output");
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kOffset.lo, op.offset);
  w.field(kAddr, op.addr);
  w.field(kZero, 0);
  w.flag(kOutput, op.output);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70ALd& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("ALd", "always");
  constexpr BitRange kDst = sm70_field("ALd", "always", "dst");
  constexpr BitRange kVertex = sm70_field("ALd", "always", "vtx");
  constexpr BitRange kOffset = sm70_field("ALd", "always", "offset");
  constexpr BitRange kAddr = sm70_field("ALd", "always", "addr");
  constexpr BitRange kComps = sm70_field("ALd", "always", "comps - 1");
  constexpr BitRange kPatch = sm70_field("ALd", "always", "patch");
  constexpr BitRange kPhys = sm70_field("ALd", "always", "phys");
  constexpr BitRange kOutput = sm70_field("ALd", "always", "output");
  Writer w(generation_, op.guard);
  if (op.comps < 1 || op.comps > 4) [[unlikely]] return Sm70Status::OutOfRange;
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kVertex.lo, op.vertex);
  w.gpr(kOffset.lo, op.offset);
  w.field(kAddr, op.addr);
  w.field(kComps, op.comps - 1u);
  w.flag(kPatch, op.patch);
  w.flag(kPhys, op.phys);
  w.flag(kOutput, op.output);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70ASt& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("ASt", "always");
  constexpr BitRange kData = sm70_field("ASt", "always", "data");
  constexpr BitRange kVertex = sm70_field("ASt", "always", "vtx");
  constexpr BitRange kOffset = sm70_field("ASt", "always", "offset");
  constexpr BitRange kAddr = sm70_field("ASt", "always", "addr");
  constexpr BitRange kComps = sm70_field("ASt", "always", "comps - 1");
  constexpr BitRange kPatch = sm70_field("ASt", "always", "patch");
  constexpr BitRange kPhys = sm70_field("ASt", "always", "phys");
  Writer w(generation_, op.guard);
  if (op.comps < 1 || op.comps > 4) [[unlikely]] return Sm70Status::OutOfRange;
  if (!w.require(present_src(op.data))) return w.status();
  w.opcode(kOp);
  w.gpr(kData.lo, op.data);
  w.gpr(kVertex.lo, op.vertex);
  w.gpr(kOffset.lo, op.offset);
  w.field(kAddr, op.addr);
  w.field(kComps, op.comps - 1u);
  w.flag(kPatch, op.patch);
  w.flag(kPhys, op.phys);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Ipa& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Ipa", "always");
  constexpr BitRange kDst = sm70_field("Ipa", "always", "dst");
  constexpr BitRange kAddr = sm70_field("Ipa", "always", "addr >> 2");
  constexpr BitRange kLoc = sm70_field("Ipa", "always", "loc");
  constexpr BitRange kFreq = sm70_field("Ipa", "always", "freq");
  constexpr BitRange kOffset = sm70_field("Ipa", "always", "offset");
  constexpr BitRange kUnused = sm70_field("Ipa", "always", "unused");
  static_assert(sm70_value("Ipa", "always", "loc", "Centroid") == static_cast<uint32_t>(Sm70IpaLoc::Centroid));
  static_assert(sm70_value("Ipa", "always", "loc", "Offset") == static_cast<uint32_t>(Sm70IpaLoc::Offset));
  static_assert(sm70_value("Ipa", "always", "freq", "Constant") == static_cast<uint32_t>(Sm70IpaFreq::Constant));
  static_assert(sm70_value("Ipa", "always", "freq", "State") == static_cast<uint32_t>(Sm70IpaFreq::State));
  Writer w(generation_, op.guard);
  if ((op.addr & 3) != 0) [[unlikely]] return Sm70Status::OutOfRange;
  // An offset register is read only with the Offset location.
  if (op.loc != Sm70IpaLoc::Offset && !is_zero(op.offset)) [[unlikely]] return Sm70Status::BadOperand;
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.field(kAddr, op.addr >> 2);
  w.field(kLoc, static_cast<uint32_t>(op.loc));
  w.field(kFreq, static_cast<uint32_t>(op.freq));
  w.gpr(kOffset.lo, op.offset);
  w.pred_dst(kUnused, kSm70True);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Isberd& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Isberd", "always");
  constexpr BitRange kDst = sm70_field("Isberd", "always", "dst");
  constexpr BitRange kOffset = sm70_field("Isberd", "always", "offset");
  constexpr BitRange kImm = sm70_field("Isberd", "always", "imm_offset");
  constexpr BitRange kType = sm70_field("Isberd", "always", "mem_type");
  constexpr BitRange kAccess = sm70_field("Isberd", "always", "access_type");
  constexpr BitRange kSkew = sm70_field("Isberd", "always", "skew");
  constexpr BitRange kOutput = sm70_field("Isberd", "always", "output");
  static_assert(sm70_value("Isberd", "always", "mem_type", "B32") == static_cast<uint32_t>(Sm70IsbeType::B32));
  static_assert(sm70_value("Isberd", "always", "access_type", "Attribute") == static_cast<uint32_t>(Sm70IsbeAccess::Attribute));
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kOffset.lo, op.offset);
  w.field(kImm, op.imm_offset);
  w.field(kType, static_cast<uint32_t>(op.type));
  w.field(kAccess, static_cast<uint32_t>(op.access));
  w.flag(kSkew, op.skew);
  w.flag(kOutput, op.output);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Isbewr& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Isbewr", "always");
  constexpr BitRange kOffset = sm70_field("Isbewr", "always", "offset");
  constexpr BitRange kData = sm70_field("Isbewr", "always", "data");
  constexpr BitRange kImm = sm70_field("Isbewr", "always", "imm_offset");
  constexpr BitRange kType = sm70_field("Isbewr", "always", "mem_type");
  constexpr BitRange kAccess = sm70_field("Isbewr", "always", "access_type");
  constexpr BitRange kSkew = sm70_field("Isbewr", "always", "skew");
  constexpr BitRange kOutput = sm70_field("Isbewr", "always", "output");
  static_assert(sm70_value("Isbewr", "always", "access_type", "Map") == static_cast<uint32_t>(Sm70IsbeAccess::Map));
  Writer w(generation_, op.guard);
  // The store takes only the map and attribute access types ("_ = not encodable").
  if (op.access != Sm70IsbeAccess::Map && op.access != Sm70IsbeAccess::Attribute) [[unlikely]] return Sm70Status::BadOperand;
  if (!w.require(present_src(op.data))) return w.status();
  w.opcode(kOp);
  w.gpr(kOffset.lo, op.offset);
  w.gpr(kData.lo, op.data);
  w.field(kImm, op.imm_offset);
  w.field(kType, static_cast<uint32_t>(op.type));
  w.field(kAccess, static_cast<uint32_t>(op.access));
  w.flag(kSkew, op.skew);
  w.flag(kOutput, op.output);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70LdTram& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("LdTram", "always");
  constexpr BitRange kDst = sm70_field("LdTram", "always", "dst");
  constexpr BitRange kZero = sm70_field("LdTram", "always", "e.zero_reg(UGPR)");
  constexpr BitRange kAddr = sm70_field("LdTram", "always", "addr >> 2");
  constexpr BitRange kUseC = sm70_field("LdTram", "always", "use_c");
  constexpr BitRange kTrue = sm70_field("LdTram", "always", "true");
  Writer w(generation_, op.guard);
  if (!w.uniform_allowed(true, UniformClass::Integer)) return w.status();
  if ((op.addr & 3) != 0) [[unlikely]] return Sm70Status::OutOfRange;
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.ureg(kZero.lo, Sm70Src::zero());
  w.field(kAddr, op.addr >> 2);
  w.flag(kUseC, op.use_c);
  w.flag(kTrue, true);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70PixLd& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("PixLd", "always");
  constexpr BitRange kDst = sm70_field("PixLd", "always", "dst");
  constexpr BitRange kVal = sm70_field("PixLd", "always", "val");
  constexpr BitRange kUnused = sm70_field("PixLd", "always", "unused");
  static_assert(sm70_value("PixLd", "always", "val", "InnerCoverage") == static_cast<uint32_t>(Sm70PixVal::InnerCoverage));
  static_assert(sm70_value("PixLd", "always", "val", "MyIndex") == static_cast<uint32_t>(Sm70PixVal::MyIndex));
  Writer w(generation_, op.guard);
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.field(kVal, static_cast<uint32_t>(op.val));
  w.pred_dst(kUnused, kSm70True);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
