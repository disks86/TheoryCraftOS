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

// The SM 2.x / 3.0 memory, attribute and surface-address instructions (NAK tables Ld, St, LdSharedLock, StSCheckUnlock, Atom, Ldc, CCtl,
// MemBar, AL2P, ALd, ASt, Ipa, PixLd, S2R, Out, ViLd, SuClamp, SuBfm, SuEau, IMadSp, SuLdGa and SuStGa of
// docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md; the NVC0 codegen LOAD, STORE, ATOM, CCTL and INTERP tables where the NAK rows leave a value
// out). Every unit, opcode, field and enumeration value comes from the generated rows.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaConstantBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Writer.hpp"

namespace hardware::nv_isa {

using sm20_writer::Writer;
using sm20_writer::kDst;
using sm20_writer::kSrc0;
using sm20_writer::kSrc1;
using sm20_writer::kSrc2;

namespace {

constexpr const char* kA = "always";

constexpr const char* kMemType = "set_mem_type (SM20Encoder)";
static_assert(sm20_value(kMemType, kA, "mem_type", "U8") == uint32_t(Sm70MemType::U8) &&
              sm20_value(kMemType, kA, "mem_type", "I8") == uint32_t(Sm70MemType::I8) &&
              sm20_value(kMemType, kA, "mem_type", "U16") == uint32_t(Sm70MemType::U16) &&
              sm20_value(kMemType, kA, "mem_type", "I16") == uint32_t(Sm70MemType::I16) &&
              sm20_value(kMemType, kA, "mem_type", "B32") == uint32_t(Sm70MemType::B32) &&
              sm20_value(kMemType, kA, "mem_type", "B64") == uint32_t(Sm70MemType::B64) &&
              sm20_value(kMemType, kA, "mem_type", "B128") == uint32_t(Sm70MemType::B128));
constexpr const char* kSuGa = "set_su_ga_offset_mode (SM20Encoder)";
static_assert(sm20_value(kSuGa, kA, "off_type", "U32") == uint32_t(Sm32SuGaOffset::U32) &&
              sm20_value(kSuGa, kA, "off_type", "S32") == uint32_t(Sm32SuGaOffset::S32) &&
              sm20_value(kSuGa, kA, "off_type", "U8") == uint32_t(Sm32SuGaOffset::U8) &&
              sm20_value(kSuGa, kA, "off_type", "S8") == uint32_t(Sm32SuGaOffset::S8));
// The cache operations: the codegen CachingMode helper gives the same numbers at 9:8 (CA 0, CG 0x100, CS 0x200, CV 0x300), and its
// LoadStoreType the memory types at 7:5 (U8 0x00 ... B128 0xc0).
constexpr const char* kCaching = "CachingMode (shared field helper)";
static_assert(sm20_codegen_word(kCaching, "c is CACHE_CG", "-") >> 8 == uint32_t(Sm32LdCache::CacheGlobal) &&
              sm20_codegen_word(kCaching, "c is CACHE_CS", "-") >> 8 == uint32_t(Sm32LdCache::CacheStreaming) &&
              sm20_codegen_word(kCaching, "c is CACHE_CV", "-") >> 8 == uint32_t(Sm32LdCache::CacheInvalidate) &&
              sm20_codegen_word("LoadStoreType (shared field helper)", "ty is TYPE_B128", "-") >> 5 == uint32_t(Sm70MemType::B128) &&
              sm20_codegen_word("LoadStoreType (shared field helper)", "ty is TYPE_S16", "-") >> 5 == uint32_t(Sm70MemType::I16));

// The registers a value of the memory type takes, and its size in bytes.
constexpr uint32_t type_registers(Sm70MemType type) { return type == Sm70MemType::B128 ? 4 : type == Sm70MemType::B64 ? 2 : 1; }
constexpr uint32_t type_bytes(Sm70MemType type) {
  constexpr uint8_t kBytes[] = {1, 1, 2, 2, 4, 8, 16};
  return kBytes[static_cast<uint32_t>(type)];
}
bool type_ok(Sm70MemType type) { return static_cast<uint32_t>(type) <= static_cast<uint32_t>(Sm70MemType::B128); }
bool is_reg(const Sm70Src& s) { return Writer::is_reg(s) && Writer::no_modifiers(s); }

// The address register at 25:20: a pair for a 64-bit global address; `a64` the address-type bit (width 0: 32-bit addresses only).
void address(Writer& w, BitRange a64, const Sm20Address& a) {
  if (!is_reg(a.addr)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  if (a.addr_64 && a64.width == 0) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.gpr_vec(kSrc0, a.addr, a.addr_64 ? 2 : 1);
  if (a64.width != 0) w.flag(a64, a.addr_64);
}

constexpr const char* kGlobal = "access.space is Global(addr_type)";
constexpr const char* kLocal = "access.space is Local";
constexpr const char* kShared = "access.space is Shared";
static_assert(sm20_opcode("Ld", kLocal) == sm20_opcode("Ld", kShared) && sm20_opcode("St", kLocal) == sm20_opcode("St", kShared) &&
              sm20_field("Ld", kLocal, "false").lo == sm20_field("Ld", kShared, "true").lo &&
              sm20_field("Ld", kGlobal, "offset").width == 32 && sm20_field("Ld", kLocal, "offset").width == 24 &&
              sm20_field("Ld", kA, "dst").lo == kDst && sm20_field("Ld", kA, "addr").lo == kSrc0 && sm20_field("St", kA, "data").lo == kDst);
// The codegen LOAD / STORE words agree with the NAK opcodes (global 0x20 / 0x24; local and shared 0x30 / 0x32 with the shared bit 56).
static_assert(sm20_codegen_word("LOAD", "src0.getFile() is FILE_MEMORY_GLOBAL", "-") >> 26 == sm20_opcode("Ld", kGlobal) &&
              sm20_codegen_word("LOAD", "src0.getFile() is FILE_MEMORY_LOCAL", "-") >> 26 == sm20_opcode("Ld", kLocal) &&
              sm20_codegen_word("LOAD", "src0.getFile() is FILE_MEMORY_SHARED; otherwise", "-") == ((sm20_opcode("Ld", kShared) << 26) | (1u << 24)) &&
              sm20_codegen_word("STORE", "src0.getFile() is FILE_MEMORY_GLOBAL", "-") >> 26 == sm20_opcode("St", kGlobal) &&
              sm20_codegen_word("STORE", "src0.getFile() is FILE_MEMORY_SHARED; otherwise", "-") == ((sm20_opcode("St", kShared) << 26) | (1u << 24)));

// LD / ST: the space picks the opcode and the offset width; the shared bit (56) separates local from shared.
template <bool kLoad>
void load_store(Writer& w, Sm70MemSpace space, const Sm20Address& a) {
  constexpr const char* kName = kLoad ? "Ld" : "St";
  switch (space) {
    case Sm70MemSpace::Global:
      w.opcode(sm20_unit(kName, kGlobal), sm20_opcode(kName, kGlobal));
      address(w, sm20_field(kName, kGlobal, "addr_type == A64"), a);
      w.signed_field(sm20_field(kName, kGlobal, "offset"), a.offset);
      return;
    case Sm70MemSpace::Local:
      w.opcode(sm20_unit(kName, kLocal), sm20_opcode(kName, kLocal));
      address(w, BitRange{}, a);
      w.flag(sm20_field(kName, kLocal, "false"), false);
      w.signed_field(sm20_field(kName, kLocal, "offset"), a.offset);
      return;
    case Sm70MemSpace::Shared:
      w.opcode(sm20_unit(kName, kShared), sm20_opcode(kName, kShared));
      address(w, BitRange{}, a);
      w.flag(sm20_field(kName, kShared, "true"), true);
      w.signed_field(sm20_field(kName, kShared, "offset"), a.offset);
      return;
  }
  w.fail(Sm70Status::OutOfRange);
}

// The global atomic data types: "typ" is written as its low bit at 9 and the rest at 61:59; the document gives the values only through
// the codegen ATOM words (word 0 bit 9, word 1 bits 61:59): U32 4, S32 7, U64 5.
constexpr uint32_t codegen_atom_type(uint32_t word0, uint32_t word1) { return (((word1 >> 27) & 7) << 1) | ((word0 >> 9) & 1); }
constexpr uint32_t kAtomU32 = codegen_atom_type(sm20_codegen_word("ATOM", "else if dType == TYPE_U32; subOp is default", "31:0"),
                                                sm20_codegen_word("ATOM", "else if dType == TYPE_U32; subOp is default; if hasDst", "63:32"));
constexpr uint32_t kAtomS32 = codegen_atom_type(sm20_codegen_word("ATOM", "else if dType == TYPE_S32", "31:0"),
                                                sm20_codegen_word("ATOM", "else if dType == TYPE_S32; if hasDst", "63:32"));
constexpr uint32_t kAtomU64 = codegen_atom_type(sm20_codegen_word("ATOM", "if dType == TYPE_U64; subOp is ATOM_ADD", "31:0"),
                                                sm20_codegen_word("ATOM", "if dType == TYPE_U64; subOp is ATOM_ADD; if hasDst", "63:32"));
static_assert(kAtomU32 == 4 && kAtomS32 == 7 && kAtomU64 == 5);
// The operation values (8:5): Add 0 to Xor 7 as codegen's subOp << 5, Exch 8 (word 0 0x105) and CmpExch 9 (0x125).
static_assert(((sm20_codegen_word("ATOM", "else if dType == TYPE_U32; subOp is ATOM_EXCH", "31:0") >> 5) & 0xf) == uint32_t(Sm70AtomOp::Exch) &&
              ((sm20_codegen_word("ATOM", "else if dType == TYPE_U32; subOp is ATOM_CAS", "31:0") >> 5) & 0xf) == uint32_t(Sm70AtomOp::CmpExch));
// NAK's opcodes 0x1 (RED) and 0x11 (ATOM) have the 64-bit address bit (58) set, as NAK only emits A64 atomics; with the type bits (61:59)
// and bit 58 cleared they are codegen's RED (word 1 0x10000000) and ATOM (0x507e0000) opcodes.
constexpr uint32_t kOpcodeTypeAndA64 = 0x0f;
static_assert((sm20_opcode("Atom", "if dst.is_none()") & ~kOpcodeTypeAndA64) ==
                  ((sm20_codegen_word("ATOM", "else if dType == TYPE_U32; subOp is default; otherwise", "63:32") >> 26) & ~kOpcodeTypeAndA64) &&
              (sm20_opcode("Atom", "otherwise") & ~kOpcodeTypeAndA64) ==
                  ((sm20_codegen_word("ATOM", "else if dType == TYPE_U32; subOp is default; if hasDst", "63:32") >> 26) & ~kOpcodeTypeAndA64) &&
              (sm20_opcode("Atom", "if dst.is_none()") & 1) == 1 && (sm20_opcode("Atom", "otherwise") & 1) == 1);
constexpr uint32_t kAtomA64 = 58;
static_assert(sm20_codegen_row("ATOM", "if getIndirect(0, 0); if getIndirect(0, 0)->reg.size == 8", "58").lo == kAtomA64);

constexpr uint32_t kNoType = 0xff;
uint32_t atom_type(Sm70AtomType type) {
  switch (type) {
    case Sm70AtomType::U32: return kAtomU32;
    case Sm70AtomType::I32: return kAtomS32;
    case Sm70AtomType::U64: return kAtomU64;
    default: break;   // F32: see the status file; I64, F64, F16x2: no value in the document
  }
  return kNoType;
}

}  // namespace

// --- loads and stores ----------------------------------------------------------------------------------------------------------------------

Sm20Status Sm20Encoder::encode(const Sm20Ld& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  load_store<true>(w, op.space, op.address);
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  w.field(sm20_field("Ld", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  w.field(sm20_field("Ld", kA, "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20St& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  load_store<false>(w, op.space, op.address);
  w.gpr_vec(kDst, op.data, type_registers(op.type));
  w.field(sm20_field("St", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  w.field(sm20_field("St", kA, "set_st_cache_op"), static_cast<uint32_t>(op.cache));
  return w.finish(out);
}

namespace {
// The SM 2.x lock forms (codegen LOAD / STORE with LOAD_LOCKED / STORE_UNLOCKED below GK104): LDS.LOCK opcode 0x31 with the lock predicate
// at 52:50 (32 + 18), STS.UNLOCK opcode 0x33 with no predicate. SM 3.0 uses NAK's forms (opcodes 0x2a / 0x2e, which codegen also writes
// from GK104 on, the predicate split over 9:8 and 58).
constexpr const char* kLockedFermi = "src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; otherwise";
constexpr const char* kLockedKepler = "src0.getFile() is FILE_MEMORY_SHARED; if subOp == LOAD_LOCKED; if targ->getChipset() >= NVISA_GK104_CHIPSET";
constexpr const char* kUnlockedFermi = "src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED; otherwise";
constexpr const char* kUnlockedKepler = "src0.getFile() is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED; if targ->getChipset() >= NVISA_GK104_CHIPSET";
constexpr uint32_t kLdLockFermi = sm20_codegen_word("LOAD", kLockedFermi, "-") >> 26;
constexpr uint32_t kStUnlockFermi = sm20_codegen_word("STORE", kUnlockedFermi, "-") >> 26;
static_assert(sm20_codegen_word("LOAD", kLockedKepler, "-") >> 26 == sm20_opcode("LdSharedLock", kA) &&
              sm20_codegen_word("STORE", kUnlockedKepler, "-") >> 26 == sm20_opcode("StSCheckUnlock", kA) &&
              (sm20_codegen_word("LOAD", kLockedFermi, "-") & 0x03ffffffu) == 0 && (sm20_codegen_word("STORE", kUnlockedFermi, "-") & 0x03ffffffu) == 0);
constexpr BitRange kLockPredFermi{static_cast<uint8_t>(32 + sm20_codegen_row("LOAD", "if p >= 0; otherwise", "32 + 18").lo2), 3};
static_assert(kLockPredFermi.lo == 50);
constexpr uint32_t kFirstKepler = 30;
}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20LdSharedLock& op, InstructionBits* out) const {
  static_assert(sm20_field("LdSharedLock", kA, "dst").lo == kDst && sm20_field("LdSharedLock", kA, "addr").lo == kSrc0 &&
                sm20_field("LdSharedLock", kA, "offset").width == 24);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type), Sm70Status::OutOfRange)) return w.finish(out);
  const bool kepler = generation_.sm >= kFirstKepler;
  w.opcode(sm20_unit("LdSharedLock", kA), kepler ? sm20_opcode("LdSharedLock", kA) : kLdLockFermi);
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  address(w, BitRange{}, op.address);
  w.signed_field(sm20_field("LdSharedLock", kA, "offset"), op.address.offset);
  w.field(sm20_field("LdSharedLock", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  if (kepler) {
    w.pred_dst2(sm20_field("LdSharedLock", kA, "locked"), sm20_field2("LdSharedLock", kA, "locked"), op.locked);
  } else {
    w.pred_dst(kLockPredFermi, op.locked);
  }
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20StSCheckUnlock& op, InstructionBits* out) const {
  static_assert(sm20_field("StSCheckUnlock", kA, "data").lo == kDst && sm20_field("StSCheckUnlock", kA, "addr").lo == kSrc0);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type), Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  const bool kepler = generation_.sm >= kFirstKepler;
  // The SM 2.x form reports nothing: a predicate to write cannot be encoded there.
  if (!kepler && op.locked != kSm70True) [[unlikely]] w.fail(Sm70Status::BadOperand);
  w.opcode(sm20_unit("StSCheckUnlock", kA), kepler ? sm20_opcode("StSCheckUnlock", kA) : kStUnlockFermi);
  w.gpr_vec(kDst, op.data, type_registers(op.type));
  address(w, BitRange{}, op.address);
  w.signed_field(sm20_field("StSCheckUnlock", kA, "offset"), op.address.offset);
  w.field(sm20_field("StSCheckUnlock", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  if (kepler) w.pred_dst2(sm20_field("StSCheckUnlock", kA, "locked"), sm20_field2("StSCheckUnlock", kA, "locked"), op.locked);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Atom& op, InstructionBits* out) const {
  constexpr const char* kRed = "if dst.is_none()";
  constexpr const char* kO = "otherwise";
  constexpr const char* kCas = "if let CmpExch(cmp_src) = atom_op";
  constexpr BitRange kOffsetLow = sm20_field("Atom", kO, "addr_offset & 0x1ffff");
  constexpr BitRange kOffsetHigh = sm20_field("Atom", kO, "addr_offset >> 17");
  static_assert(sm20_field("Atom", kA, "data").lo == kDst && sm20_field("Atom", kA, "addr").lo == kSrc0 && sm20_field("Atom", kCas, "data").lo == kSrc2 &&
                sm20_field("Atom", kRed, "addr_offset").width == 32 && kOffsetLow.width == 17 && kOffsetHigh.width == 3 &&
                sm20_field("Atom", kA, "typ >> 1").lo == 59 && sm20_field("Atom", kA, "typ & 0x1").lo == 9 && sm20_field("Atom", kA, "op").width == 4);
  Writer w(generation_, op.guard);
  const bool cas = op.op == Sm70AtomOp::CmpExch;
  const bool is_64 = op.type == Sm70AtomType::U64;
  const uint32_t value_regs = is_64 ? 2 : 1;
  if (!w.require(static_cast<uint32_t>(op.op) <= static_cast<uint32_t>(Sm70AtomOp::CmpExch) &&
                     static_cast<uint32_t>(op.type) <= static_cast<uint32_t>(Sm70AtomType::F16x2),
                 Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  if (!w.require(is_reg(op.data))) return w.finish(out);
  // Global memory only (NAK: SM 2.x has only global atomics; shared ones are built from the lock pair).
  if (!w.require(op.space == Sm70MemSpace::Global)) return w.finish(out);
  const uint32_t type = atom_type(op.type);
  if (!w.require(type != kNoType)) return w.finish(out);
  // 64-bit atomics: codegen's Add, Exch and CmpExch on SM 2.x; on Kepler A NAK reports an illegal-instruction error for them.
  if (is_64 && (generation_.sm >= kFirstKepler || !(op.op == Sm70AtomOp::Add || op.op == Sm70AtomOp::Exch || cas))) [[unlikely]] {
    w.fail(Sm70Status::BadOperand);
    return w.finish(out);
  }
  // Exch and CmpExch return the old value: a result register is required.
  if (!w.require(!(op.dst.none && (cas || op.op == Sm70AtomOp::Exch)))) return w.finish(out);
  if (op.dst.none) {
    w.opcode(sm20_unit("Atom", kRed), sm20_opcode("Atom", kRed));
    w.signed_field(sm20_field("Atom", kRed, "addr_offset"), op.address.offset);
  } else {
    w.opcode(sm20_unit("Atom", kO), sm20_opcode("Atom", kO));
    w.dst_vec(sm20_field("Atom", kO, "dst").lo, op.dst, value_regs);
    // A 20-bit signed offset: its low 17 bits at 42:26, the top 3 at 57:55.
    if (op.address.offset < -(1 << 19) || op.address.offset >= (1 << 19)) [[unlikely]] w.fail(Sm70Status::OutOfRange);
    const uint32_t offset = static_cast<uint32_t>(op.address.offset) & 0xfffff;
    w.field(kOffsetLow, offset & 0x1ffff);
    w.field(kOffsetHigh, offset >> 17);
  }
  w.field(sm20_field("Atom", kA, "op"), static_cast<uint32_t>(op.op));
  w.field(sm20_field("Atom", kA, "typ & 0x1"), type & 1);
  w.field(sm20_field("Atom", kA, "typ >> 1"), type >> 1);
  if (cas) {
    // The compare value then the new value, packed: data names the first, the new value's first register goes to 54:49.
    if (op.data.kind == Sm70Src::Kind::Gpr && !w.vector_ok(op.data.reg, value_regs * 2)) [[unlikely]] return w.finish(out);
    if (!w.require(op.data.kind == Sm70Src::Kind::Gpr)) return w.finish(out);
    w.gpr(kDst, op.data);
    w.gpr(sm20_field("Atom", kCas, "data").lo, Sm70Src::r(static_cast<uint8_t>(op.data.reg + value_regs)));
  } else {
    w.gpr_vec(kDst, op.data, value_regs);
    if (!op.dst.none) w.gpr(sm20_field("Atom", "else if !dst.is_none()", "0: GPR").lo, Sm70Src::zero());
  }
  // The address: a register pair for a 64-bit address, the A64 bit at 58 (the lowest opcode bit, written after the opcode).
  address(w, BitRange{kAtomA64, 1}, op.address);
  return w.finish(out);
}

// --- constants and cache control -------------------------------------------------------------------------------------------------------------

Sm20Status Sm20Encoder::encode(const Sm20Ldc& op, InstructionBits* out) const {
  constexpr BitRange kCbOff = sm20_field("Ldc", kA, "cb.offset");
  constexpr BitRange kCbIdx = sm20_field("Ldc", kA, "cb_idx");
  static_assert(sm20_value("Ldc", kA, "mode", "Indexed") == uint32_t(Sm70LdcMode::Indexed) &&
                sm20_value("Ldc", kA, "mode", "IndexedLinear") == uint32_t(Sm70LdcMode::IndexedLinear) &&
                sm20_value("Ldc", kA, "mode", "IndexedSegmented") == uint32_t(Sm70LdcMode::IndexedSegmented) &&
                sm20_value("Ldc", kA, "mode", "IndexedSegmentedLinear") == uint32_t(Sm70LdcMode::IndexedSegmentedLinear));
  static_assert(kCbOff.width == 16 && kCbIdx.width == 5 && sm20_field("Ldc", kA, "offset").lo == kSrc0 && sm20_field("Ldc", kA, "dst").lo == kDst);
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.mode) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(op.cb.kind == Sm70Src::Kind::CBuf && Writer::no_modifiers(op.cb) && is_reg(op.offset))) return w.finish(out);
  // The buffer must exist on the generation (16 on Fermi, 32 from Kepler: 11.5); the offset is aligned to the type.
  if (op.cb.cb_index >= constant_buffer_count(generation_) || op.cb.cb_offset % type_bytes(op.type) != 0) [[unlikely]] {
    w.fail(Sm70Status::OutOfRange);
  }
  w.opcode(sm20_unit("Ldc", kA), sm20_opcode("Ldc", kA));
  w.dst_vec(kDst, op.dst, type_registers(op.type));
  w.gpr(kSrc0, op.offset);
  w.field(kCbOff, op.cb.cb_offset);
  w.field(kCbIdx, op.cb.cb_index);
  w.field(sm20_field("Ldc", kA, "mode"), static_cast<uint32_t>(op.mode));
  w.field(sm20_field("Ldc", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Cctl& op, InstructionBits* out) const {
  constexpr const char* kG = "if matches!(mem_space, Global(_))";
  constexpr const char* kS = "otherwise";
  static_assert(sm20_value("CCtl", kA, "op", "Qry1") == uint32_t(Sm20CctlOp::Qry1) && sm20_value("CCtl", kA, "op", "PF1") == uint32_t(Sm20CctlOp::Pf1) &&
                sm20_value("CCtl", kA, "op", "PF1_5") == uint32_t(Sm20CctlOp::Pf1_5) && sm20_value("CCtl", kA, "op", "PF2") == uint32_t(Sm20CctlOp::Pf2) &&
                sm20_value("CCtl", kA, "op", "WB") == uint32_t(Sm20CctlOp::Wb) && sm20_value("CCtl", kA, "op", "IV") == uint32_t(Sm20CctlOp::Iv) &&
                sm20_value("CCtl", kA, "op", "IVAll") == uint32_t(Sm20CctlOp::IvAll) && sm20_value("CCtl", kA, "op", "RS") == uint32_t(Sm20CctlOp::Rs) &&
                sm20_value("CCtl", kA, "op", "WBAll") == uint32_t(Sm20CctlOp::WbAll) && sm20_value("CCtl", kA, "op", "RSLB") == uint32_t(Sm20CctlOp::Rslb));
  // The NAK row names the opcode "op"; the codegen CCTL words give it: global 0x26 (word 1 0x98000000), shared 0x34 (0xd0000000), with the
  // 64-bit address bit at 58.
  constexpr uint32_t kGlobalOpcode = sm20_codegen_opcode("CCTL", "if src0.getFile() == FILE_MEMORY_GLOBAL", "63:32");
  constexpr uint32_t kSharedOpcode = sm20_codegen_opcode("CCTL", "otherwise", "63:32");
  constexpr BitRange kA64{static_cast<uint8_t>(sm20_codegen_row("CCTL", "if uses64bitAddress(i)", "58").lo), 1};
  static_assert(sm70_detail::equal(sm20_row("CCtl", kA, "**opcode").field, "**opcode op**") && kA64.lo == 58 &&
                sm20_field("CCtl", kA, "addr").lo == kSrc0 && sm20_field("CCtl", kG, "addr_offset / 4").width == 30 &&
                sm20_field("CCtl", kS, "addr_offset / 4").width == 22);
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.op) <= static_cast<uint32_t>(Sm20CctlOp::Rslb) && (op.address.offset & 3) == 0, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  switch (op.space) {
    case Sm70MemSpace::Global:
      w.opcode(sm20_unit("CCtl", kA), kGlobalOpcode);
      address(w, kA64, op.address);
      w.signed_field(sm20_field("CCtl", kG, "addr_offset / 4"), op.address.offset / 4);
      break;
    case Sm70MemSpace::Shared:
      w.opcode(sm20_unit("CCtl", kA), kSharedOpcode);
      address(w, BitRange{}, op.address);
      w.signed_field(sm20_field("CCtl", kS, "addr_offset / 4"), op.address.offset / 4);
      break;
    default:
      w.fail(Sm70Status::BadOperand);   // no local-memory cache control
      break;
  }
  w.field(sm20_field("CCtl", kA, "op"), static_cast<uint32_t>(op.op));
  w.gpr(sm20_field("CCtl", kA, "unused").lo, Sm70Src::zero());
  w.field(sm20_field("CCtl", kA, "0"), sm20_literal("CCtl", kA, "27:26"));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20MemBar& op, InstructionBits* out) const {
  static_assert(sm20_value("MemBar", kA, "scope", "CTA") == uint32_t(Sm70MemScope::Cta) && sm20_value("MemBar", kA, "scope", "GPU") == uint32_t(Sm70MemScope::Gpu) &&
                sm20_value("MemBar", kA, "scope", "System") == uint32_t(Sm70MemScope::System));
  static_assert(sm20_codegen_opcode("MEMBAR", kA, "63:32") == sm20_opcode("MemBar", kA) &&
                sm20_codegen_word("MEMBAR", "MEMBAR_SCOPE(subOp) is MEMBAR_GL", "31:0") >> 5 == uint32_t(Sm70MemScope::Gpu));
  Writer w(generation_, op.guard);
  w.require(static_cast<uint32_t>(op.scope) <= 2, Sm70Status::OutOfRange);
  w.opcode(sm20_unit("MemBar", kA), sm20_opcode("MemBar", kA));
  w.field(sm20_field("MemBar", kA, "scope"), static_cast<uint32_t>(op.scope));
  return w.finish(out);
}

// --- attributes, interpolation, system values ----------------------------------------------------------------------------------------------

Sm20Status Sm20Encoder::encode(const Sm20AL2P& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm20_unit("AL2P", kA), sm20_opcode("AL2P", kA));
  w.dst(sm20_field("AL2P", kA, "dst").lo, op.dst);
  w.gpr(sm20_field("AL2P", kA, "offset").lo, op.offset);
  w.field(sm20_field("AL2P", kA, "comps.ilog2()"), op.comps >= 4 ? 2u : op.comps >= 2 ? 1u : 0u);
  w.flag(sm20_field("AL2P", kA, "output"), op.output);
  w.field(sm20_field("AL2P", kA, "addr"), op.addr);   // 11 bits: refused above
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20ALd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.vertex) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm20_unit("ALd", kA), sm20_opcode("ALd", kA));
  w.dst_vec(sm20_field("ALd", kA, "dst").lo, op.dst, op.comps);
  w.gpr(sm20_field("ALd", kA, "offset").lo, op.offset);
  w.gpr(sm20_field("ALd", kA, "vtx").lo, op.vertex);
  w.field(sm20_field("ALd", kA, "comps - 1"), op.comps - 1u);
  w.flag(sm20_field("ALd", kA, "patch"), op.patch);
  w.flag(sm20_field("ALd", kA, "output"), op.output);
  w.field(sm20_field("ALd", kA, "addr"), op.addr);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20ASt& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.data) && is_reg(op.vertex) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(op.comps >= 1 && op.comps <= 4 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm20_unit("ASt", kA), sm20_opcode("ASt", kA));
  w.gpr_vec(sm20_field("ASt", kA, "data").lo, op.data, op.comps);
  w.gpr(sm20_field("ASt", kA, "offset").lo, op.offset);
  w.gpr(sm20_field("ASt", kA, "vtx").lo, op.vertex);
  w.field(sm20_field("ASt", kA, "comps - 1"), op.comps - 1u);
  w.flag(sm20_field("ASt", kA, "patch"), op.patch);
  w.field(sm20_field("ASt", kA, "addr"), op.addr);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Ipa& op, InstructionBits* out) const {
  static_assert(sm20_value("Ipa", kA, "freq", "Pass") == uint32_t(Sm50IpaFreq::Pass) && sm20_value("Ipa", kA, "freq", "PassMulW") == uint32_t(Sm50IpaFreq::PassMulW) &&
                sm20_value("Ipa", kA, "freq", "Constant") == uint32_t(Sm50IpaFreq::Constant) && sm20_value("Ipa", kA, "freq", "State") == uint32_t(Sm50IpaFreq::State));
  static_assert(sm20_value("Ipa", kA, "loc", "Default") == uint32_t(Sm70IpaLoc::Default) && sm20_value("Ipa", kA, "loc", "Centroid") == uint32_t(Sm70IpaLoc::Centroid) &&
                sm20_value("Ipa", kA, "loc", "Offset") == uint32_t(Sm70IpaLoc::Offset));
  // codegen INTERP: the index register at 25:20 (where NAK writes RZ) and saturation at 5 (where NAK writes false).
  constexpr BitRange kIndex = sm20_field("Ipa", kA, "0: GPR");
  constexpr BitRange kSat = sm20_field("Ipa", kA, "false");
  static_assert(kIndex.lo == kSrc0 && sm20_codegen_row("INTERP", "if encSize == 8; if saturate", "5").lo == kSat.lo);
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.index) && is_reg(op.inv_w) && is_reg(op.offset))) return w.finish(out);
  if (!w.require(static_cast<uint32_t>(op.loc) <= 2 && static_cast<uint32_t>(op.freq) <= 3 && (op.addr & 3) == 0, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  // The 1/w source only for PassMulW, the offset only for the Offset location: elsewhere both slots hold RZ (codegen writes 63 there).
  const bool wants_w = op.freq == Sm50IpaFreq::PassMulW, wants_offset = op.loc == Sm70IpaLoc::Offset;
  if (wants_w != (op.inv_w.kind == Sm70Src::Kind::Gpr) || wants_offset != (op.offset.kind == Sm70Src::Kind::Gpr)) [[unlikely]] {
    w.fail(Sm70Status::BadOperand);
    return w.finish(out);
  }
  w.opcode(sm20_unit("Ipa", kA), sm20_opcode("Ipa", kA));
  w.flag(kSat, op.saturate);
  w.field(sm20_field("Ipa", kA, "freq"), static_cast<uint32_t>(op.freq));
  w.field(sm20_field("Ipa", kA, "loc"), static_cast<uint32_t>(op.loc));
  w.dst(sm20_field("Ipa", kA, "dst").lo, op.dst);
  w.gpr(kIndex.lo, op.index);
  w.gpr(sm20_field("Ipa", kA, "inv_w").lo, op.inv_w);
  w.gpr(sm20_field("Ipa", kA, "offset").lo, op.offset);
  w.field(sm20_field("Ipa", kA, "addr"), op.addr);   // 10 bits: refused above
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20PixLd& op, InstructionBits* out) const {
  static_assert(sm20_value("PixLd", kA, "val", "CovMask") == uint32_t(Sm32PixVal::CovMask) &&
                sm20_value("PixLd", kA, "val", "Covered") == uint32_t(Sm32PixVal::Covered) &&
                sm20_value("PixLd", kA, "val", "Offset") == uint32_t(Sm32PixVal::Offset) &&
                sm20_value("PixLd", kA, "val", "CentroidOffset") == uint32_t(Sm32PixVal::CentroidOffset) &&
                sm20_value("PixLd", kA, "val", "MyIndex") == uint32_t(Sm32PixVal::MyIndex));
  Writer w(generation_, op.guard);
  const uint32_t val = static_cast<uint32_t>(op.val);
  // "other = not encodable": MsCount has no value on SM 2.x / 3.0.
  if (op.val == Sm32PixVal::MsCount) [[unlikely]] w.fail(Sm70Status::BadOperand);
  w.require(val <= 5, Sm70Status::OutOfRange);
  w.opcode(sm20_unit("PixLd", kA), sm20_opcode("PixLd", kA));
  w.field(sm20_field("PixLd", kA, "val"), val);
  w.dst(sm20_field("PixLd", kA, "dst").lo, op.dst);
  w.gpr(sm20_field("PixLd", kA, "0: GPR").lo, Sm70Src::zero());
  w.field(sm20_field_at("PixLd", kA, "33:26", "0"), sm20_literal("PixLd", kA, "33:26"));
  w.pred_dst(sm20_field("PixLd", kA, "unused"), kSm70True);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20S2R& op, InstructionBits* out) const {
  static_assert(sm20_field("S2R", kA, "idx").width == 10);
  Writer w(generation_, op.guard);
  w.opcode(sm20_unit("S2R", kA), sm20_opcode("S2R", kA));
  w.dst(sm20_field("S2R", kA, "dst").lo, op.dst);
  w.field(sm20_field("S2R", kA, "idx"), op.index);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Out& op, InstructionBits* out) const {
  static_assert(sm20_value("Out", kA, "out_type", "Emit") == uint32_t(Sm70OutType::Emit) &&
                sm20_value("Out", kA, "out_type", "Cut") == uint32_t(Sm70OutType::Cut) &&
                sm20_value("Out", kA, "out_type", "EmitThenCut") == uint32_t(Sm70OutType::EmitThenCut));
  Writer w(generation_, op.guard);
  const uint32_t type = static_cast<uint32_t>(op.type);
  if (!w.require(type >= 1 && type <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.handle))) return w.finish(out);
  if (!w.require(Writer::no_modifiers(op.stream), Sm70Status::BadModifier)) return w.finish(out);
  // handle in source 0, the stream in the variable slot (register, 20-bit immediate or c[]).
  w.form_a(sm20_form("Out", kA), &op.dst, op.handle, op.stream, nullptr);
  w.field(sm20_field("Out", kA, "out_type"), type);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20ViLd& op, InstructionBits* out) const {
  static_assert(sm20_field("ViLd", kA, "off").width == 16 && sm20_field("ViLd", kA, "idx").lo == kSrc0);
  Writer w(generation_, op.guard);
  if (!w.require(is_reg(op.index))) return w.finish(out);
  w.opcode(sm20_unit("ViLd", kA), sm20_opcode("ViLd", kA));
  w.dst(sm20_field("ViLd", kA, "dst").lo, op.dst);
  w.gpr(kSrc0, op.index);
  w.field(sm20_field("ViLd", kA, "off"), op.offset);
  return w.finish(out);
}

// --- the surface address helpers ----------------------------------------------------------------------------------------------------------

Sm20Status Sm20Encoder::encode(const Sm20SuClamp& op, InstructionBits* out) const {
  // The combined (mode, round) value: mode bases 0, 5 and 10 (stored in the descriptor, pitch-linear, block-linear) plus R1-R16 as 0-4.
  constexpr const char* kMode = "(mode, round)";
  static_assert(sm20_value("SuClamp", kA, kMode, "(StoredInDescriptor, R1)") == 0 && sm20_value("SuClamp", kA, kMode, "(StoredInDescriptor, R16)") == 4 &&
                sm20_value("SuClamp", kA, kMode, "(PitchLinear, R1)") == 5 && sm20_value("SuClamp", kA, kMode, "(PitchLinear, R8)") == 8 &&
                sm20_value("SuClamp", kA, kMode, "(BlockLinear, R1)") == 10 && sm20_value("SuClamp", kA, kMode, "(BlockLinear, R16)") == 14);
  constexpr uint32_t kBases[3] = {sm20_value("SuClamp", kA, kMode, "(StoredInDescriptor, R1)"), sm20_value("SuClamp", kA, kMode, "(PitchLinear, R1)"),
                                  sm20_value("SuClamp", kA, kMode, "(BlockLinear, R1)")};
  static_assert(uint32_t(Sm32SuClampMode::StoredInDescriptor) == 0 && uint32_t(Sm32SuClampMode::PitchLinear) == 1 &&
                uint32_t(Sm32SuClampMode::BlockLinear) == 2 && uint32_t(Sm32SuClampRound::R16) == 4);
  Writer w(generation_, op.guard);
  const uint32_t mode = static_cast<uint32_t>(op.mode), round = static_cast<uint32_t>(op.round);
  if (!w.require(mode <= 2 && round <= 4, Sm70Status::OutOfRange)) return w.finish(out);
  if (!Writer::no_modifiers(op.coords) || !Writer::no_modifiers(op.params)) [[unlikely]] w.fail(Sm70Status::BadModifier);
  w.form_a(sm20_form("SuClamp", kA), &op.dst, op.coords, op.params, nullptr);
  w.field(sm20_field("SuClamp", kA, kMode), kBases[mode] + round);
  w.flag(sm20_field("SuClamp", kA, "is_s32"), op.is_s32);
  w.flag(sm20_field("SuClamp", kA, "is_2d"), op.is_2d);
  w.field(sm20_field("SuClamp", kA, "imm"), op.imm);   // 6 bits: refused above 63
  w.pred_dst(sm20_field("SuClamp", kA, "out_of_bounds"), op.out_of_bounds);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20SuBfm& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1) || !Writer::no_modifiers(op.src2)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  w.form_a(sm20_form("SuBfm", kA), &op.dst, op.src0, op.src1, &op.src2);
  w.flag(sm20_field("SuBfm", kA, "is_3d"), op.is_3d);
  w.pred_dst(sm20_field("SuBfm", kA, "pdst"), op.pdst);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20SuEau& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.off) || !Writer::no_modifiers(op.bit_field) || !Writer::no_modifiers(op.addr)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  // addr is a register (54:49), never the constant-buffer operand.
  if (!w.require(Writer::is_reg(op.addr))) return w.finish(out);
  w.form_a(sm20_form("SuEau", kA), &op.dst, op.off, op.bit_field, &op.addr);
  return w.finish(out);
}

