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

// The SM 3.2 - 3.7 memory, constant, attribute, interpolation and system-value instructions and the Kepler surface helpers (NAK tables Ld,
// St, LdSharedLock, StSCheckUnlock, Atom, Ldc, CCtl, MemBar, AL2P, ALd, ASt, Ipa, PixLd, S2R, Out, ViLd, SuClamp, SuBfm, SuEau, IMadSp,
// SuLdGa and SuStGa of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md). Where the NAK table leaves a value out (the local and shared LD / ST
// opcodes "opc", the SUCLAMP mode bases, IPA's index register and saturation) the GK110 codegen table of the same file gives it, checked
// against the NAK positions at compile time.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Writer.hpp"

namespace hardware::nv_isa {

using sm32_writer::Writer;
using sm32_writer::alu_form;
using sm32_writer::kDst;
using sm32_writer::kSrc0;
using sm32_writer::kSrc1;
using sm32_writer::kSrc2;

namespace {

constexpr const char* kA = "always";

constexpr const char* kMemType = "set_mem_type (SM32Encoder)";
static_assert(sm32_value(kMemType, kA, "mem_type", "U8") == uint32_t(Sm70MemType::U8) &&
              sm32_value(kMemType, kA, "mem_type", "I8") == uint32_t(Sm70MemType::I8) &&
              sm32_value(kMemType, kA, "mem_type", "U16") == uint32_t(Sm70MemType::U16) &&
              sm32_value(kMemType, kA, "mem_type", "I16") == uint32_t(Sm70MemType::I16) &&
              sm32_value(kMemType, kA, "mem_type", "B32") == uint32_t(Sm70MemType::B32) &&
              sm32_value(kMemType, kA, "mem_type", "B64") == uint32_t(Sm70MemType::B64) &&
              sm32_value(kMemType, kA, "mem_type", "B128") == uint32_t(Sm70MemType::B128));
constexpr const char* kAtomOp = "set_atom_op (SM32Encoder)";
static_assert(sm32_value(kAtomOp, kA, "atom_op", "Add") == uint32_t(Sm70AtomOp::Add) &&
              sm32_value(kAtomOp, kA, "atom_op", "Min") == uint32_t(Sm70AtomOp::Min) &&
              sm32_value(kAtomOp, kA, "atom_op", "Max") == uint32_t(Sm70AtomOp::Max) &&
              sm32_value(kAtomOp, kA, "atom_op", "Inc") == uint32_t(Sm70AtomOp::Inc) &&
              sm32_value(kAtomOp, kA, "atom_op", "Dec") == uint32_t(Sm70AtomOp::Dec) &&
              sm32_value(kAtomOp, kA, "atom_op", "And") == uint32_t(Sm70AtomOp::And) &&
              sm32_value(kAtomOp, kA, "atom_op", "Or") == uint32_t(Sm70AtomOp::Or) &&
              sm32_value(kAtomOp, kA, "atom_op", "Xor") == uint32_t(Sm70AtomOp::Xor) &&
              sm32_value(kAtomOp, kA, "atom_op", "Exch") == uint32_t(Sm70AtomOp::Exch));
constexpr const char* kSuGa = "set_su_ga_offset_mode (SM32Encoder)";
static_assert(sm32_value(kSuGa, kA, "off_type", "U32") == uint32_t(Sm32SuGaOffset::U32) &&
              sm32_value(kSuGa, kA, "off_type", "S32") == uint32_t(Sm32SuGaOffset::S32) &&
              sm32_value(kSuGa, kA, "off_type", "U8") == uint32_t(Sm32SuGaOffset::U8) &&
              sm32_value(kSuGa, kA, "off_type", "S8") == uint32_t(Sm32SuGaOffset::S8));
// The cache operations: the codegen CachingMode helper gives the same numbers (CA 0, CG 1, CS 2, CV 3 / WT 3).
static_assert(sm32_codegen_number("CachingMode (shared field helper)", "c is CACHE_CA") == uint32_t(Sm32LdCache::CacheAll) &&
              sm32_codegen_number("CachingMode (shared field helper)", "c is CACHE_CG") == uint32_t(Sm32LdCache::CacheGlobal) &&
              sm32_codegen_number("CachingMode (shared field helper)", "c is CACHE_CS") == uint32_t(Sm32LdCache::CacheStreaming) &&
              sm32_codegen_number("CachingMode (shared field helper)", "c is CACHE_CV") == uint32_t(Sm32LdCache::CacheInvalidate));

// The registers a value of the memory type takes, and its size in bytes.
constexpr uint32_t type_registers(Sm70MemType type) { return type == Sm70MemType::B128 ? 4 : type == Sm70MemType::B64 ? 2 : 1; }
constexpr uint32_t type_bytes(Sm70MemType type) {
  constexpr uint8_t kBytes[] = {1, 1, 2, 2, 4, 8, 16};
  return kBytes[static_cast<uint32_t>(type)];
}
bool type_ok(Sm70MemType type) { return static_cast<uint32_t>(type) <= static_cast<uint32_t>(Sm70MemType::B128); }
constexpr bool same(BitRange a, BitRange b) { return a.lo == b.lo && a.width == b.width; }
bool is_reg(const Sm70Src& s) { return Writer::is_reg(s) && Writer::no_modifiers(s); }

// The address register at 17:10: a pair for a 64-bit global address; `addr_type` the address-type bit (width 0: 32-bit only).
void address(Writer& w, BitRange addr_type, const Sm32Address& a) {
  if (!is_reg(a.addr)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  if (a.addr_64 && addr_type.width == 0) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.gpr_vec(kSrc0, a.addr, a.addr_64 ? 2 : 1);
  if (addr_type.width != 0) w.flag(addr_type, a.addr_64);
}

// set_mem_access at a 4-bit range: the address type in its lowest bit, the memory type above (as the helper table splits it).
void mem_access(Writer& w, BitRange range, bool addr_64, Sm70MemType type) {
  w.at(range.lo, 1, addr_64 ? 1 : 0);
  w.at(range.lo + 1, range.width - 1, static_cast<uint32_t>(type));
}

// The local and shared LD / ST opcodes NAK calls "opc": the codegen LOAD / STORE words (the NAK tables keep form selector 2 and the
// local / shared field positions; codegen's type at 0x33 and local cache at 0x2f are the same bits).
constexpr const char* kLocalShared = "access.space is Local | Shared";
constexpr uint32_t kLdLocal = sm32_codegen_opcode("LOAD", "src0.getFile() is FILE_MEMORY_LOCAL");
constexpr uint32_t kLdShared = sm32_codegen_opcode("LOAD", "src0.getFile() is FILE_MEMORY_SHARED; otherwise");
constexpr uint32_t kStLocal = sm32_codegen_opcode("STORE", "src0.getFile() is FILE_MEMORY_LOCAL");
constexpr uint32_t kStShared = sm32_codegen_opcode("STORE", "src0.getFile() is FILE_MEMORY_SHARED; otherwise");
static_assert(sm32_codegen_opcode("LOAD", "src0.getFile() is FILE_MEMORY_GLOBAL") == sm32_opcode("Ld", "access.space is Global(_)") &&
              sm32_codegen_opcode("STORE", "src0.getFile() is FILE_MEMORY_GLOBAL") == sm32_opcode("St", "access.space is Global(_)") &&
              sm32_codegen_opcode("LOAD", "src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED") == sm32_opcode("LdSharedLock", kA) &&
              sm32_codegen_opcode("STORE", "src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED") == sm32_opcode("StSCheckUnlock", kA));
static_assert(sm32_form_selector("Ld", kLocalShared) == 2 && sm32_form_selector("St", kLocalShared) == 2 &&
              sm32_field("Ld", kLocalShared, "set_mem_access").lo + 1 == 0x33 && sm32_field("Ld", kLocalShared, "set_ld_cache_op").lo == 0x2f);

// The global atomic data types (the NAK table writes "data_type" for the non-CAS form; the values are those of the codegen ATOM table,
// which sets 52 for S32, 53 for U64, 53:52 for F32 and 52 + 54 for S64).
constexpr uint32_t kNoType = 0xff;
uint32_t atom_type(Sm70AtomType type) {
  switch (type) {
    case Sm70AtomType::U32: return 0;
    case Sm70AtomType::I32: return 1;
    case Sm70AtomType::U64: return 2;
    case Sm70AtomType::F32: return 3;
    case Sm70AtomType::I64: return 5;
    case Sm70AtomType::F64:
    case Sm70AtomType::F16x2: break;
  }
  return kNoType;
}
static_assert(sm32_codegen_set_mask("ATOM", "dType is TYPE_S32", "52") >> 52 == 1 && sm32_codegen_set_mask("ATOM", "dType is TYPE_U64", "53") >> 52 == 2 &&
              sm32_codegen_set_mask("ATOM", "dType is TYPE_F32", "53:52") >> 52 == 3 &&
              sm32_codegen_set_mask("ATOM", "dType is TYPE_S64", "52, 54") >> 52 == 5);
bool is_64(Sm70AtomType type) { return type == Sm70AtomType::U64 || type == Sm70AtomType::I64 || type == Sm70AtomType::F64; }

}  // namespace

// --- loads and stores ----------------------------------------------------------------------------------------------------------------------

Sm32Status Sm32Encoder::encode(const Sm32Ld& op, InstructionBits* out) const {
  constexpr const char* kG = "access.space is Global(_)";
  static_assert(sm32_field("Ld", kA, "dst").lo == kDst && sm32_field("Ld", kA, "addr").lo == kSrc0 && sm32_field("Ld", kG, "offset").width == 32 &&
                sm32_field("Ld", kLocalShared, "offset").width == 24);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global:
      w.opcode(sm32_opcode("Ld", kG), sm32_form_selector("Ld", kG));
      address(w, BitRange{sm32_field("Ld", kG, "set_mem_access").lo, 1}, op.address);
      w.signed_field(sm32_field("Ld", kG, "offset"), op.address.offset);
      mem_access(w, sm32_field("Ld", kG, "set_mem_access"), op.address.addr_64, op.type);
      w.field(sm32_field("Ld", kG, "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
      break;
    case Sm70MemSpace::Local:
    case Sm70MemSpace::Shared:
      // Shared loads take the default cache operation only: codegen writes none for them.
      if (op.space == Sm70MemSpace::Shared && op.cache != Sm32LdCache::CacheAll) [[unlikely]] w.fail(Sm70Status::BadModifier);
      w.opcode(op.space == Sm70MemSpace::Local ? kLdLocal : kLdShared, sm32_form_selector("Ld", kLocalShared));
      address(w, BitRange{}, op.address);
      w.signed_field(sm32_field("Ld", kLocalShared, "offset"), op.address.offset);
      w.field(sm32_field("Ld", kLocalShared, "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
      mem_access(w, sm32_field("Ld", kLocalShared, "set_mem_access"), false, op.type);
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32St& op, InstructionBits* out) const {
  constexpr const char* kG = "access.space is Global(_)";
  static_assert(sm32_field("St", kA, "data").lo == kDst && sm32_field("St", kA, "addr").lo == kSrc0);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global:
      w.opcode(sm32_opcode("St", kG), sm32_form_selector("St", kG));
      address(w, BitRange{sm32_field("St", kG, "set_mem_access").lo, 1}, op.address);
      w.signed_field(sm32_field("St", kG, "offset"), op.address.offset);
      mem_access(w, sm32_field("St", kG, "set_mem_access"), op.address.addr_64, op.type);
      w.field(sm32_field("St", kG, "set_st_cache_op"), static_cast<uint32_t>(op.cache));
      break;
    case Sm70MemSpace::Local:
    case Sm70MemSpace::Shared:
      if (op.space == Sm70MemSpace::Shared && op.cache != Sm32StCache::WriteBack) [[unlikely]] w.fail(Sm70Status::BadModifier);
      w.opcode(op.space == Sm70MemSpace::Local ? kStLocal : kStShared, sm32_form_selector("St", kLocalShared));
      address(w, BitRange{}, op.address);
      w.signed_field(sm32_field("St", kLocalShared, "offset"), op.address.offset);
      w.field(sm32_field("St", kLocalShared, "set_st_cache_op"), static_cast<uint32_t>(op.cache));
      mem_access(w, sm32_field("St", kLocalShared, "set_mem_access"), false, op.type);
      break;
    default:
      w.fail(Sm70Status::OutOfRange);
      break;
  }
  w.gpr_vec(kDst, op.data, type_registers(op.type));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32LdSharedLock& op, InstructionBits* out) const {
  static_assert(sm32_field("LdSharedLock", kA, "dst").lo == kDst && sm32_field("LdSharedLock", kA, "addr").lo == kSrc0 &&
                sm32_codegen_row("LOAD", "if p >= 0", "32 + 16").lo2 == sm32_field("LdSharedLock", kA, "locked").lo - 32);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type), Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm32_opcode("LdSharedLock", kA), sm32_form_selector("LdSharedLock", kA));
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  address(w, BitRange{}, op.address);
  w.signed_field(sm32_field("LdSharedLock", kA, "offset"), op.address.offset);
  w.pred_dst(sm32_field("LdSharedLock", kA, "locked"), op.locked);
  w.field(sm32_field("LdSharedLock", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32StSCheckUnlock& op, InstructionBits* out) const {
  static_assert(sm32_field("StSCheckUnlock", kA, "data").lo == kDst && sm32_field("StSCheckUnlock", kA, "addr").lo == kSrc0);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type), Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  w.opcode(sm32_opcode("StSCheckUnlock", kA), sm32_form_selector("StSCheckUnlock", kA));
  w.gpr_vec(kDst, op.data, type_registers(op.type));
  address(w, BitRange{}, op.address);
  w.signed_field(sm32_field("StSCheckUnlock", kA, "offset"), op.address.offset);
  // The table writes WriteBack (0) at 48:47 and then the predicate at 50:48, which takes bit 48.
  w.field(sm32_field("StSCheckUnlock", kA, "set_st_cache_op"), static_cast<uint32_t>(Sm32StCache::WriteBack));
  w.pred_dst(sm32_field("StSCheckUnlock", kA, "locked"), op.locked);
  w.field(sm32_field("StSCheckUnlock", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Atom& op, InstructionBits* out) const {
  constexpr const char* kCas = "mem_space is Global(addr_type); if let CmpExch(cmp_src) = atom_op";
  constexpr const char* kGlobal = "mem_space is Global(addr_type)";
  constexpr const char* kO = "otherwise";
  constexpr BitRange kCasData = sm32_field("Atom", kGlobal, "data_src");
  constexpr BitRange kCasType = sm32_field("Atom", kGlobal, "data_type");
  constexpr BitRange kCasLayout = sm32_field("Atom", kGlobal, "data_layout");
  constexpr BitRange kData = sm32_field("Atom", kO, "data:");
  constexpr BitRange kType = sm32_field("Atom", kO, "data_type");
  constexpr BitRange kOp = sm32_field("Atom", kO, "set_atom_op");
  constexpr BitRange kOffset = sm32_field("Atom", kA, "addr_offset");
  constexpr BitRange kAddr64 = sm32_field("Atom", kA, "addr_type");
  static_assert(kCasData.lo == kSrc1 && kData.lo == kSrc1 && sm32_field("Atom", kCas, "dst").lo == kDst && sm32_field("Atom", kO, "dst").lo == kDst &&
                sm32_field("Atom", kA, "addr:").lo == kSrc0 && kOffset.width == 20 && kAddr64.lo == 51 &&
                sm32_value("Atom", kA, "addr_type", "A64") == 1);
  static_assert(sm32_codegen_opcode("ATOM", "if subOp == ATOM_CAS") == sm32_opcode("Atom", kCas) &&
                sm32_codegen_opcode("ATOM", "otherwise") == sm32_opcode("Atom", kO) &&
                kOp.lo == 55 && kOp.width == 4 && sm32_codegen_set_mask("ATOM", "subOp is ATOM_EXCH", "58") == uint64_t{1} << (kOp.lo + 3));
  Writer w(generation_, op.guard);
  const bool cas = op.op == Sm70AtomOp::CmpExch;
  const uint32_t value_regs = is_64(op.type) ? 2 : 1;
  if (!w.require(static_cast<uint32_t>(op.op) <= static_cast<uint32_t>(Sm70AtomOp::CmpExch) &&
                     static_cast<uint32_t>(op.type) <= static_cast<uint32_t>(Sm70AtomType::F16x2),
                 Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  if (!w.require(is_reg(op.data))) return w.finish(out);
  // Kepler has no shared or local atomics (shared ones are built from LdSharedLock / StSCheckUnlock).
  if (!w.require(op.space == Sm70MemSpace::Global)) return w.finish(out);
  // F32 only for Add; no F64 or F16x2 type value.
  if (op.type == Sm70AtomType::F32 && op.op != Sm70AtomOp::Add) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (atom_type(op.type) == kNoType) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (!w.good()) return w.finish(out);
  if (cas) {
    // Only the packed layout (compare then new value in data) and the U32 / U64 types (bit 52, as envydis's cas b32 / b64 also reads it).
    if (!w.require(!op.dst.none && (op.type == Sm70AtomType::U32 || op.type == Sm70AtomType::U64))) return w.finish(out);
    w.opcode(sm32_opcode("Atom", kCas), sm32_form_selector("Atom", kCas));
    w.dst_vec(kDst, op.dst, value_regs);
    w.gpr_vec(kCasData.lo, op.data, value_regs * 2);
    w.field(kCasType, op.type == Sm70AtomType::U64 ? 1 : 0);
    w.field(kCasLayout, 0);
  } else {
    // A discarded result writes RZ; codegen encodes an exchange without a result differently, so that form is refused.
    if (!w.require(!(op.dst.none && op.op == Sm70AtomOp::Exch))) return w.finish(out);
    w.opcode(sm32_opcode("Atom", kO), sm32_form_selector("Atom", kO));
    w.dst_vec(kDst, op.dst, value_regs);
    w.gpr_vec(kData.lo, op.data, value_regs);
    w.field(kType, atom_type(op.type));
    w.field(kOp, static_cast<uint32_t>(op.op));
  }
  address(w, kAddr64, op.address);
  w.signed_field(kOffset, op.address.offset);
  return w.finish(out);
}

// --- constants and cache control -------------------------------------------------------------------------------------------------------------

Sm32Status Sm32Encoder::encode(const Sm32Ldc& op, InstructionBits* out) const {
  constexpr BitRange kCbOff = sm32_field("Ldc", kA, "cb.offset");
  constexpr BitRange kCbIdx = sm32_field("Ldc", kA, "cb_idx");
  static_assert(sm32_value("Ldc", kA, "mode", "Indexed") == uint32_t(Sm70LdcMode::Indexed) &&
                sm32_value("Ldc", kA, "mode", "IndexedLinear") == uint32_t(Sm70LdcMode::IndexedLinear) &&
                sm32_value("Ldc", kA, "mode", "IndexedSegmented") == uint32_t(Sm70LdcMode::IndexedSegmented) &&
                sm32_value("Ldc", kA, "mode", "IndexedSegmentedLinear") == uint32_t(Sm70LdcMode::IndexedSegmentedLinear));
  static_assert(kCbOff.width == 16 && kCbIdx.width == 5 && sm32_field("Ldc", kA, "offset").lo == kSrc0);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.mode) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(op.cb.kind == Sm70Src::Kind::CBuf && Writer::no_modifiers(op.cb) && is_reg(op.offset))) return w.finish(out);
  if (op.cb.cb_offset % type_bytes(op.type) != 0) [[unlikely]] w.fail(Sm70Status::OutOfRange);
  w.opcode(sm32_opcode("Ldc", kA), sm32_form_selector("Ldc", kA));
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  w.gpr(kSrc0, op.offset);
  w.field(kCbOff, op.cb.cb_offset);
  w.field(kCbIdx, op.cb.cb_index);
  w.field(sm32_field("Ldc", kA, "mode"), static_cast<uint32_t>(op.mode));
  w.field(sm32_field("Ldc", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Cctl& op, InstructionBits* out) const {
  constexpr const char* kG = "mem_space is Global(addr_type)";
  constexpr const char* kS = "mem_space is Shared";
  static_assert(sm32_value("CCtl", kA, "op", "Qry1") == uint32_t(Sm50CctlOp::Qry1) && sm32_value("CCtl", kA, "op", "PF1") == uint32_t(Sm50CctlOp::Pf1) &&
                sm32_value("CCtl", kA, "op", "PF1_5") == uint32_t(Sm50CctlOp::Pf1_5) && sm32_value("CCtl", kA, "op", "PF2") == uint32_t(Sm50CctlOp::Pf2) &&
                sm32_value("CCtl", kA, "op", "WB") == uint32_t(Sm50CctlOp::Wb) && sm32_value("CCtl", kA, "op", "IV") == uint32_t(Sm50CctlOp::Iv) &&
                sm32_value("CCtl", kA, "op", "IVAll") == uint32_t(Sm50CctlOp::IvAll) && sm32_value("CCtl", kA, "op", "RS") == uint32_t(Sm50CctlOp::Rs));
  static_assert(sm32_field("CCtl", kA, "addr").lo == kSrc0 && sm32_field("CCtl", kG, "addr_offset / 4").width == 30 &&
                sm32_field("CCtl", kS, "addr_offset / 4").width == 22 &&
                sm32_codegen_opcode("CCTL", "if src0.getFile() == FILE_MEMORY_GLOBAL") == sm32_opcode("CCtl", kG) &&
                sm32_codegen_opcode("CCTL", "otherwise") == sm32_opcode("CCtl", kS));
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.op) <= 7 && (op.address.offset & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  switch (op.space) {
    case Sm70MemSpace::Global:
      w.opcode(sm32_opcode("CCtl", kG), sm32_form_selector("CCtl", kG));
      address(w, sm32_field("CCtl", kG, "addr_type"), op.address);
      w.signed_field(sm32_field("CCtl", kG, "addr_offset / 4"), op.address.offset / 4);
      break;
    case Sm70MemSpace::Shared:
      w.opcode(sm32_opcode("CCtl", kS), sm32_form_selector("CCtl", kS));
      address(w, BitRange{}, op.address);
      w.signed_field(sm32_field("CCtl", kS, "addr_offset / 4"), op.address.offset / 4);
      break;
    default:
      w.fail(Sm70Status::BadOperand);   // no local-memory cache control
      break;
  }
  w.field(sm32_field("CCtl", kA, "op"), static_cast<uint32_t>(op.op));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32MemBar& op, InstructionBits* out) const {
  static_assert(sm32_value("MemBar", kA, "scope", "CTA") == uint32_t(Sm70MemScope::Cta) &&
                sm32_value("MemBar", kA, "scope", "GPU") == uint32_t(Sm70MemScope::Gpu) &&
                sm32_value("MemBar", kA, "scope", "System") == uint32_t(Sm70MemScope::System));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.scope) <= 2, Sm70Status::OutOfRange);
  w.opcode(sm32_opcode("MemBar", kA), sm32_form_selector("MemBar", kA));
  w.field(sm32_field("MemBar", kA, "scope"), static_cast<uint32_t>(op.scope));
  return w.finish(out);
}

// --- attributes, interpolation, system values ----------------------------------------------------------------------------------------------

Sm32Status Sm32Encoder::encode(const Sm32AL2P& op, InstructionBits* out) const {
  static_assert(sm32_codegen_opcode("AFETCH", kA) == sm32_opcode("AL2P", kA));
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.offset))) return w.finish(out);
  w.require((op.addr & 3) == 0, Sm70Status::OutOfRange);
  w.opcode(sm32_opcode("AL2P", kA), sm32_form_selector("AL2P", kA));
  w.dst(sm32_field("AL2P", kA, "dst").lo, op.dst);
  w.gpr(sm32_field("AL2P", kA, "offset").lo, op.offset);
  w.field(sm32_field("AL2P", kA, "addr"), op.addr);
  w.flag(sm32_field("AL2P", kA, "output"), op.output);
  w.field(sm32_field("AL2P", kA, "0"), sm32_literal("AL2P", kA, "51:50"));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32ALd& op, InstructionBits* out) const {
  static_assert(sm32_codegen_opcode("VFETCH", kA) == sm32_opcode("ALd", kA) && sm32_field("ALd", kA, "vtx").lo == kSrc2);
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.vertex) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm32_opcode("ALd", kA), sm32_form_selector("ALd", kA));
  w.dst_vec(kDst, op.dst, op.comps);
  w.gpr(sm32_field("ALd", kA, "offset").lo, op.offset);
  w.field(sm32_field("ALd", kA, "addr"), op.addr);
  w.flag(sm32_field("ALd", kA, "patch"), op.patch);
  w.flag(sm32_field("ALd", kA, "output"), op.output);
  w.gpr(kSrc2, op.vertex);
  w.field(sm32_field("ALd", kA, "comps - 1"), op.comps - 1u);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32ASt& op, InstructionBits* out) const {
  static_assert(sm32_codegen_opcode("EXPORT", kA) == sm32_opcode("ASt", kA) && sm32_field("ASt", kA, "vtx").lo == kSrc2);
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.data) && is_reg(op.vertex) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm32_opcode("ASt", kA), sm32_form_selector("ASt", kA));
  w.gpr_vec(kDst, op.data, op.comps);
  w.gpr(sm32_field("ASt", kA, "offset").lo, op.offset);
  w.field(sm32_field("ASt", kA, "addr"), op.addr);
  w.flag(sm32_field("ASt", kA, "patch"), op.patch);
  w.gpr(kSrc2, op.vertex);
  w.field(sm32_field("ASt", kA, "comps - 1"), op.comps - 1u);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Ipa& op, InstructionBits* out) const {
  constexpr BitRange kIndex = sm32_field("Ipa", kA, "Zero: GPR");
  constexpr BitRange kSat = sm32_field("Ipa", kA, "false");
  constexpr BitRange kLoc = sm32_field("Ipa", kA, "loc");
  constexpr BitRange kFreq = sm32_field("Ipa", kA, "freq");
  // codegen INTERP: the index register at 10 (NAK writes RZ there), saturation at 50 (NAK writes false), the mode at 54:53 and 52:51.
  static_assert(kIndex.lo == kSrc0 && sm32_codegen_row("INTERP", "if saturate", "50").lo == kSat.lo &&
                sm32_codegen_opcode("INTERP", kA) == sm32_opcode("Ipa", kA));
  static_assert(sm32_value("Ipa", kA, "loc", "Default") == uint32_t(Sm70IpaLoc::Default) &&
                sm32_value("Ipa", kA, "loc", "Centroid") == uint32_t(Sm70IpaLoc::Centroid) &&
                sm32_value("Ipa", kA, "loc", "Offset") == uint32_t(Sm70IpaLoc::Offset) &&
                sm32_value("Ipa", kA, "freq", "Pass") == uint32_t(Sm50IpaFreq::Pass) &&
                sm32_value("Ipa", kA, "freq", "PassMulW") == uint32_t(Sm50IpaFreq::PassMulW) &&
                sm32_value("Ipa", kA, "freq", "Constant") == uint32_t(Sm50IpaFreq::Constant) &&
                sm32_value("Ipa", kA, "freq", "State") == uint32_t(Sm50IpaFreq::State));
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.index) && is_reg(op.inv_w) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(static_cast<uint32_t>(op.loc) <= 2 && static_cast<uint32_t>(op.freq) <= 3 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  // The 1/w source only for PassMulW, the offset only for the Offset location: elsewhere both slots hold RZ (codegen's PINTERP / OFFSET).
  const bool wants_w = op.freq == Sm50IpaFreq::PassMulW, wants_offset = op.loc == Sm70IpaLoc::Offset;
  if (wants_w != (op.inv_w.kind == Sm70Src::Kind::Gpr) || wants_offset != (op.offset.kind == Sm70Src::Kind::Gpr)) [[unlikely]] {
    w.fail(Sm70Status::BadOperand);
    return w.finish(out);
  }
  w.opcode(sm32_opcode("Ipa", kA), sm32_form_selector("Ipa", kA));
  w.dst(sm32_field("Ipa", kA, "dst").lo, op.dst);
  w.gpr(sm32_field("Ipa", kA, "offset").lo, op.offset);
  w.gpr(sm32_field("Ipa", kA, "inv_w").lo, op.inv_w);
  w.field(sm32_field("Ipa", kA, "addr"), op.addr);
  w.gpr(kIndex.lo, op.index);
  w.flag(kSat, op.saturate);
  w.field(kLoc, static_cast<uint32_t>(op.loc));
  w.field(kFreq, static_cast<uint32_t>(op.freq));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32PixLd& op, InstructionBits* out) const {
  static_assert(sm32_value("PixLd", kA, "val", "MsCount") == uint32_t(Sm32PixVal::MsCount) &&
                sm32_value("PixLd", kA, "val", "CovMask") == uint32_t(Sm32PixVal::CovMask) &&
                sm32_value("PixLd", kA, "val", "Covered") == uint32_t(Sm32PixVal::Covered) &&
                sm32_value("PixLd", kA, "val", "Offset") == uint32_t(Sm32PixVal::Offset) &&
                sm32_value("PixLd", kA, "val", "CentroidOffset") == uint32_t(Sm32PixVal::CentroidOffset) &&
                sm32_value("PixLd", kA, "val", "MyIndex") == uint32_t(Sm32PixVal::MyIndex));
  Writer w(generation_, op.guard);
  const uint32_t val = static_cast<uint32_t>(op.val);
  w.require(val <= 5, Sm70Status::OutOfRange);   // "other = not encodable"
  w.opcode(sm32_opcode("PixLd", kA), sm32_form_selector("PixLd", kA));
  w.dst(sm32_field("PixLd", kA, "dst").lo, op.dst);
  w.gpr(sm32_field("PixLd", kA, "0: GPR").lo, Sm70Src::zero());
  w.field(sm32_field_at("PixLd", kA, "30:23", "0"), sm32_literal("PixLd", kA, "30:23"));
  w.field(sm32_field("PixLd", kA, "val"), val);
  w.pred_dst(sm32_field("PixLd", kA, "unused"), kSm70True);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32S2R& op, InstructionBits* out) const {
  static_assert(sm32_codegen_opcode("MOV", "else if src0.getFile() == FILE_SYSTEM_VALUE") == sm32_opcode("S2R", kA) &&
                sm32_field("S2R", kA, "idx").lo == kSrc1);
  Writer w(generation_, op.guard);
  w.opcode(sm32_opcode("S2R", kA), sm32_form_selector("S2R", kA));
  w.dst(sm32_field("S2R", kA, "dst").lo, op.dst);
  w.field(sm32_field("S2R", kA, "idx"), op.index);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Out& op, InstructionBits* out) const {
  static_assert(sm32_value("Out", kA, "out_type", "Emit") == uint32_t(Sm70OutType::Emit) &&
                sm32_value("Out", kA, "out_type", "Cut") == uint32_t(Sm70OutType::Cut) &&
                sm32_value("Out", kA, "out_type", "EmitThenCut") == uint32_t(Sm70OutType::EmitThenCut));
  Writer w(generation_, op.guard);
  const uint32_t type = static_cast<uint32_t>(op.type);
  if (!w.require(type >= 1 && type <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.handle))) return w.finish(out);
  if (!w.require(Writer::no_modifiers(op.stream), Sm70Status::BadModifier)) return w.finish(out);
  w.alu(alu_form("Out", kA), op.stream, nullptr);
  w.dst(kDst, op.dst);
  w.gpr(kSrc0, op.handle);
  w.field(sm32_field("Out", kA, "out_type"), type);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32ViLd& op, InstructionBits* out) const {
  static_assert(sm32_field("ViLd", kA, "idx").lo == kSrc0 && sm32_field("ViLd", kA, "off").lo == kSrc1 && sm32_field("ViLd", kA, "off").width == 8);
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.index))) return w.finish(out);
  w.opcode(sm32_opcode("ViLd", kA), sm32_form_selector("ViLd", kA));
  w.dst(sm32_field("ViLd", kA, "dst").lo, op.dst);
  w.gpr(kSrc0, op.index);
  w.field(sm32_field("ViLd", kA, "off"), op.offset);
  return w.finish(out);
}

