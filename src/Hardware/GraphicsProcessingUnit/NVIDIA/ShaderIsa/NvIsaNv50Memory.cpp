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

// NV50 encoder: loads, stores, atomics, attribute fetch, interpolation, QUADOP and the texture instructions (ShaderIsa.Nv50Tesla.md LOAD,
// STORE, PFETCH, INTERP, QUADOP, ATOM, TEX, TXQ, TEXPREP and the LoadStoreSize helpers).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Writer.hpp"

namespace hardware::nv_isa {

using namespace nv50_detail;

namespace {

#define NV50_TRY(expr)                                         \
  do {                                                         \
    const Nv50Status status_ = (expr);                         \
    if (status_ != Nv50Status::Ok) [[unlikely]] return status_; \
  } while (0)

constexpr uint64_t kLong = uint64_t{1} << kLongBit;
constexpr uint64_t word64(uint32_t w0, uint32_t w1) { return uint64_t{w0} | (uint64_t{w1} << 32); }

Nv50Status done(const Nv50Instr& i, Writer& w, Nv50Encoded* out) {
  if (i.join) w.flag(kJoinBit, true);
  const Nv50Status s = finish(w);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  out->long_word = w.bits.low();
  out->layout.join = i.join;
  out->layout.predicated = !i.guard.is_always();
  return Nv50Status::Ok;
}

void areg_bits(Writer& w, uint32_t u) {
  w.field(26, 2, u & 3);
  w.flag(34, (u >> 2) != 0);
}

Nv50Status index_reg(const Encoding& e, uint8_t index) {
  if (index > register_files(e.generation()).address_registers) [[unlikely]] return Nv50Status::BadRegister;
  return Nv50Status::Ok;
}

// LoadStoreSizeLG (55:53): u8 0, s8 1, u16 2, s16 3, 64-bit 4, 128-bit 5, 32-bit 6.
bool size_lg(Nv50Type t, uint32_t* enc) {
  switch (t) {
    case Nv50Type::F32:
    case Nv50Type::S32:
    case Nv50Type::U32: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_F32 or TYPE_S32 or TYPE_U32"); return true;
    case Nv50Type::B128: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_B128"); return true;
    case Nv50Type::F64:
    case Nv50Type::S64:
    case Nv50Type::U64: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_F64 or TYPE_S64 or TYPE_U64"); return true;
    case Nv50Type::S16: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_S16"); return true;
    case Nv50Type::U16: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_U16"); return true;
    case Nv50Type::S8: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_S8"); return true;
    case Nv50Type::U8: *enc = nv50_enc("LoadStoreSizeLG (shared field helper)", "ty is TYPE_U8"); return true;
    default: return false;
  }
}
constexpr uint32_t kSizeLgBit = 21 + 32;   // "emitLoadStoreSizeLG(sType, 21 + 32)"

// LoadStoreSizeCS (47:46): u8 nothing, u16 46, s16 47, 32-bit 47:46.
bool size_cs(Nv50Type t, uint64_t* bits) {
  switch (t) {
    case Nv50Type::U8: *bits = 0; return true;
    case Nv50Type::U16: *bits = uint64_t{nv50_word("LoadStoreSizeCS (shared field helper)", "ty is TYPE_U16", "46", 1)} << 32; return true;
    case Nv50Type::S16: *bits = uint64_t{nv50_word("LoadStoreSizeCS (shared field helper)", "ty is TYPE_S16", "47", 1)} << 32; return true;
    case Nv50Type::F32:
    case Nv50Type::S32:
    case Nv50Type::U32:
      *bits = uint64_t{nv50_word("LoadStoreSizeCS (shared field helper)", "ty is TYPE_F32 or TYPE_S32 or TYPE_U32", "47:46", 1)} << 32;
      return true;
    default: return false;
  }
}

// srcAddr16: a 16-bit offset at bit 9; in elements (`size` bytes) when adjusted, with 16 - size/2 bits (16 for bytes, 15 for halves, 14 for
// words), else in bytes. The byte offset is -0x8000 to 0x7fff; a negative one is truncated to the field.
Nv50Status addr16(Writer& w, int32_t offset, uint32_t size, bool adjust) {
  if (offset < -0x8000 || offset > 0x7fff) [[unlikely]] return Nv50Status::OutOfRange;
  if (!adjust) {
    w.field(9, 16, static_cast<uint32_t>(offset) & 0xffffu);
    return Nv50Status::Ok;
  }
  if ((static_cast<uint32_t>(offset) & (size - 1)) != 0) [[unlikely]] return Nv50Status::OutOfRange;
  const uint32_t bits = 16 - size / 2;
  const int32_t elements = offset / static_cast<int32_t>(size);
  w.field(9, bits, static_cast<uint32_t>(elements) & ((1u << bits) - 1));
  return Nv50Status::Ok;
}

// The registers a load writes or a store reads: a 16-bit half (`half`), one register, an even pair (8 bytes) or a quad (16 bytes).
Nv50Status data_reg(const Nv50Operand& o, uint32_t bytes) {
  const uint32_t pair = bytes == 16 ? 4 : bytes == 8 ? 2 : 1;
  if (!Encoding::plain(o)) [[unlikely]] return Nv50Status::BadModifier;
  return Encoding::gpr(o, 7, pair);
}

// --- LD ----------------------------------------------------------------------------------------------------------------------------------

Nv50Status ld(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const Nv50Operand& a = i.src[0];
  const uint32_t bytes = type_bytes(i.stype == i.dtype ? i.dtype : Nv50Type::None);
  if (bytes == 0 || i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None || i.sat || i.carry_in) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (i.flags_write != i.locked) [[unlikely]] return Nv50Status::BadOperand;   // only LD.LOCK writes $c
  if (i.lanes > 0xf || i.lanes == 0) [[unlikely]] return Nv50Status::OutOfRange;
  if (i.locked && (a.file != Nv50File::Shared || bytes != 4)) [[unlikely]] return Nv50Status::BadOperand;
  if (i.lanes != 0xf && a.file != Nv50File::Input && !(a.file == Nv50File::Shared && !e.encoder().sm11())) [[unlikely]] {
    return Nv50Status::BadOperand;   // only the mov forms (a[], the G80 s[]) have a lane mask
  }
  NV50_TRY(index_reg(e, a.index));
  Writer w(64);
  const Nv50ProgramType type = e.type();
  switch (a.file) {
    case Nv50File::Input: {
      // a[] words (vertex, geometry): b32 only; p[] in geometry programs when indexed.
      if ((type != Nv50ProgramType::Vertex && type != Nv50ProgramType::Geometry) || bytes != 4) [[unlikely]] return Nv50Status::BadOperand;
      uint32_t w0 = 0;
      if (type == Nv50ProgramType::Geometry && a.index != 0) {
        w0 = nv50_word("LOAD", "sf is FILE_SHADER_INPUT; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0)", "31:0", 0);
      } else {
        w0 = a.index != 0 ? 0x00000001u : 0x10000001u;   // "src0.isIndirect(0) ? 0x00000001 : 0x10000001"
        static_assert(nv50_detail::hex_after(nv50_row("LOAD", "sf is FILE_SHADER_INPUT; otherwise", "31:0").field) == 0x00000001u);
      }
      const uint32_t w1 = nv50_word("LOAD", "sf is FILE_SHADER_INPUT", "63:32", 1) |
                          nv50_word("LOAD", "sf is FILE_SHADER_INPUT; if typeSizeof(dType) == 4", "58", 1);
      w.preset(word64(w0, w1));
      w.field(32 + 14, 4, i.lanes);   // "(lanes << 14)"
      if (a.offset < 0 || (a.offset & 3) != 0 || a.offset / 4 > 127) [[unlikely]] return Nv50Status::OutOfRange;
      w.field(9, 7, static_cast<uint32_t>(a.offset) / 4);   // FATTR / LATTR / LPRIM: 15:9 in words
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    case Nv50File::Shared: {
      if (type != Nv50ProgramType::Compute) [[unlikely]] return Nv50Status::BadOperand;
      uint64_t cs = 0;
      if (!size_cs(i.dtype, &cs)) [[unlikely]] return Nv50Status::BadOperand;
      if (e.encoder().sm11()) {
        uint64_t c = word64(nv50_word("LOAD", "sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84", "31:0", 0),
                            nv50_word("LOAD", "sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84", "63:32", 1)) |
                     cs;
        if (bytes == 4) c |= uint64_t{nv50_word("LOAD", "sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84; if typeSizeof(dType) == 4", "58", 1)} << 32;
        if (i.locked) {
          if (!e.encoder().sm12()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis: fmask SM12
          c |= uint64_t{nv50_word("LOAD", "sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84; if subOp == LOAD_LOCKED", "55", 1)} << 32;
        }
        w.preset(c);
        NV50_TRY(addr16(w, a.offset, bytes, true));
      } else {
        // G80: the codegen row ORs the size into the lane mask (47:46 inside 49:46); envydis decodes the G80 shared load as a MOV with a
        // [realls] source, the size at 15:14 and a 5-bit element offset at 13:9, which is what the unit writes.
        if (i.locked) [[unlikely]] return Nv50Status::WrongGeneration;
        const uint32_t w1 = nv50_word("LOAD", "sf is FILE_MEMORY_SHARED; otherwise", "63:32", 1) | (bytes == 4 ? 0x04000000u : 0);
        w.preset(word64(nv50_word("LOAD", "sf is FILE_MEMORY_SHARED; otherwise", "31:0", 0), w1));
        w.field(32 + 14, 4, i.lanes);
        w.field(14, 2, static_cast<uint32_t>(cs >> 46));
        if (a.offset < 0 || (static_cast<uint32_t>(a.offset) & (bytes - 1)) != 0 || static_cast<uint32_t>(a.offset) / bytes > 31) [[unlikely]] {
          return Nv50Status::OutOfRange;
        }
        w.field(9, 5, static_cast<uint32_t>(a.offset) / bytes);
      }
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    case Nv50File::Const: {
      uint64_t cs = 0;
      if (!size_cs(i.dtype, &cs) || a.buffer > 15) [[unlikely]] return Nv50Status::BadOperand;
      uint64_t c = word64(nv50_word("LOAD", "sf is FILE_MEMORY_CONST", "31:0", 0), nv50_word("LOAD", "sf is FILE_MEMORY_CONST", "63:32", 1)) | cs;
      if (bytes == 4) c |= uint64_t{nv50_word("LOAD", "sf is FILE_MEMORY_CONST; if typeSizeof(dType) == 4", "58", 1)} << 32;
      w.preset(c);
      w.field(32 + 22, 4, a.buffer);   // "(src0->reg.fileIndex << 22)"
      NV50_TRY(addr16(w, a.offset, bytes, true));
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    case Nv50File::Local: {
      uint32_t lg = 0;
      if (!size_lg(i.dtype, &lg)) [[unlikely]] return Nv50Status::BadOperand;
      w.preset(word64(nv50_word("LOAD", "sf is FILE_MEMORY_LOCAL", "31:0", 0), nv50_word("LOAD", "sf is FILE_MEMORY_LOCAL", "63:32", 1)));
      w.field(kSizeLgBit, 3, lg);
      NV50_TRY(addr16(w, a.offset, 1, false));
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    case Nv50File::Global: {
      uint32_t lg = 0;
      if (type != Nv50ProgramType::Compute || !size_lg(i.dtype, &lg) || a.buffer > 15 || a.offset != 0 || a.index != 0) [[unlikely]] {
        return Nv50Status::BadOperand;
      }
      w.preset(word64(nv50_word("LOAD", "sf is FILE_MEMORY_GLOBAL", "31:0", 0), nv50_word("LOAD", "sf is FILE_MEMORY_GLOBAL", "63:32", 1)));
      w.field(16, 4, a.buffer);   // "(src0->reg.fileIndex << 16)"
      w.field(kSizeLgBit, 3, lg);
      if (a.reg >= kDiscard) [[unlikely]] return Nv50Status::BadRegister;
      w.field(9, 7, a.reg);
      break;
    }
    default: return Nv50Status::BadOperand;
  }
  // The destination: a half for 1- and 2-byte c[] / s[] loads (envydis [csldreg]); a register, pair or quad otherwise.
  const bool local_global = a.file == Nv50File::Local || a.file == Nv50File::Global;
  NV50_TRY(data_reg(i.dst, local_global ? (bytes < 4 ? 4 : bytes) : bytes));
  w.field(kDstBit, 7, i.dst.reg);
  NV50_TRY(Encoding::flags_rd(i, w));
  NV50_TRY(Encoding::flags_wr(i, w));
  return done(i, w, out);
}

// --- ST ----------------------------------------------------------------------------------------------------------------------------------

Nv50Status st(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const Nv50Operand& a = i.dst;
  const Nv50Operand& data = i.src[0];
  const uint32_t bytes = type_bytes(i.stype == i.dtype ? i.dtype : Nv50Type::None);
  if (bytes == 0 || i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None || i.sat || i.carry_in || i.flags_write) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (i.locked && (a.file != Nv50File::Shared || bytes != 4)) [[unlikely]] return Nv50Status::BadOperand;
  if (i.lanes != 0xf) [[unlikely]] return Nv50Status::BadOperand;
  NV50_TRY(index_reg(e, a.index));
  const Nv50ProgramType type = e.type();
  Writer w(64);
  switch (a.file) {
    case Nv50File::Output: {
      if ((type != Nv50ProgramType::Vertex && type != Nv50ProgramType::Geometry) || bytes != 4) [[unlikely]] return Nv50Status::BadOperand;
      if (a.offset < 0 || (a.offset & 3) != 0 || a.offset / 4 >= (1 << 14)) [[unlikely]] return Nv50Status::OutOfRange;
      w.preset(word64(nv50_word("STORE", "f is FILE_SHADER_OUTPUT", "31:0", 0), nv50_word("STORE", "f is FILE_SHADER_OUTPUT", "63:32", 1)));
      w.field(9, 14, static_cast<uint32_t>(a.offset) >> 2);   // "((offset >> 2) << 9)" (envydis FOUT32 22:9)
      NV50_TRY(data_reg(data, 4));
      w.field(nv50_position("STORE", "f is FILE_SHADER_OUTPUT", "32 + 14", "register index of src1"), 7, data.reg);
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    case Nv50File::Global: {
      uint32_t lg = 0;
      if (type != Nv50ProgramType::Compute || !size_lg(i.dtype, &lg) || a.buffer > 15 || a.offset != 0 || a.index != 0) [[unlikely]] {
        return Nv50Status::BadOperand;
      }
      w.preset(word64(nv50_word("STORE", "f is FILE_MEMORY_GLOBAL", "31:0", 0), nv50_word("STORE", "f is FILE_MEMORY_GLOBAL", "63:32", 1)));
      w.field(16, 4, a.buffer);
      w.field(kSizeLgBit, 3, lg);
      NV50_TRY(data_reg(data, bytes < 4 ? 4 : bytes));
      w.field(nv50_position("STORE", "f is FILE_MEMORY_GLOBAL", "2+", "register index of src1"), 7, data.reg);
      if (a.reg >= kDiscard) [[unlikely]] return Nv50Status::BadRegister;
      w.field(9, 7, a.reg);
      break;
    }
    case Nv50File::Local: {
      uint32_t lg = 0;
      if (!size_lg(i.dtype, &lg)) [[unlikely]] return Nv50Status::BadOperand;
      w.preset(word64(nv50_word("STORE", "f is FILE_MEMORY_LOCAL", "31:0", 0), nv50_word("STORE", "f is FILE_MEMORY_LOCAL", "63:32", 1)));
      w.field(kSizeLgBit, 3, lg);
      NV50_TRY(data_reg(data, bytes < 4 ? 4 : bytes));
      w.field(nv50_position("STORE", "f is FILE_MEMORY_LOCAL", "2+", "register index of src1"), 7, data.reg);
      NV50_TRY(addr16(w, a.offset, 1, false));
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    case Nv50File::Shared: {
      if (type != Nv50ProgramType::Compute || (bytes != 1 && bytes != 2 && bytes != 4)) [[unlikely]] return Nv50Status::BadOperand;
      uint64_t c = word64(nv50_word("STORE", "f is FILE_MEMORY_SHARED", "31:0", 0), nv50_word("STORE", "f is FILE_MEMORY_SHARED", "63:32", 1));
      if (bytes == 1) c |= uint64_t{nv50_word("STORE", "f is FILE_MEMORY_SHARED; typeSizeof(dType) is 1", "54", 1)} << 32;
      if (bytes == 4) c |= uint64_t{nv50_word("STORE", "f is FILE_MEMORY_SHARED; typeSizeof(dType) is 4", "53, 58", 1)} << 32;
      if (i.locked) {
        if (!e.encoder().sm12()) [[unlikely]] return Nv50Status::WrongGeneration;
        c |= uint64_t{nv50_word("STORE", "f is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED", "55", 1)} << 32;
      }
      w.preset(c);
      // The offset in elements: bytes at 24:9, halves at 23:9, words at 22:9.
      if (a.offset < 0 || (static_cast<uint32_t>(a.offset) & (bytes - 1)) != 0) [[unlikely]] return Nv50Status::OutOfRange;
      const uint32_t bits = 16 - bytes / 2;
      if (static_cast<uint32_t>(a.offset) / bytes >= (1u << bits)) [[unlikely]] return Nv50Status::OutOfRange;
      w.field(9, bits, static_cast<uint32_t>(a.offset) / bytes);
      // b8 / b16 data from a 16-bit half (envydis [sstreg]: LHSRC3), b32 from a register.
      NV50_TRY(data_reg(data, bytes));
      w.field(nv50_position("STORE", "f is FILE_MEMORY_SHARED", "32 + 14", "register index of src1"), 7, data.reg);
      if (a.index != 0) areg_bits(w, a.index);
      break;
    }
    default: return Nv50Status::BadOperand;
  }
  NV50_TRY(Encoding::flags_rd(i, w));
  return done(i, w, out);
}

// --- PFETCH ------------------------------------------------------------------------------------------------------------------------------

Nv50Status pfetch(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (e.type() != Nv50ProgramType::Geometry) [[unlikely]] return Nv50Status::BadOperand;
  if (i.prim > 127 || i.flags_write || i.carry_in || i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  const uint8_t areg = register_files(e.generation()).address_registers;
  Writer w(64);
  if (i.dst.file == Nv50File::Address) {
    if (i.dst.reg < 1 || i.dst.reg > areg || i.src[0].file != Nv50File::None) [[unlikely]] return Nv50Status::BadRegister;
    w.preset(word64(nv50_word("PFETCH", "if def0.getFile() == FILE_ADDRESS", "31:0", 0), nv50_word("PFETCH", "if def0.getFile() == FILE_ADDRESS", "63:32", 1)));
    w.field(kDstBit, 3, i.dst.reg);   // "((DDATA(def0).id + 1) << 2)"
  } else {
    NV50_TRY(Encoding::gpr(i.dst, 7));
    if (i.src[0].file == Nv50File::Address) {
      if (i.src[0].reg < 1 || i.src[0].reg > areg) [[unlikely]] return Nv50Status::BadRegister;
      w.preset(word64(nv50_word("PFETCH", "else if srcExists(1)", "31:0", 0), nv50_word("PFETCH", "else if srcExists(1)", "63:32", 1)));
      areg_bits(w, i.src[0].reg);
    } else {
      if (i.src[0].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
      w.preset(word64(nv50_word("PFETCH", "otherwise", "31:0", 0), nv50_word("PFETCH", "otherwise", "63:32", 1)));
    }
    w.field(32 + 14, 4, 0xf);   // "(0xf << 14)": all lanes
    w.field(kDstBit, 7, i.dst.reg);
  }
  w.field(9, 7, i.prim);
  NV50_TRY(Encoding::flags_rd(i, w));
  return done(i, w, out);
}

// --- INTERP ------------------------------------------------------------------------------------------------------------------------------

Nv50Status interp(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const Nv50Operand& v = i.src[0];
  const bool persp = i.interp == Nv50InterpMode::Perspective, flat = i.interp == Nv50InterpMode::Flat;
  if (e.type() != Nv50ProgramType::Fragment || v.file != Nv50File::Input || i.dtype != Nv50Type::F32) [[unlikely]] return Nv50Status::BadOperand;
  if (i.sat || i.carry_in || i.flags_write || (flat && i.centroid) || i.src[2].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  if ((i.src[1].file != Nv50File::None) != persp || !Encoding::plain(v) || !Encoding::plain(i.src[1])) [[unlikely]] return Nv50Status::BadOperand;
  // srcAddr8: a word offset of at most 0x1fc, or exactly 0x3fc.
  if (v.offset < 0 || (v.offset & 3) != 0 || (v.offset > 0x1fc && v.offset != 0x3fc)) [[unlikely]] return Nv50Status::OutOfRange;
  NV50_TRY(index_reg(e, v.index));
  NV50_TRY(Encoding::gpr(i.dst, 7));
  if (persp) NV50_TRY(Encoding::gpr(i.src[1], 7));
  const uint32_t op = nv50_word("INTERP", "always", "31:0", 0);
  const uint32_t flat8 = nv50_bit("INTERP", "if encSize != 8 && getInterpMode() == NV50_IR_INTERP_FLAT", "8");
  const uint32_t persp25 = nv50_bit("INTERP", "otherwise; if op == OP_PINTERP", "25");
  const uint32_t centroid24 = nv50_bit("INTERP", "otherwise; if getSampleMode() == NV50_IR_INTERP_CENTROID", "24");
  const uint32_t addr = static_cast<uint32_t>(v.offset) / 4;
  // The long form: bits 25:24 of the short form move to 49:48, flat is 4 << 16 there ("word 1 = 4 << 16").
  static_assert(sm70_detail::equal(nv50_row("INTERP", "if encSize == 8; if getInterpMode() == NV50_IR_INTERP_FLAT", "63:32").field, "word 1 = 4 << 16"));
  Writer w(64);
  w.preset(word64(op | static_cast<uint32_t>(kLong), 0));
  w.flag(32 + 16, i.centroid);
  w.flag(32 + 17, persp);
  w.flag(32 + 18, flat);
  w.field(kDstBit, 7, i.dst.reg);
  w.field(16, 8, addr);
  if (persp) w.field(9, 7, i.src[1].reg);
  if (v.index != 0) areg_bits(w, v.index);
  NV50_TRY(Encoding::flags_rd(i, w));
  NV50_TRY(done(i, w, out));
  if (Encoding::unguarded(i) && !i.join && i.dst.reg <= 63 && (!persp || i.src[1].reg <= 63) && v.index <= 3) {
    Writer s(32);
    s.preset(op);
    s.flag(flat8, flat);
    s.flag(persp25, persp);
    s.flag(centroid24, i.centroid);
    s.field(kDstBit, 6, i.dst.reg);
    s.field(16, 8, addr);
    if (persp) s.field(9, 6, i.src[1].reg);
    s.field(26, 2, v.index);
    if (s.good()) {
      out->short_word = static_cast<uint32_t>(s.bits.low());
      out->layout.short_form = true;
    }
  }
  return Nv50Status::Ok;
}

// --- QUADOP ------------------------------------------------------------------------------------------------------------------------------

Nv50Status quadop(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.dtype != Nv50Type::F32 || i.quad_lane > 5 || i.sat || i.carry_in || i.src[2].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  for (const Nv50Operand& s : i.src) {
    if (!Encoding::plain(s)) [[unlikely]] return Nv50Status::BadModifier;
  }
  NV50_TRY(Encoding::gpr(i.src[0], 7));
  Writer w(64);
  w.preset(word64(nv50_word("QUADOP", "always", "31:0", 0) | static_cast<uint32_t>(kLong), nv50_word("QUADOP", "always", "63:32", 1)));
  w.field(16, 3, i.quad_lane);   // "(lane << 16)" (envydis [qs1] 18:16)
  w.field(nv50_position("QUADOP", "always", "20+", "quOp & 0x03"), 2, i.quad_ops & 3u);
  w.field(nv50_position("QUADOP", "always", "52+", "quOp & 0xfc") + 2, 6, i.quad_ops >> 2);
  NV50_TRY(Encoding::flags_rd(i, w));
  NV50_TRY(Encoding::flags_wr(i, w));
  NV50_TRY(e.dst(i.dst, w, 7));
  w.field(kSlot0, 7, i.src[0].reg);
  if (i.src[1].file == Nv50File::None) {
    w.field(kSlot2, 7, i.src[0].reg);   // "if !srcExists(1): 32 + 14 register index of src0"
  } else {
    NV50_TRY(Encoding::gpr(i.src[1], 7));
    w.field(kSlot2, 7, i.src[1].reg);
  }
  return done(i, w, out);
}

// --- ATOM / RED --------------------------------------------------------------------------------------------------------------------------

Nv50Status atom(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (!e.encoder().sm11()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis: fmask SM11
  const Nv50Operand& a = i.src[0];
  if (e.type() != Nv50ProgramType::Compute || a.file != Nv50File::Global || a.buffer > 15 || a.offset != 0 || a.index != 0) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (i.sat || i.carry_in || i.flags_write || i.dtype != i.stype) [[unlikely]] return Nv50Status::BadOperand;
  uint32_t sub = 0;
  bool types_ok = false;
  const Nv50Type t = i.dtype;
  const bool t32 = t == Nv50Type::U32 || t == Nv50Type::S32;
  switch (i.atom) {
    case Nv50AtomOp::Add: sub = nv50_enc("ATOM", "subOp is ATOM_ADD"); types_ok = t32 || t == Nv50Type::U64; break;
    case Nv50AtomOp::Exch: sub = nv50_enc("ATOM", "subOp is ATOM_EXCH"); types_ok = t == Nv50Type::U32 || t == Nv50Type::U64; break;
    case Nv50AtomOp::Cas: sub = nv50_enc("ATOM", "subOp is ATOM_CAS"); types_ok = t == Nv50Type::U32 || t == Nv50Type::U64; break;
    case Nv50AtomOp::Inc: sub = nv50_enc("ATOM", "subOp is ATOM_INC"); types_ok = t == Nv50Type::U32; break;
    case Nv50AtomOp::Dec: sub = nv50_enc("ATOM", "subOp is ATOM_DEC"); types_ok = t == Nv50Type::U32; break;
    case Nv50AtomOp::Max: sub = nv50_enc("ATOM", "subOp is ATOM_MAX"); types_ok = t32; break;
    case Nv50AtomOp::Min: sub = nv50_enc("ATOM", "subOp is ATOM_MIN"); types_ok = t32; break;
    case Nv50AtomOp::And: sub = nv50_enc("ATOM", "subOp is ATOM_AND"); types_ok = t == Nv50Type::U32; break;
    case Nv50AtomOp::Or: sub = nv50_enc("ATOM", "subOp is ATOM_OR"); types_ok = t == Nv50Type::U32; break;
    case Nv50AtomOp::Xor: sub = nv50_enc("ATOM", "subOp is ATOM_XOR"); types_ok = t == Nv50Type::U32; break;
  }
  if (!types_ok) [[unlikely]] return Nv50Status::BadOperand;
  const bool wide = t == Nv50Type::U64;
  if (wide && !e.encoder().sm12()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis [raadd] / [rab]: fmask SM12
  const bool returns = i.atom == Nv50AtomOp::Exch || i.atom == Nv50AtomOp::Cas || i.dst.file != Nv50File::None;
  const bool cas = i.atom == Nv50AtomOp::Cas;
  if ((i.src[2].file != Nv50File::None) != cas) [[unlikely]] return Nv50Status::BadOperand;
  const uint32_t pair = wide ? 2 : 1;
  // The type at 55:53: codegen's 0xc0c00000 is u32 (110); signed adds bit 53; the 64-bit forms are envydis' u64 / b64 (100).
  uint32_t w1 = nv50_word("ATOM", "always", "63:32", 1);
  if (wide) w1 = (w1 & ~0x00e00000u) | static_cast<uint32_t>(nv50_envydis_value("raadd", "`u64`") >> 32);
  Writer w(64);
  w.preset(word64(nv50_word("ATOM", "always", "31:0", 0), w1));
  w.field(32 + 2, 4, sub);   // "(subOp << 2)" (envydis [redm] / [atomm] 37:34)
  w.flag(nv50_bit("ATOM", "if isSignedType(dType)", "53"), is_signed(t));
  NV50_TRY(Encoding::flags_rd(i, w));
  if (a.reg >= kDiscard) [[unlikely]] return Nv50Status::BadRegister;
  w.field(9, 7, a.reg);   // "9+ register index of getIndirect(0, 0)"
  NV50_TRY(data_reg(i.src[1], wide ? 8 : 4));
  if (returns) {
    w.flag(nv50_bit("ATOM", "if subOp == ATOM_EXCH || subOp == ATOM_CAS || defExists(0)", "61"), true);
    NV50_TRY(e.dst(i.dst, w, 7, pair, false));
    w.field(kSlot1, 7, i.src[1].reg);
    w.field(nv50_position("ATOM", "if subOp == ATOM_EXCH || subOp == ATOM_CAS || defExists(0)", "23+", "src0->reg.fileIndex"), 4, a.buffer);
    if (cas) {
      NV50_TRY(data_reg(i.src[2], wide ? 8 : 4));
      w.field(kSlot2, 7, i.src[2].reg);
    }
  } else {
    w.field(nv50_position("ATOM", "otherwise", "2+", "register index of src1"), 7, i.src[1].reg);
    w.field(nv50_position("ATOM", "otherwise", "16+", "src0->reg.fileIndex"), 4, a.buffer);
  }
  return done(i, w, out);
}

// --- TEX / TXQ / TEXPREP -----------------------------------------------------------------------------------------------------------------

Nv50Status texture_common(const Encoding& e, const Nv50Instr& i, Writer& w, uint32_t coordinates) {
  if (i.sat || i.carry_in || i.flags_write || i.dst.file != Nv50File::Gpr || i.tex_mask == 0 || i.tex_mask > 0xf || i.sampler > 31) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  for (const Nv50Operand& s : i.src) {
    if (s.file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;   // the coordinates are the destination registers
  }
  const uint32_t written = static_cast<uint32_t>(__builtin_popcount(i.tex_mask));
  const uint32_t span = written > coordinates ? written : coordinates;
  if (i.dst.reg + span - 1 >= kDiscard) [[unlikely]] return Nv50Status::BadRegister;
  w.field(9, 8, i.texture);    // "9+ tex.r" (envydis TEX 16:9)
  w.field(17, 5, i.sampler);   // "17+ tex.s" (envydis SAMP 21:17)
  w.field(25, 2, i.tex_mask & 3u);        // "25+ tex.mask & 0x3"
  w.field(32 + 14, 2, i.tex_mask >> 2);   // "44+ tex.mask & 0xc": 47:46
  w.field(kDstBit, 7, i.dst.reg);
  (void)e;
  return Encoding::flags_rd(i, w);
}

Nv50Status tex(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.coordinates < 1 || i.coordinates > 4) [[unlikely]] return Nv50Status::OutOfRange;
  uint64_t c = word64(nv50_word("TEX", "always", "31:0", 0), nv50_word("TEX", "always", "63:32", 1));
  switch (i.tex_op) {
    case Nv50TexOp::Tex: break;
    case Nv50TexOp::Txb: c |= uint64_t{nv50_word("TEX", "op is OP_TXB", "63:32", 1)} << 32; break;
    case Nv50TexOp::Txl: c |= uint64_t{nv50_word("TEX", "op is OP_TXL", "63:32", 1)} << 32; break;
    case Nv50TexOp::Txf:
      if (i.cube) [[unlikely]] return Nv50Status::BadOperand;   // envydis: texfetch has no cube form
      c |= nv50_word("TEX", "op is OP_TXF", "24", 0);
      break;
    case Nv50TexOp::Txg:
      if (!e.encoder().d3d10_1()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis texgather: fmask D3D10_1
      c |= nv50_word("TEX", "op is OP_TXG", "24", 0) | (uint64_t{nv50_word("TEX", "op is OP_TXG", "63:32", 1)} << 32);
      break;
    case Nv50TexOp::Txlq:
      if (!e.encoder().d3d10_1()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis texquerylod: fmask D3D10_1
      if (i.use_offsets) [[unlikely]] return Nv50Status::BadOperand;
      c |= uint64_t{nv50_word("TEX", "op is OP_TXLQ", "63:32", 1)} << 32;
      break;
  }
  if (i.cube) {
    if (i.use_offsets) [[unlikely]] return Nv50Status::BadOperand;
    c |= nv50_word("TEX", "if tex.target.isCube()", "27", 0);
  }
  Writer w(64);
  w.preset(c);
  NV50_TRY(texture_common(e, i, w, i.coordinates));
  w.field(22, 2, i.coordinates - 1u);   // "22+ argc - 1"
  if (i.use_offsets) {
    for (const int8_t o : i.offsets) {
      if (o < -8 || o > 7) [[unlikely]] return Nv50Status::OutOfRange;
    }
    w.field(nv50_position("TEX", "else if tex.useOffsets", "56+", "tex.offset[0]"), 4, static_cast<uint32_t>(i.offsets[0]) & 0xfu);
    w.field(nv50_position("TEX", "else if tex.useOffsets", "52+", "tex.offset[1]"), 4, static_cast<uint32_t>(i.offsets[1]) & 0xfu);
    w.field(nv50_position("TEX", "else if tex.useOffsets", "48+", "tex.offset[2]"), 4, static_cast<uint32_t>(i.offsets[2]) & 0xfu);
  }
  w.flag(nv50_bit("TEX", "if tex.liveOnly", "34"), i.live_only);
  w.flag(nv50_bit("TEX", "if tex.derivAll", "35"), i.deriv_all);
  return done(i, w, out);
}

Nv50Status txq(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.cube || i.use_offsets || i.live_only || i.deriv_all) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  w.preset(word64(nv50_word("TXQ", "always", "31:0", 0), nv50_word("TXQ", "always", "63:32", 1)));
  NV50_TRY(texture_common(e, i, w, 1));   // the level of detail is read from the first destination register
  return done(i, w, out);
}

Nv50Status texprep(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (!e.encoder().d3d10_1()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis texprep: fmask D3D10_1
  if (!i.cube || i.use_offsets || i.live_only || i.deriv_all) [[unlikely]] return Nv50Status::BadOperand;   // a cube-map preparation
  Writer w(64);
  w.preset(word64(nv50_word("TEXPREP", "always", "31:0", 0), nv50_word("TEXPREP", "always", "63:32", 1)));
  w.field(22, 2, 3);   // "(3 << 22)": four coordinates
  NV50_TRY(texture_common(e, i, w, 4));
  return done(i, w, out);
}

}  // namespace

Nv50Status Nv50Encoder::encode_memory(const Nv50Instr& i, Nv50Encoded* out) const {
  const Encoding e(*this, type_, generation_);
  switch (i.op) {
    case Nv50Op::Ld: return ld(e, i, out);
    case Nv50Op::St: return st(e, i, out);
    case Nv50Op::PFetch: return pfetch(e, i, out);
    case Nv50Op::Interp: return interp(e, i, out);
    case Nv50Op::QuadOp: return quadop(e, i, out);
    case Nv50Op::Atom: return atom(e, i, out);
    case Nv50Op::Tex: return tex(e, i, out);
    case Nv50Op::Txq: return txq(e, i, out);
    case Nv50Op::TexPrep: return texprep(e, i, out);
    default: return Nv50Status::BadOperand;
  }
}

}  // namespace hardware::nv_isa