namespace {
// IMADSP's source types: the sign bit and the unsigned part's value per source (the table's selectors; "not encodable" refused).
constexpr const char* kExplicit = "mode is Explicit([src0, src1, src2])";
constexpr bool madsp_signed(Sm32MadSpType t) { return static_cast<uint32_t>(t) >= static_cast<uint32_t>(Sm32MadSpType::S32); }
constexpr Sm32MadSpType madsp_unsigned(Sm32MadSpType t) {
  return static_cast<Sm32MadSpType>(static_cast<uint32_t>(t) & 3);   // S32 -> U32, S24 -> U24, S16Hi -> U16Hi, S16Lo -> U16Lo
}
constexpr uint32_t kNotEncodable = 0xff;
uint32_t madsp_src0(Sm32MadSpType u) {
  switch (u) {
    case Sm32MadSpType::U32: return sm20_value("IMadSp", kExplicit, "src0.unsigned()", "U32");
    case Sm32MadSpType::U24: return sm20_value("IMadSp", kExplicit, "src0.unsigned()", "U24");
    case Sm32MadSpType::U16Lo: return sm20_value("IMadSp", kExplicit, "src0.unsigned()", "U16Lo");
    case Sm32MadSpType::U16Hi: return sm20_value("IMadSp", kExplicit, "src0.unsigned()", "U16Hi");
    default: break;
  }
  return kNotEncodable;
}
uint32_t madsp_src1(Sm32MadSpType u) {
  switch (u) {
    case Sm32MadSpType::U24: return sm20_value("IMadSp", kExplicit, "src1.unsigned()", "U24");
    case Sm32MadSpType::U16Lo: return sm20_value("IMadSp", kExplicit, "src1.unsigned()", "U16Lo");
    default: break;
  }
  return kNotEncodable;
}
uint32_t madsp_src2(Sm32MadSpType u) {
  static_assert(sm20_not_encodable("IMadSp", kExplicit, "src2.unsigned()", "U16Hi"));
  switch (u) {
    case Sm32MadSpType::U32: return sm20_value("IMadSp", kExplicit, "src2.unsigned()", "U32");
    case Sm32MadSpType::U24: return sm20_value("IMadSp", kExplicit, "src2.unsigned()", "U24");
    case Sm32MadSpType::U16Lo: return sm20_value("IMadSp", kExplicit, "src2.unsigned()", "U16Lo");
    default: break;
  }
  return kNotEncodable;
}
}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20IMadSp& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!Writer::no_modifiers(op.src0) || !Writer::no_modifiers(op.src1) || !Writer::no_modifiers(op.src2)) [[unlikely]] {
    w.fail(Sm70Status::BadModifier);
  }
  w.form_a(sm20_form("IMadSp", kA), &op.dst, op.src0, op.src1, &op.src2);
  if (op.from_src1) {
    w.field(sm20_field("IMadSp", "mode is FromSrc1", "3"), sm20_literal("IMadSp", "mode is FromSrc1", "56:55"));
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
  w.flag(sm20_field("IMadSp", kExplicit, "src1.sign()"), madsp_signed(op.type1));
  w.field(sm20_field("IMadSp", kExplicit, "src1.unsigned()"), t1);
  w.flag(sm20_field("IMadSp", kExplicit, "src0.sign()"), madsp_signed(op.type0));
  w.field(sm20_field("IMadSp", kExplicit, "src0.unsigned()"), t0);
  w.field(sm20_field("IMadSp", kExplicit, "src2.unsigned()"), t2);
  return w.finish(out);
}