// --- the surface address helpers ----------------------------------------------------------------------------------------------------------

Sm32Status Sm32Encoder::encode(const Sm32SuClamp& op, InstructionBits* out) const {
  // The mode bases of "mode + round": codegen's SUCLAMP_SD / PL / BL (round 0) are 0, 5 and 10; the rounds R1-R16 add 0-4.
  constexpr const char* kMode = "SUCLAMPMode (shared field helper)";
  constexpr uint32_t kBases[3] = {sm32_codegen_number(kMode, "subOp & ~SUCLAMP_2D is SUCLAMP_SD(0, 1)"),
                                  sm32_codegen_number(kMode, "subOp & ~SUCLAMP_2D is SUCLAMP_PL(0, 1)"),
                                  sm32_codegen_number(kMode, "subOp & ~SUCLAMP_2D is SUCLAMP_BL(0, 1)")};
  static_assert(kBases[0] == 0 && kBases[1] == 5 && kBases[2] == 10 &&
                sm32_codegen_number(kMode, "subOp & ~SUCLAMP_2D is SUCLAMP_BL(4, 1)") == kBases[2] + 4 &&
                sm32_codegen_number(kMode, "subOp & ~SUCLAMP_2D is SUCLAMP_PL(4, 1)") == kBases[1] + 4);
  static_assert(sm32_codegen_row(kMode, "if subOp & SUCLAMP_2D", "56").lo == sm32_field("SuClamp", kA, "is_2d").lo &&
                sm32_codegen_row(kMode, "always", "52+").field[0] == 'm' && sm32_field("SuClamp", kA, "mode + round").lo == 52);
  Writer w(generation_, op.guard);
  const uint32_t mode = static_cast<uint32_t>(op.mode), round = static_cast<uint32_t>(op.round);
  if (!w.require(mode <= 2 && round <= 4, Sm70Status::OutOfRange)) return w.finish(out);
  if (!Writer::no_modifiers(op.coords) || !Writer::no_modifiers(op.params)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.alu(alu_form("SuClamp", kA), op.params, nullptr);
  w.dst(kDst, op.dst);
  w.gpr(kSrc0, op.coords);
  w.field(sm32_field("SuClamp", kA, "imm"), op.imm);   // 6 bits: refused above 63
  w.pred_dst(sm32_field("SuClamp", kA, "out_of_bounds"), op.out_of_bounds);
  w.flag(sm32_field("SuClamp", kA, "is_s32"), op.is_s32);
  w.field(sm32_field("SuClamp", kA, "mode + round"), kBases[mode] + round);
  w.flag(sm32_field("SuClamp", kA, "is_2d"), op.is_2d);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32SuBfm& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1) || !Writer::no_modifiers(op.src2)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  w.alu(alu_form("SuBfm", kA), op.src1, &op.src2);
  w.dst(kDst, op.dst);
  w.gpr(kSrc0, op.src0);
  w.flag(sm32_field("SuBfm", kA, "is_3d"), op.is_3d);
  w.pred_dst(sm32_field("SuBfm", kA, "pdst"), op.pdst);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32SuEau& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.off) || !Writer::no_modifiers(op.bit_field)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  // addr is a register (49:42), never the constant-buffer operand.
  if (!w.require(is_reg(op.addr))) return w.finish(out);
  w.alu(alu_form("SuEau", kA), op.bit_field, &op.addr);
  w.dst(kDst, op.dst);
  w.gpr(kSrc0, op.off);
  return w.finish(out);
}

namespace {
// IMADSP's source types: the sign bit and the unsigned part's value per source (the table's selectors; "not encodable" refused).
constexpr const char* kExplicit = "mode is Explicit([src0, src1, src2])";
constexpr bool madsp_signed(Sm32MadSpType t) { return static_cast<uint32_t>(t) >= static_cast<uint32_t>(Sm32MadSpType::S32); }
constexpr Sm32MadSpType madsp_unsigned(Sm32MadSpType t) {
  return static_cast<Sm32MadSpType>(static_cast<uint32_t>(t) & 3);   // S32 -> U32, S24 -> U24, S16Hi -> U16Hi, S16Lo -> U16Lo
}
static_assert(madsp_unsigned(Sm32MadSpType::S16Lo) == Sm32MadSpType::U16Lo && madsp_unsigned(Sm32MadSpType::S24) == Sm32MadSpType::U24);
constexpr uint32_t kNotEncodable = 0xff;
uint32_t madsp_src0(Sm32MadSpType u) {
  switch (u) {
    case Sm32MadSpType::U32: return sm32_value("IMadSp", kExplicit, "src0.unsigned()", "U32");
    case Sm32MadSpType::U24: return sm32_value("IMadSp", kExplicit, "src0.unsigned()", "U24");
    case Sm32MadSpType::U16Lo: return sm32_value("IMadSp", kExplicit, "src0.unsigned()", "U16Lo");
    case Sm32MadSpType::U16Hi: return sm32_value("IMadSp", kExplicit, "src0.unsigned()", "U16Hi");
    default: break;
  }
  return kNotEncodable;
}
uint32_t madsp_src1(Sm32MadSpType u) {
  switch (u) {
    case Sm32MadSpType::U24: return sm32_value("IMadSp", kExplicit, "src1.unsigned()", "U24");
    case Sm32MadSpType::U16Lo: return sm32_value("IMadSp", kExplicit, "src1.unsigned()", "U16Lo");
    default: break;
  }
  return kNotEncodable;
}
uint32_t madsp_src2(Sm32MadSpType u) {
  static_assert(sm32_not_encodable("IMadSp", kExplicit, "src2.unsigned()", "U16Hi"));
  switch (u) {
    case Sm32MadSpType::U32: return sm32_value("IMadSp", kExplicit, "src2.unsigned()", "U32");
    case Sm32MadSpType::U24: return sm32_value("IMadSp", kExplicit, "src2.unsigned()", "U24");
    case Sm32MadSpType::U16Lo: return sm32_value("IMadSp", kExplicit, "src2.unsigned()", "U16Lo");
    default: break;
  }
  return kNotEncodable;
}
}  // namespace