namespace {
// SULDGA / SUSTGA's format operand: a register at 31:26 (bit 53 clear) or a constant-buffer word (offset / 4 at 39:26, buffer at 44:40,
// bit 53 set). The c[] rows read "always" in the document (their condition is lost), but they contradict the register rows' bit 53, so
// they are the c[] form's.
constexpr const char* kFormatReg = "format is GPR or RZ";
template <const char* kName>
void surface_format(Writer& w, const Generation& generation, const Sm70Src& format) {
  static_assert(sm20_field(kName, kFormatReg, "format").lo == kSrc1 && sm20_field(kName, kA, "cb.offset >> 2").width == 14 &&
                sm20_field(kName, kA, "idx").width == 5 && sm20_field(kName, kA, "true").lo == sm20_field(kName, kFormatReg, "false").lo);
  if (!Writer::no_modifiers(format)) [[unlikely]] return w.fail(Sm70Status::BadModifier);
  if (Writer::is_reg(format)) {
    w.gpr(sm20_field(kName, kFormatReg, "format").lo, format);
    w.flag(sm20_field(kName, kFormatReg, "false"), false);
    return;
  }
  if (format.kind != Sm70Src::Kind::CBuf) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  if ((format.cb_offset & 3) != 0 || format.cb_index >= constant_buffer_count(generation)) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.field(sm20_field(kName, kA, "cb.offset >> 2"), format.cb_offset >> 2);
  w.field(sm20_field(kName, kA, "idx"), format.cb_index);
  w.flag(sm20_field(kName, kA, "true"), true);
}
constexpr char kSuLdGa[] = "SuLdGa";
constexpr char kSuStGa[] = "SuStGa";
}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20SuLdGa& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(type_ok(op.type) && static_cast<uint32_t>(op.offset_mode) <= 3 && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  if (!w.require(is_reg(op.addr))) return w.finish(out);
  w.opcode(sm20_unit("SuLdGa", kA), sm20_opcode("SuLdGa", kA));
  w.field(sm20_field("SuLdGa", kA, "set_mem_type"), static_cast<uint32_t>(op.type));
  w.field(sm20_field("SuLdGa", kA, "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
  w.dst_vec(sm20_field("SuLdGa", kA, "dst").lo, op.dst, type_registers(op.type));
  w.gpr_vec(sm20_field("SuLdGa", kA, "addr").lo, op.addr, 2);   // the address pair from SUEAU
  surface_format<kSuLdGa>(w, generation_, op.format);
  w.field(sm20_field("SuLdGa", kA, "set_su_ga_offset_mode"), static_cast<uint32_t>(op.offset_mode));
  w.field(sm20_field("SuLdGa", kA, "0"), sm20_literal("SuLdGa", kA, "48:47"));
  w.pred_src(sm20_field("SuLdGa", kA, "out_of_bounds: predicate"), sm20_field("SuLdGa", kA, "out_of_bounds: invert"), op.out_of_bounds);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20SuStGa& op, InstructionBits* out) const {
  constexpr const char* kBinary = "image_access is Binary(mem_type)";
  constexpr const char* kFormatted = "image_access is Formatted(channel_mask)";
  static_assert(sm20_field("SuStGa", kBinary, "0").lo == sm20_field("SuStGa", kFormatted, "channel_mask").lo);
  constexpr uint8_t kMaskRegisters[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.offset_mode) <= 3 && static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  const Sm70ImageAccess& a = op.access;
  const bool mask_ok = a.channel_mask == 0x1 || a.channel_mask == 0x3 || a.channel_mask == 0xf;
  if (!w.require(a.formatted ? mask_ok : type_ok(a.type), Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.addr) && is_reg(op.data))) return w.finish(out);
  w.opcode(sm20_unit("SuStGa", kA), sm20_opcode("SuStGa", kA));
  if (a.formatted) {
    w.field(sm20_field("SuStGa", kFormatted, "channel_mask"), a.channel_mask);
  } else {
    w.field(sm20_field("SuStGa", kBinary, "set_mem_type"), static_cast<uint32_t>(a.type));
    w.field(sm20_field("SuStGa", kBinary, "0"), sm20_literal("SuStGa", kBinary, "57:54"));
  }
  w.field(sm20_field("SuStGa", kA, "set_st_cache_op"), static_cast<uint32_t>(op.cache));
  w.gpr_vec(sm20_field("SuStGa", kA, "data").lo, op.data, a.formatted ? kMaskRegisters[a.channel_mask] : type_registers(a.type));
  w.gpr_vec(sm20_field("SuStGa", kA, "addr").lo, op.addr, 2);
  surface_format<kSuStGa>(w, generation_, op.format);
  w.field(sm20_field("SuStGa", kA, "set_su_ga_offset_mode"), static_cast<uint32_t>(op.offset_mode));
  w.field(sm20_field("SuStGa", kA, "0"), sm20_literal("SuStGa", kA, "48:47"));
  w.pred_src(sm20_field("SuStGa", kA, "out_of_bounds: predicate"), sm20_field("SuStGa", kA, "out_of_bounds: invert"), op.out_of_bounds);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