Sm32Status Sm32Encoder::encode(const Sm32IMadSp& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1) || !Writer::no_modifiers(op.src2)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  w.alu(alu_form("IMadSp", kA), op.src1, &op.src2);
  w.dst(kDst, op.dst);
  w.gpr(kSrc0, op.src0);
  if (op.from_src1) {
    w.field(sm32_field("IMadSp", "mode is FromSrc1", "3"), sm32_literal("IMadSp", "mode is FromSrc1", "55:54"));
    return w.finish(out);
  }
  if (!w.require(static_cast<uint32_t>(op.type0) <= 7 && static_cast<uint32_t>(op.type1) <= 7 && static_cast<uint32_t>(op.type2) <= 7,
                 Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  const uint32_t t0 = madsp_src0(madsp_unsigned(op.type0)), t1 = madsp_src1(madsp_unsigned(op.type1)), t2 = madsp_src2(madsp_unsigned(op.type2));
  // src2's sign has no bit: only a 32-bit addend (where the sign does not change the sum) may be signed.
  const bool src2_sign_lost = madsp_signed(op.type2) && op.type2 != Sm32MadSpType::S32;
  if (t0 == kNotEncodable || t1 == kNotEncodable || t2 == kNotEncodable || src2_sign_lost) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
    return w.finish(out);
  }
  w.flag(sm32_field("IMadSp", kExplicit, "src0.sign()"), madsp_signed(op.type0));
  w.field(sm32_field("IMadSp", kExplicit, "src0.unsigned()"), t0);
  w.field(sm32_field("IMadSp", kExplicit, "src2.unsigned()"), t2);
  w.flag(sm32_field("IMadSp", kExplicit, "src1.sign()"), madsp_signed(op.type1));
  w.field(sm32_field("IMadSp", kExplicit, "src1.unsigned()"), t1);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32SuLdGa& op, InstructionBits* out) const {
  constexpr const char* kC = "format is c[] constant";
  constexpr const char* kR = "format is GPR or RZ";
  static_assert(sm32_field("SuLdGa", kC, "cb").lo == sm32_writer::kCbOffset && sm32_field("SuLdGa", kR, "format").lo == kSrc1 &&
                sm32_field("SuLdGa", kA, "dst").lo == kDst && sm32_field("SuLdGa", kA, "addr").lo == kSrc0);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.offset_mode) <= 3 && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  if (!w.require(Writer::no_modifiers(op.format) && is_reg(op.addr))) return w.finish(out);
  if (is_reg(op.format)) {
    w.opcode(sm32_opcode("SuLdGa", kR), sm32_form_selector("SuLdGa", kR));
    w.field(sm32_field("SuLdGa", kR, "set_mem_type"), static_cast<uint32_t>(op.type));
    w.field(sm32_field("SuLdGa", kR, "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
    w.gpr(kSrc1, op.format);
  } else if (op.format.kind == Sm70Src::Kind::CBuf) {
    w.opcode(sm32_opcode("SuLdGa", kC), sm32_form_selector("SuLdGa", kC));
    w.field(sm32_field("SuLdGa", kC, "set_mem_type"), static_cast<uint32_t>(op.type));
    w.field(sm32_field("SuLdGa", kC, "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
    w.cbuf(op.format);
  } else {
    w.fail(Sm70Status::BadOperand);
    return w.finish(out);
  }
  w.pred_src(sm32_field("SuLdGa", kA, "out_of_bounds: predicate"), sm32_field("SuLdGa", kA, "out_of_bounds: invert"), op.out_of_bounds);
  w.field(sm32_field("SuLdGa", kA, "0"), sm32_literal("SuLdGa", kA, "47:46"));
  w.field(sm32_field("SuLdGa", kA, "set_su_ga_offset_mode"), static_cast<uint32_t>(op.offset_mode));
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  w.gpr_vec(kSrc0, op.addr, 2);   // the address pair [addr >> 8, addr & 0xff]
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32SuStGa& op, InstructionBits* out) const {
  constexpr const char* kC = "format is c[] constant";
  constexpr const char* kR = "format is GPR or RZ";
  constexpr const char* kCB = "format is c[] constant; image_access is Binary(mem_type)";
  constexpr const char* kCF = "format is c[] constant; image_access is Formatted(mask)";
  constexpr const char* kRB = "format is GPR or RZ; image_access is Binary(mem_type)";
  constexpr const char* kRF = "format is GPR or RZ; image_access is Formatted(mask)";
  static_assert(sm32_field("SuStGa", kC, "cb").lo == sm32_writer::kCbOffset && sm32_field("SuStGa", kR, "format").lo == kDst &&
                sm32_field("SuStGa", kA, "addr").lo == kSrc0 && sm32_field("SuStGa", kA, "data").lo == kSrc2 &&
                same(sm32_field("SuStGa", kCB, "0"), sm32_field("SuStGa", kCF, "mask")) && same(sm32_field("SuStGa", kRB, "0"), sm32_field("SuStGa", kRF, "mask")) &&
                same(sm32_field("SuStGa", kCB, "set_mem_type"), sm32_field("SuStGa", kCF, "0")) &&
                same(sm32_field("SuStGa", kRB, "set_mem_type"), sm32_field("SuStGa", kRF, "0")));
  constexpr uint8_t kMaskRegisters[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.offset_mode) <= 3 && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  const Sm70ImageAccess& a = op.access;
  const bool mask_ok = a.channel_mask == 0x1 || a.channel_mask == 0x3 || a.channel_mask == 0xf;
  if (!w.require(a.formatted ? mask_ok : type_ok(a.type), Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(Writer::no_modifiers(op.format) && is_reg(op.addr) && is_reg(op.data))) return w.finish(out);
  const uint32_t mask = a.formatted ? a.channel_mask : 0, type = a.formatted ? 0 : static_cast<uint32_t>(a.type);
  if (is_reg(op.format)) {
    w.opcode(sm32_opcode("SuStGa", kR), sm32_form_selector("SuStGa", kR));
    w.gpr(kDst, op.format);
    w.field(sm32_field("SuStGa", kR, "0"), sm32_literal("SuStGa", kR, "24:23"));
    w.field(sm32_field("SuStGa", kRF, "mask"), mask);
    w.field(sm32_field("SuStGa", kRB, "set_mem_type"), type);
    w.field(sm32_field("SuStGa", kR, "set_su_ga_offset_mode"), static_cast<uint32_t>(op.offset_mode));
    w.field(sm32_field("SuStGa", kR, "set_st_cache_op"), static_cast<uint32_t>(op.cache));
  } else if (op.format.kind == Sm70Src::Kind::CBuf) {
    w.opcode(sm32_opcode("SuStGa", kC), sm32_form_selector("SuStGa", kC));
    w.field(sm32_field("SuStGa", kC, "0"), sm32_literal("SuStGa", kC, "3:2"));
    w.field(sm32_field("SuStGa", kCF, "mask"), mask);
    w.field(sm32_field("SuStGa", kCB, "set_mem_type"), type);
    w.field(sm32_field("SuStGa", kC, "set_su_ga_offset_mode"), static_cast<uint32_t>(op.offset_mode));
    w.cbuf(op.format);
    w.field(sm32_field("SuStGa", kC, "set_st_cache_op"), static_cast<uint32_t>(op.cache));
  } else {
    w.fail(Sm70Status::BadOperand);
    return w.finish(out);
  }
  w.pred_src(sm32_field("SuStGa", kA, "out_of_bounds: predicate"), sm32_field("SuStGa", kA, "out_of_bounds: invert"), op.out_of_bounds);
  w.gpr_vec(kSrc0, op.addr, 2);
  w.gpr_vec(kSrc2, op.data, a.formatted ? kMaskRegisters[a.channel_mask] : type_registers(a.type));
  return w.finish(out);
}

}  // namespace hardware::nv_isa
