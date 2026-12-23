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

// The Midgard bundle encoding (MaliIsaMidgardBundle.hpp), MaliShaderIsa.md sections 4 and 7.
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa::midgard {

namespace {

using bits::field;
using bits::insert;
using bits::ones;

// A little-endian bit stream over a byte buffer of at most 64 bytes (one bundle).
class BitStream {
 public:
  explicit BitStream(ArrayView<uint8_t> bytes) : bytes_(bytes) {}
  void put(uint64_t value, uint32_t width) {
    for (uint32_t i = 0; i < width; ++i, ++pos_) {
      const uint8_t mask = static_cast<uint8_t>(1u << (pos_ & 7));
      uint8_t& b = bytes_[pos_ >> 3];
      b = static_cast<uint8_t>(((value >> i) & 1) ? (b | mask) : (b & ~mask));
    }
  }
  uint32_t position() const { return pos_; }

 private:
  ArrayView<uint8_t> bytes_;
  uint32_t pos_ = 0;
};

class BitReader {
 public:
  explicit BitReader(ArrayView<const uint8_t> bytes) : bytes_(bytes) {}
  uint64_t get(uint32_t width) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < width; ++i, ++pos_) v |= uint64_t{(bytes_[pos_ >> 3] >> (pos_ & 7)) & 1u} << i;
    return v;
  }
  uint32_t position() const { return pos_; }

 private:
  ArrayView<const uint8_t> bytes_;
  uint32_t pos_ = 0;
};

constexpr uint8_t kUnitBits[kAluUnits] = {unit::kVmul, unit::kSadd, unit::kVadd, unit::kSmul, unit::kVlut};
constexpr uint32_t kUnitEnable[kAluUnits] = {17, 19, 21, 23, 25};

bool alu_opcode_on(uint8_t op, uint8_t unit_mask) {
  const AluOpcode* a = find_alu(op);
  return a != nullptr && (a->units & unit_mask) != 0;
}

// Tags a bundle may start with, and next tags (which may also be the break tag).
bool start_tag(uint8_t tag) { return (tag >= 2 && tag <= 5) || tag >= 8; }
bool next_tag_ok(uint8_t tag) { return tag == kBreakTag || start_tag(tag); }

uint32_t halfwords(const AluBundle& b) {
  uint32_t n = 2;
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (b.present[u]) n += 1 + (is_vector_unit(u) ? 3 : 2);
  }
  if (b.has_branch) n += b.branch.extended ? 3 : 1;
  return n;
}

}  // namespace

uint8_t unit_bit(uint32_t u) { return u < kAluUnits ? kUnitBits[u] : 0; }

// ---- sources and bodies

Optional<uint16_t> pack_vector_source(const VectorSource& s) {
  if (s.mod > 3 || s.expand > 7) [[unlikely]] return {};
  return static_cast<uint16_t>(s.mod | s.expand << 2 | s.swizzle << 5);
}

VectorSource unpack_vector_source(uint16_t b) {
  return VectorSource{static_cast<uint8_t>(b & 3), static_cast<uint8_t>((b >> 2) & 7), static_cast<uint8_t>((b >> 5) & 0xFF)};
}

Optional<uint8_t> pack_scalar_source(const ScalarSource& s) {
  if (s.mod > 3 || s.component > 7 || (s.full && (s.component & 1) != 0)) [[unlikely]] return {};
  return static_cast<uint8_t>(s.mod | (s.full ? 4u : 0u) | s.component << 3);
}

Optional<ScalarSource> unpack_scalar_source(uint8_t b) {
  if (b > 63) [[unlikely]] return {};
  ScalarSource s{static_cast<uint8_t>(b & 3), (b & 4) != 0, static_cast<uint8_t>(b >> 3)};
  if (s.full && (s.component & 1) != 0) [[unlikely]] return {};
  return s;
}

Optional<uint16_t> pack_register_word(const RegisterWord& w) {
  if (w.src1_reg > 31 || w.src2_reg > 31 || w.out_reg > 31) [[unlikely]] return {};
  return static_cast<uint16_t>(w.src1_reg | w.src2_reg << 5 | w.out_reg << 10 | (w.src2_imm ? 0x8000u : 0u));
}

RegisterWord unpack_register_word(uint16_t b) {
  return RegisterWord{static_cast<uint8_t>(b & 31), static_cast<uint8_t>((b >> 5) & 31), static_cast<uint8_t>((b >> 10) & 31), (b & 0x8000) != 0};
}

Optional<uint64_t> pack_vector_alu(const VectorAlu& a, uint8_t unit_mask) {
  if (!alu_opcode_on(a.op, unit_mask) || (unit_mask & unit::kVector) == 0 || a.reg_mode > 3 || a.src1 > 0x1FFF || a.src2 > 0x1FFF || a.shrink_mode > 2 ||
      a.outmod > 3) [[unlikely]] {
    return {};
  }
  uint64_t v = 0;
  v = insert(v, 0, 8, a.op);
  v = insert(v, 8, 2, a.reg_mode);
  v = insert(v, 10, 13, a.src1);
  v = insert(v, 23, 13, a.src2);
  v = insert(v, 36, 2, a.shrink_mode);
  v = insert(v, 38, 2, a.outmod);
  v = insert(v, 40, 8, a.mask);
  return v;
}

Optional<VectorAlu> unpack_vector_alu(uint64_t b, uint8_t unit_mask) {
  if ((b >> 48) != 0) [[unlikely]] return {};
  VectorAlu a;
  a.op = static_cast<uint8_t>(field(b, 0, 8));
  a.reg_mode = static_cast<uint8_t>(field(b, 8, 2));
  a.src1 = static_cast<uint16_t>(field(b, 10, 13));
  a.src2 = static_cast<uint16_t>(field(b, 23, 13));
  a.shrink_mode = static_cast<uint8_t>(field(b, 36, 2));
  a.outmod = static_cast<uint8_t>(field(b, 38, 2));
  a.mask = static_cast<uint8_t>(field(b, 40, 8));
  if (!pack_vector_alu(a, unit_mask).has_value()) [[unlikely]] return {};
  return a;
}

Optional<uint32_t> pack_scalar_alu(const ScalarAlu& a, uint8_t unit_mask) {
  if (!alu_opcode_on(a.op, unit_mask) || (unit_mask & unit::kScalar) == 0 || !unpack_scalar_source(a.src1).has_value() || a.src2 > 0x7FF ||
      a.outmod > 3 || a.output_component > 7 || (a.output_full && (a.output_component & 1) != 0)) [[unlikely]] {
    return {};
  }
  uint64_t v = 0;
  v = insert(v, 0, 8, a.op);
  v = insert(v, 8, 6, a.src1);
  v = insert(v, 14, 11, a.src2);
  v = insert(v, 26, 2, a.outmod);
  v = insert(v, 28, 1, a.output_full);
  v = insert(v, 29, 3, a.output_component);
  return static_cast<uint32_t>(v);
}

Optional<ScalarAlu> unpack_scalar_alu(uint32_t b, uint8_t unit_mask) {
  if (field(b, 25, 1) != 0) [[unlikely]] return {};
  ScalarAlu a;
  a.op = static_cast<uint8_t>(field(b, 0, 8));
  a.src1 = static_cast<uint8_t>(field(b, 8, 6));
  a.src2 = static_cast<uint16_t>(field(b, 14, 11));
  a.outmod = static_cast<uint8_t>(field(b, 26, 2));
  a.output_full = field(b, 28, 1) != 0;
  a.output_component = static_cast<uint8_t>(field(b, 29, 3));
  if (!pack_scalar_alu(a, unit_mask).has_value()) [[unlikely]] return {};
  return a;
}

uint16_t vector_immediate(uint8_t src2_reg, uint16_t src2) {
  const uint32_t f = (src2 >> 2) & 0x7FF;
  return static_cast<uint16_t>((uint32_t{src2_reg} & 31) << 11 | (f & 7) << 8 | f >> 3);
}

void set_vector_immediate(uint16_t imm, uint8_t* src2_reg, uint16_t* src2) {
  *src2_reg = static_cast<uint8_t>(imm >> 11);
  *src2 = static_cast<uint16_t>((((imm >> 8) & 7u) | (imm & 0xFFu) << 3) << 2);
}

uint16_t scalar_immediate(uint8_t src2_reg, uint16_t src2) {
  const uint32_t f = src2 & 0x7FF;
  return static_cast<uint16_t>((uint32_t{src2_reg} & 31) << 11 | (f & 3) << 9 | (f & 4) << 6 | (f & 0x38) << 2 | f >> 6);
}

void set_scalar_immediate(uint16_t imm, uint8_t* src2_reg, uint16_t* src2) {
  *src2_reg = static_cast<uint8_t>(imm >> 11);
  *src2 = static_cast<uint16_t>(((imm >> 9) & 3u) | ((imm >> 8) & 1u) << 2 | ((imm >> 5) & 7u) << 3 | (imm & 31u) << 6);
}

// ---- branches

bool Branch::operator==(const Branch& o) const {
  return extended == o.extended && op == o.op && dest_tag == o.dest_tag && call_mode == o.call_mode && offset == o.offset && cond == o.cond;
}

Branch discard_branch(bool extended, uint8_t condition) {
  Branch b;
  b.extended = extended;
  b.op = branch_op::kDiscard;
  b.dest_tag = 0;
  b.offset = 2;
  b.cond = extended ? extended_condition(condition) : static_cast<uint16_t>(condition & 3u);
  return b;
}

Branch tile_wait_branch(uint8_t own_tag) {
  Branch b;
  b.op = branch_op::kTileWait;
  b.dest_tag = own_tag;
  b.offset = -1;
  b.cond = cond::kAlways;
  return b;
}

Branch writeout_branch(uint8_t own_tag, uint8_t condition) {
  Branch b;
  b.op = branch_op::kWriteout;
  b.dest_tag = own_tag;
  b.offset = -1;
  b.cond = static_cast<uint16_t>(condition & 3u);
  return b;
}

Optional<uint64_t> pack_branch(const Branch& b) {
  const bool op_ok = b.op == branch_op::kUnconditional || b.op == branch_op::kConditional || b.op == branch_op::kDiscard ||
                     b.op == branch_op::kTileWait || b.op == branch_op::kWriteout;
  if (!op_ok || b.dest_tag > 15 || b.call_mode == 0 || b.call_mode > 3) [[unlikely]] return {};
  if (b.op == branch_op::kDiscard ? (b.offset != 2 || b.dest_tag != 0) : !start_tag(b.dest_tag)) [[unlikely]] return {};
  uint64_t v = 0;
  v = insert(v, 0, 3, b.op);
  v = insert(v, 3, 4, b.dest_tag);
  if (b.extended) {
    if (!bits::fits_signed(b.offset, 23)) [[unlikely]] return {};
    v = insert(v, 7, 2, b.call_mode);
    v = insert(v, 9, 23, static_cast<uint64_t>(b.offset));
    v = insert(v, 32, 16, b.cond);
    return v;
  }
  if (!bits::fits_signed(b.offset, 7) || b.cond > 3) [[unlikely]] return {};
  if (b.op == branch_op::kUnconditional) {
    if (b.cond != cond::kAlways) [[unlikely]] return {};
    v = insert(v, 7, 2, b.call_mode);
    v = insert(v, 9, 7, static_cast<uint64_t>(b.offset));
    return v;
  }
  if (b.call_mode != call_mode::kJump) [[unlikely]] return {};
  v = insert(v, 7, 7, static_cast<uint64_t>(b.offset));
  v = insert(v, 14, 2, b.cond);
  return v;
}

Optional<Branch> unpack_branch(uint64_t v, bool extended) {
  Branch b;
  b.extended = extended;
  b.op = static_cast<uint8_t>(field(v, 0, 3));
  b.dest_tag = static_cast<uint8_t>(field(v, 3, 4));
  if (extended) {
    if ((v >> 48) != 0) [[unlikely]] return {};
    b.call_mode = static_cast<uint8_t>(field(v, 7, 2));
    b.offset = static_cast<int32_t>(bits::sign_extend(field(v, 9, 23), 23));
    b.cond = static_cast<uint16_t>(field(v, 32, 16));
  } else if (b.op == branch_op::kUnconditional) {
    if ((v >> 16) != 0) [[unlikely]] return {};
    b.call_mode = static_cast<uint8_t>(field(v, 7, 2));
    b.offset = static_cast<int32_t>(bits::sign_extend(field(v, 9, 7), 7));
    b.cond = cond::kAlways;
  } else {
    if ((v >> 16) != 0) [[unlikely]] return {};
    b.offset = static_cast<int32_t>(bits::sign_extend(field(v, 7, 7), 7));
    b.cond = static_cast<uint16_t>(field(v, 14, 2));
  }
  if (!pack_branch(b).has_value()) [[unlikely]] return {};
  return b;
}

// ---- ALU bundles

bool AluBundle::operator==(const AluBundle& o) const {
  if (next_tag != o.next_tag || writeout != o.writeout || has_branch != o.has_branch || has_constants != o.has_constants) return false;
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (present[u] != o.present[u]) return false;
    if (!present[u]) continue;
    if (!(regs[u] == o.regs[u])) return false;
    if (is_vector_unit(u) ? !(vector[u] == o.vector[u]) : !(scalar[u] == o.scalar[u])) return false;
  }
  if (has_branch && !(branch == o.branch)) return false;
  for (uint32_t i = 0; i < 4; ++i) {
    if (has_constants && constants[i] != o.constants[i]) return false;
  }
  return true;
}

Optional<uint32_t> alu_quadwords(const AluBundle& b) {
  const uint32_t q = (halfwords(b) + 7) / 8 + (b.has_constants ? 1 : 0);
  if (q > 4) [[unlikely]] return {};
  return q;
}

Optional<uint8_t> alu_tag(const AluBundle& b) {
  const Optional<uint32_t> q = alu_quadwords(b);
  if (!q.has_value()) [[unlikely]] return {};
  return static_cast<uint8_t>(8 + (q.value() - 1) + (b.writeout ? 4 : 0));
}

const char* bundle_error_name(BundleError error) {
  switch (error) {
    case BundleError::None: return "none";
    case BundleError::Truncated: return "truncated";
    case BundleError::BadTag: return "bad tag";
    case BundleError::BadControl: return "bad control word";
    case BundleError::BadWord: return "bad word";
    case BundleError::TooLarge: return "too large";
    case BundleError::Padding: return "padding";
    case BundleError::BadSize: return "bad size";
  }
  return "?";
}

BundleError pack_alu_bundle(const AluBundle& b, ArrayView<uint8_t> out, uint32_t* bytes) {
  const Optional<uint8_t> tag = alu_tag(b);
  if (!tag.has_value()) [[unlikely]] return BundleError::TooLarge;
  if (!next_tag_ok(b.next_tag)) [[unlikely]] return BundleError::BadTag;
  if (out.size() < kMaxBundleBytes) [[unlikely]] return BundleError::Truncated;
  const uint32_t q = alu_quadwords(b).value();
  out.first(q * kQuadwordBytes).fill(0);
  BitStream s(out.first(q * kQuadwordBytes));
  uint32_t control = tag.value() | uint32_t{b.next_tag} << 4;
  for (uint32_t u = 0; u < kAluUnits; ++u) control |= b.present[u] ? 1u << kUnitEnable[u] : 0u;
  if (b.has_branch) control |= 1u << (b.branch.extended ? 27 : 26);
  s.put(control, 32);
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (!b.present[u]) continue;
    const Optional<uint16_t> r = pack_register_word(b.regs[u]);
    if (!r.has_value()) [[unlikely]] return BundleError::BadWord;
    s.put(r.value(), 16);
  }
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (!b.present[u]) continue;
    if (is_vector_unit(u)) {
      const Optional<uint64_t> body = pack_vector_alu(b.vector[u], kUnitBits[u]);
      if (!body.has_value()) [[unlikely]] return BundleError::BadWord;
      s.put(body.value(), 48);
    } else {
      // A register source 2 has no bits above 5:0 of the field.
      if (!b.regs[u].src2_imm && (b.scalar[u].src2 > 63 || !unpack_scalar_source(static_cast<uint8_t>(b.scalar[u].src2)).has_value())) [[unlikely]] {
        return BundleError::BadWord;
      }
      const Optional<uint32_t> body = pack_scalar_alu(b.scalar[u], kUnitBits[u]);
      if (!body.has_value()) [[unlikely]] return BundleError::BadWord;
      s.put(body.value(), 32);
    }
  }
  if (b.has_branch) {
    const Optional<uint64_t> br = pack_branch(b.branch);
    if (!br.has_value()) [[unlikely]] return BundleError::BadWord;
    s.put(br.value(), b.branch.extended ? 48 : 16);
  }
  if (b.has_constants) {
    BitStream c(out.subview((q - 1) * kQuadwordBytes, kQuadwordBytes));
    for (uint32_t k : b.constants) c.put(k, 32);
  }
  *bytes = q * kQuadwordBytes;
  return BundleError::None;
}

BundleError unpack_alu_bundle(ArrayView<const uint8_t> in, AluBundle* out, uint32_t* bytes) {
  if (in.size() < kQuadwordBytes) [[unlikely]] return BundleError::Truncated;
  BitReader r(in);
  const uint32_t control = static_cast<uint32_t>(r.get(32));
  const uint8_t tag = control & 15;
  if (!is_alu_tag(tag)) [[unlikely]] return BundleError::BadTag;
  AluBundle b;
  b.next_tag = static_cast<uint8_t>((control >> 4) & 15);
  if (!next_tag_ok(b.next_tag)) [[unlikely]] return BundleError::BadTag;
  b.writeout = (tag & 4) != 0;
  uint32_t allowed = 0xFF | 1u << 26 | 1u << 27;
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    allowed |= 1u << kUnitEnable[u];
    b.present[u] = (control >> kUnitEnable[u]) & 1;
  }
  const bool compact = (control >> 26) & 1, extended = (control >> 27) & 1;
  if ((control & ~allowed) != 0 || (compact && extended)) [[unlikely]] return BundleError::BadControl;
  b.has_branch = compact || extended;
  b.branch.extended = extended;
  const uint32_t q = (tag & 3u) + 1;
  if (in.size() < q * kQuadwordBytes) [[unlikely]] return BundleError::Truncated;
  const uint32_t content = (halfwords(b) + 7) / 8;
  if (q != content && q != content + 1) [[unlikely]] return BundleError::BadSize;
  b.has_constants = q == content + 1;
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (b.present[u]) b.regs[u] = unpack_register_word(static_cast<uint16_t>(r.get(16)));
  }
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (!b.present[u]) continue;
    if (is_vector_unit(u)) {
      const Optional<VectorAlu> a = unpack_vector_alu(r.get(48), kUnitBits[u]);
      if (!a.has_value()) [[unlikely]] return BundleError::BadWord;
      b.vector[u] = a.value();
    } else {
      const Optional<ScalarAlu> a = unpack_scalar_alu(static_cast<uint32_t>(r.get(32)), kUnitBits[u]);
      if (!a.has_value()) [[unlikely]] return BundleError::BadWord;
      if (!b.regs[u].src2_imm && (a.value().src2 > 63 || !unpack_scalar_source(static_cast<uint8_t>(a.value().src2)).has_value())) [[unlikely]] {
        return BundleError::BadWord;
      }
      b.scalar[u] = a.value();
    }
  }
  if (b.has_branch) {
    const Optional<Branch> br = unpack_branch(r.get(extended ? 48 : 16), extended);
    if (!br.has_value()) [[unlikely]] return BundleError::BadWord;
    b.branch = br.value();
  }
  while (r.position() < content * 128) {
    if (r.get(1) != 0) [[unlikely]] return BundleError::Padding;
  }
  if (b.has_constants) {
    for (uint32_t& k : b.constants) k = static_cast<uint32_t>(r.get(32));
  }
  *out = b;
  *bytes = q * kQuadwordBytes;
  return BundleError::None;
}

// ---- load/store

bool LoadStoreWord::operator==(const LoadStoreWord& o) const {
  return op == o.op && reg == o.reg && mask == o.mask && swizzle == o.swizzle && arg_comp == o.arg_comp && arg_reg == o.arg_reg &&
         bitsize_toggle == o.bitsize_toggle && index_format == o.index_format && index_comp == o.index_comp && index_reg == o.index_reg &&
         index_shift == o.index_shift && signed_offset == o.signed_offset;
}

Optional<uint64_t> pack_load_store(const LoadStoreWord& w) {
  if (find_load_store(w.op) == nullptr || w.reg > 31 || w.mask > 15 || w.arg_comp > 3 || w.arg_reg > 7 || w.index_format > 3 || w.index_comp > 3 ||
      w.index_reg > 7 || w.index_shift > 15 || !bits::fits_signed(w.signed_offset, 18)) [[unlikely]] {
    return {};
  }
  uint64_t v = 0;
  v = insert(v, 0, 8, w.op);
  v = insert(v, 8, 5, w.reg);
  v = insert(v, 13, 4, w.mask);
  v = insert(v, 17, 8, w.swizzle);
  v = insert(v, 25, 2, w.arg_comp);
  v = insert(v, 27, 3, w.arg_reg);
  v = insert(v, 30, 1, w.bitsize_toggle);
  v = insert(v, 31, 2, w.index_format);
  v = insert(v, 33, 2, w.index_comp);
  v = insert(v, 35, 3, w.index_reg);
  v = insert(v, 38, 4, w.index_shift);
  v = insert(v, 42, 18, static_cast<uint64_t>(w.signed_offset));
  return v;
}

Optional<LoadStoreWord> unpack_load_store(uint64_t v) {
  if ((v >> 60) != 0) [[unlikely]] return {};
  LoadStoreWord w;
  w.op = static_cast<uint8_t>(field(v, 0, 8));
  w.reg = static_cast<uint8_t>(field(v, 8, 5));
  w.mask = static_cast<uint8_t>(field(v, 13, 4));
  w.swizzle = static_cast<uint8_t>(field(v, 17, 8));
  w.arg_comp = static_cast<uint8_t>(field(v, 25, 2));
  w.arg_reg = static_cast<uint8_t>(field(v, 27, 3));
  w.bitsize_toggle = field(v, 30, 1) != 0;
  w.index_format = static_cast<uint8_t>(field(v, 31, 2));
  w.index_comp = static_cast<uint8_t>(field(v, 33, 2));
  w.index_reg = static_cast<uint8_t>(field(v, 35, 3));
  w.index_shift = static_cast<uint8_t>(field(v, 38, 4));
  w.signed_offset = static_cast<int32_t>(bits::sign_extend(field(v, 42, 18), 18));
  if (!pack_load_store(w).has_value()) [[unlikely]] return {};
  return w;
}

bool set_memory_address(LoadStoreWord& w, const MemoryAddress& a) {
  if (!bits::fits_signed(a.offset, 18) || a.base_reg > 7 || a.base_comp > 3 || a.index_reg > 7 || a.index_comp > 3 || a.index_format < 1 ||
      a.index_format > 3 || a.index_shift > 15) [[unlikely]] {
    return false;
  }
  switch (a.base) {
    case MemoryBase::Register:
      w.arg_reg = a.base_reg;
      w.arg_comp = a.base_comp;
      w.bitsize_toggle = a.base_64;
      break;
    case MemoryBase::Global:
      w.arg_reg = arg_reg::kZero;
      w.arg_comp = 0;
      w.bitsize_toggle = true;
      break;
    case MemoryBase::Shared:
      w.arg_reg = arg_reg::kLocalStorage;
      w.arg_comp = 2;
      w.bitsize_toggle = true;
      break;
    case MemoryBase::Scratch:
      w.arg_reg = arg_reg::kPcSp;
      w.arg_comp = 2;
      w.bitsize_toggle = true;
      break;
  }
  w.index_reg = a.indexed ? a.index_reg : arg_reg::kZero;
  w.index_comp = a.indexed ? a.index_comp : 0;
  w.index_format = a.indexed ? a.index_format : 2;
  w.index_shift = a.indexed ? a.index_shift : 0;
  w.signed_offset = a.offset;
  return true;
}

Optional<MemoryAddress> memory_address(const LoadStoreWord& w) {
  MemoryAddress a;
  if (w.bitsize_toggle && w.arg_reg == arg_reg::kZero && w.arg_comp == 0) {
    a.base = MemoryBase::Global;
  } else if (w.bitsize_toggle && w.arg_reg == arg_reg::kLocalStorage && w.arg_comp == 2) {
    a.base = MemoryBase::Shared;
  } else if (w.bitsize_toggle && w.arg_reg == arg_reg::kPcSp && w.arg_comp == 2) {
    a.base = MemoryBase::Scratch;
  } else {
    if (w.arg_reg == arg_reg::kZero) [[unlikely]] return {};
    a.base = MemoryBase::Register;
    a.base_reg = w.arg_reg;
    a.base_comp = w.arg_comp;
    a.base_64 = w.bitsize_toggle;
  }
  a.indexed = w.index_reg != arg_reg::kZero;
  if (a.indexed) {
    if (w.index_format == 0) [[unlikely]] return {};
    a.index_reg = w.index_reg;
    a.index_comp = w.index_comp;
    a.index_format = w.index_format;
    a.index_shift = w.index_shift;
  }
  a.offset = w.signed_offset;
  return a;
}

bool set_ubo_address(LoadStoreWord& w, const UboAddress& a) {
  if (a.byte_offset >= (1u << 15) || a.index_reg > 7 || a.index_comp > 3) [[unlikely]] return false;
  w.signed_offset = static_cast<int32_t>(a.byte_offset << 2 | (a.immediate_index ? 1u : 0u));
  if (a.immediate_index) {
    w.arg_comp = a.index & 3;
    w.arg_reg = (a.index >> 2) & 7;
    w.bitsize_toggle = ((a.index >> 5) & 1) != 0;
    w.index_format = (a.index >> 6) & 3;
  } else {
    w.arg_reg = a.index_reg;
    w.arg_comp = a.index_comp;
  }
  return true;
}

UboAddress ubo_address(const LoadStoreWord& w) {
  UboAddress a;
  const uint32_t raw = static_cast<uint32_t>(w.signed_offset) & 0x3FFFF;
  a.immediate_index = (raw & 1) != 0;
  a.byte_offset = raw >> 2;
  if (a.immediate_index) {
    a.index = static_cast<uint8_t>(w.arg_comp | w.arg_reg << 2 | (w.bitsize_toggle ? 32u : 0u) | w.index_format << 6);
  } else {
    a.index_reg = w.arg_reg;
    a.index_comp = w.arg_comp;
  }
  return a;
}

bool VaryingParameters::operator==(const VaryingParameters& o) const {
  return modifier == o.modifier && flat == o.flat && perspective == o.perspective && centroid == o.centroid && sample == o.sample &&
         position_x == o.position_x && position_y == o.position_y;
}

Optional<uint32_t> pack_varying_parameters(const VaryingParameters& p) {
  if (p.modifier > 4 || p.position_x > 15 || p.position_y > 15) [[unlikely]] return {};
  return static_cast<uint32_t>(p.modifier | (p.flat ? 8u : 0u) | (p.perspective ? 16u : 0u) | (p.centroid ? 32u : 0u) | (p.sample ? 64u : 0u) |
                               uint32_t{p.position_x} << 9 | uint32_t{p.position_y} << 13);
}

Optional<VaryingParameters> unpack_varying_parameters(uint32_t b) {
  // Bit 7 is zero; bit 8 is not described (section 7.6): both refused.
  if ((b & 0x180) != 0 || (b >> 17) != 0 || (b & 7) > 4) [[unlikely]] return {};
  VaryingParameters p;
  p.modifier = static_cast<uint8_t>(b & 7);
  p.flat = (b & 8) != 0;
  p.perspective = (b & 16) != 0;
  p.centroid = (b & 32) != 0;
  p.sample = (b & 64) != 0;
  p.position_x = static_cast<uint8_t>((b >> 9) & 15);
  p.position_y = static_cast<uint8_t>((b >> 13) & 15);
  return p;
}

BundleError pack_load_store_bundle(const LoadStoreBundle& b, ArrayView<uint8_t> out) {
  if (out.size() < kQuadwordBytes) [[unlikely]] return BundleError::Truncated;
  if (!next_tag_ok(b.next_tag)) [[unlikely]] return BundleError::BadTag;
  const Optional<uint64_t> w0 = pack_load_store(b.words[0]), w1 = pack_load_store(b.words[1]);
  if (!w0.has_value() || !w1.has_value()) [[unlikely]] return BundleError::BadWord;
  BitStream s(out.first(kQuadwordBytes));
  s.put(kLoadStoreTag, 4);
  s.put(b.next_tag, 4);
  s.put(w0.value(), 60);
  s.put(w1.value(), 60);
  return BundleError::None;
}

BundleError unpack_load_store_bundle(ArrayView<const uint8_t> in, LoadStoreBundle* out) {
  if (in.size() < kQuadwordBytes) [[unlikely]] return BundleError::Truncated;
  BitReader r(in);
  if (r.get(4) != kLoadStoreTag) [[unlikely]] return BundleError::BadTag;
  LoadStoreBundle b;
  b.next_tag = static_cast<uint8_t>(r.get(4));
  if (!next_tag_ok(b.next_tag)) [[unlikely]] return BundleError::BadTag;
  for (LoadStoreWord& w : b.words) {
    const Optional<LoadStoreWord> d = unpack_load_store(r.get(60));
    if (!d.has_value()) [[unlikely]] return BundleError::BadWord;
    w = d.value();
  }
  *out = b;
  return BundleError::None;
}

// ---- texture

bool TextureWord::operator==(const TextureWord& o) const {
  return tag == o.tag && next_tag == o.next_tag && op == o.op && mode == o.mode && exec == o.exec && format == o.format &&
         sampler_register == o.sampler_register && texture_register == o.texture_register && lod_register == o.lod_register &&
         offset_register == o.offset_register && in_reg_full == o.in_reg_full && in_reg_select == o.in_reg_select && in_reg_upper == o.in_reg_upper &&
         in_reg_swizzle == o.in_reg_swizzle && unknown_35 == o.unknown_35 && out_full == o.out_full && sampler_type == o.sampler_type &&
         out_reg_select == o.out_reg_select && out_upper == o.out_upper && mask == o.mask && outmod == o.outmod && swizzle == o.swizzle &&
         out_of_order == o.out_of_order && unknown_60 == o.unknown_60 && offset == o.offset && bias == o.bias && bias_int == o.bias_int &&
         sampler_handle == o.sampler_handle && texture_handle == o.texture_handle;
}

uint8_t pack_register_selector(const RegisterSelector& s) {
  return static_cast<uint8_t>((s.full ? 1u : 0u) | (s.select ? 2u : 0u) | (s.upper ? 4u : 0u) | (s.component & 3u) << 3);
}

Optional<RegisterSelector> unpack_register_selector(uint8_t b) {
  if ((b >> 5) != 0) [[unlikely]] return {};
  return RegisterSelector{(b & 1) != 0, (b & 2) != 0, (b & 4) != 0, static_cast<uint8_t>((b >> 3) & 3)};
}

TextureWord barrier_word(uint8_t next_tag, uint8_t out_of_order) {
  TextureWord w;
  w.tag = 4;
  w.next_tag = next_tag;
  w.op = tex_op::kBarrier;
  w.mode = 0;
  w.exec = 3;   // bits 16 and 17: cont and last
  w.format = 0;
  w.in_reg_full = false;
  w.in_reg_swizzle = 0;
  w.out_full = false;
  w.sampler_type = 0;
  w.mask = 0;
  w.swizzle = 0;
  w.out_of_order = out_of_order;
  return w;
}

namespace {

bool texture_word_valid(const TextureWord& w) {
  if (w.tag < 2 || w.tag > 4 || !next_tag_ok(w.next_tag) || find_texture(w.op) == nullptr || w.out_of_order > 15 || w.unknown_35 > 3 ||
      w.offset > 0xFFF || w.mask > 15 || w.outmod > 3 || w.format > 3) {
    return false;
  }
  if (w.op == tex_op::kBarrier) {
    // The barrier word: only tag 4, the cont and last bits and out_of_order.
    TextureWord expect = barrier_word(w.next_tag, w.out_of_order);
    return w == expect;
  }
  if (w.op == tex_op::kDerivative ? w.mode > 1 : !(w.mode == 1 || w.mode == 5 || w.mode == 6 || (w.mode >= 8 && w.mode <= 11))) return false;
  if (w.exec < 1 || w.exec > 3 || w.sampler_type < 1 || w.sampler_type > 3) return false;
  if (w.offset_register) {
    if ((w.offset >> 11) != 0) return false;   // bit 79 zero
  } else if (w.op != tex_op::kFetch) {
    // Filtered sampling: immediate offsets 0 to 7 only (the top bit of each 4-bit offset zero).
    if ((w.offset & 0x888) != 0) return false;
  }
  if (w.lod_register && (w.bias_int != 0 || !unpack_register_selector(w.bias).has_value())) return false;
  if (w.sampler_register && ((w.sampler_handle >> 8) != 0 || !unpack_register_selector(static_cast<uint8_t>(w.sampler_handle)).has_value())) return false;
  if (w.texture_register && ((w.texture_handle >> 8) != 0 || !unpack_register_selector(static_cast<uint8_t>(w.texture_handle)).has_value())) return false;
  return true;
}

}  // namespace

bool set_texel_offsets(TextureWord& w, int8_t x, int8_t y, int8_t z) {
  const int8_t low = w.op == tex_op::kFetch ? -8 : 0;
  const int8_t v[3] = {x, y, z};
  for (int8_t c : v) {
    if (c < low || c > 7) [[unlikely]] return false;
  }
  w.offset_register = false;
  w.offset = static_cast<uint16_t>((static_cast<uint8_t>(x) & 15u) | (static_cast<uint8_t>(y) & 15u) << 4 | (static_cast<uint8_t>(z) & 15u) << 8);
  return true;
}

BundleError pack_texture(const TextureWord& w, ArrayView<uint8_t> out) {
  if (out.size() < kQuadwordBytes) [[unlikely]] return BundleError::Truncated;
  if (!texture_word_valid(w)) [[unlikely]] return BundleError::BadWord;
  BitStream s(out.first(kQuadwordBytes));
  s.put(w.tag, 4);
  s.put(w.next_tag, 4);
  s.put(w.op, 4);
  s.put(w.mode, 4);
  s.put(w.exec, 2);
  s.put(w.format, 2);
  s.put(w.sampler_register, 1);
  s.put(w.texture_register, 1);
  s.put(w.lod_register, 1);
  s.put(w.offset_register, 1);
  s.put(w.in_reg_full, 1);
  s.put(w.in_reg_select, 1);
  s.put(w.in_reg_upper, 1);
  s.put(w.in_reg_swizzle, 8);
  s.put(w.unknown_35, 2);
  s.put(w.out_full, 1);
  s.put(w.sampler_type, 2);
  s.put(w.out_reg_select, 1);
  s.put(w.out_upper, 1);
  s.put(w.mask, 4);
  s.put(w.outmod, 2);
  s.put(w.swizzle, 8);
  s.put(w.out_of_order, 4);
  s.put(w.unknown_60, 8);
  s.put(w.offset, 12);
  s.put(w.bias, 8);
  s.put(static_cast<uint8_t>(w.bias_int), 8);
  s.put(w.sampler_handle, 16);
  s.put(w.texture_handle, 16);
  return BundleError::None;
}

BundleError unpack_texture(ArrayView<const uint8_t> in, TextureWord* out) {
  if (in.size() < kQuadwordBytes) [[unlikely]] return BundleError::Truncated;
  BitReader r(in);
  TextureWord w;
  w.tag = static_cast<uint8_t>(r.get(4));
  if (w.tag < 2 || w.tag > 4) [[unlikely]] return BundleError::BadTag;
  w.next_tag = static_cast<uint8_t>(r.get(4));
  w.op = static_cast<uint8_t>(r.get(4));
  w.mode = static_cast<uint8_t>(r.get(4));
  w.exec = static_cast<uint8_t>(r.get(2));
  w.format = static_cast<uint8_t>(r.get(2));
  w.sampler_register = r.get(1) != 0;
  w.texture_register = r.get(1) != 0;
  w.lod_register = r.get(1) != 0;
  w.offset_register = r.get(1) != 0;
  w.in_reg_full = r.get(1) != 0;
  w.in_reg_select = r.get(1) != 0;
  w.in_reg_upper = r.get(1) != 0;
  w.in_reg_swizzle = static_cast<uint8_t>(r.get(8));
  w.unknown_35 = static_cast<uint8_t>(r.get(2));
  w.out_full = r.get(1) != 0;
  w.sampler_type = static_cast<uint8_t>(r.get(2));
  w.out_reg_select = r.get(1) != 0;
  w.out_upper = r.get(1) != 0;
  w.mask = static_cast<uint8_t>(r.get(4));
  w.outmod = static_cast<uint8_t>(r.get(2));
  w.swizzle = static_cast<uint8_t>(r.get(8));
  w.out_of_order = static_cast<uint8_t>(r.get(4));
  w.unknown_60 = static_cast<uint8_t>(r.get(8));
  w.offset = static_cast<uint16_t>(r.get(12));
  w.bias = static_cast<uint8_t>(r.get(8));
  w.bias_int = static_cast<int8_t>(r.get(8));
  w.sampler_handle = static_cast<uint16_t>(r.get(16));
  w.texture_handle = static_cast<uint16_t>(r.get(16));
  if (!next_tag_ok(w.next_tag)) [[unlikely]] return BundleError::BadTag;
  if (!texture_word_valid(w)) [[unlikely]] return BundleError::BadWord;
  *out = w;
  return BundleError::None;
}

// ---- programs

Optional<uint8_t> bundle_tag(const Bundle& b) {
  switch (b.kind) {
    case BundleKind::Alu: return alu_tag(b.alu);
    case BundleKind::LoadStore: return kLoadStoreTag;
    case BundleKind::Texture: return b.texture.tag;
  }
  return {};
}

namespace {

BundleError pack_bundle(const Bundle& b, uint8_t next, ArrayView<uint8_t> out, uint32_t* bytes) {
  switch (b.kind) {
    case BundleKind::Alu: {
      AluBundle a = b.alu;
      a.next_tag = next;
      return pack_alu_bundle(a, out, bytes);
    }
    case BundleKind::LoadStore: {
      LoadStoreBundle l = b.load_store;
      l.next_tag = next;
      *bytes = kQuadwordBytes;
      return pack_load_store_bundle(l, out);
    }
    case BundleKind::Texture: {
      TextureWord t = b.texture;
      t.next_tag = next;
      *bytes = kQuadwordBytes;
      return pack_texture(t, out);
    }
  }
  return BundleError::BadTag;
}

uint8_t next_of(const Bundle& b) {
  switch (b.kind) {
    case BundleKind::Alu: return b.alu.next_tag;
    case BundleKind::LoadStore: return b.load_store.next_tag;
    case BundleKind::Texture: return b.texture.next_tag;
  }
  return 0;
}

}  // namespace

MidgardProgramResult layout_program(ArrayView<const Bundle> bundles, List<uint8_t>& out) {
  out.clear();
  MidgardProgramResult result;
  if (bundles.size() == 0) [[unlikely]] {
    result.status = MidgardProgramStatus::Empty;
    return result;
  }
  for (uint64_t i = 0; i < bundles.size(); ++i) {
    uint8_t next = kBreakTag;
    if (i + 1 < bundles.size()) {
      const Optional<uint8_t> t = bundle_tag(bundles[i + 1]);
      if (!t.has_value()) [[unlikely]] {
        result.status = MidgardProgramStatus::BadBundle;
        result.bundle = BundleError::TooLarge;
        result.offset = static_cast<uint32_t>(out.count());
        return result;
      }
      next = t.value();
    }
    uint8_t buffer[kMaxBundleBytes] = {};
    uint32_t bytes = 0;
    const BundleError e = pack_bundle(bundles[i], next, ArrayView<uint8_t>(buffer, kMaxBundleBytes), &bytes);
    if (e != BundleError::None) [[unlikely]] {
      result.status = MidgardProgramStatus::BadBundle;
      result.bundle = e;
      result.offset = static_cast<uint32_t>(out.count());
      return result;
    }
    if (i == 0) result.first_tag = bundle_tag(bundles[0]).value_or(0);
    if (!out.append(ArrayView<const uint8_t>(buffer, bytes))) [[unlikely]] {
      result.status = MidgardProgramStatus::OutOfMemory;
      return result;
    }
  }
  if (!out.resize(out.count() + kTrailingZeros)) [[unlikely]] result.status = MidgardProgramStatus::OutOfMemory;
  return result;
}

MidgardProgramResult decode_program(ArrayView<const uint8_t> bytes, List<Bundle>& out) {
  out.clear();
  MidgardProgramResult result;
  uint64_t offset = 0;
  uint8_t expected = 0;   // the tag the previous bundle announced (0: the first bundle)
  while (true) {
    if (offset + kQuadwordBytes > bytes.size()) [[unlikely]] {
      result.status = offset == 0 ? MidgardProgramStatus::Empty : MidgardProgramStatus::NoBreak;
      result.offset = static_cast<uint32_t>(offset);
      return result;
    }
    const ArrayView<const uint8_t> rest = bytes.subview(offset);
    const uint8_t tag = rest[0] & 15;
    if (expected != 0 && tag != expected) [[unlikely]] {
      result.status = MidgardProgramStatus::NextTagMismatch;
      result.offset = static_cast<uint32_t>(offset);
      return result;
    }
    Bundle b;
    uint32_t used = kQuadwordBytes;
    BundleError e = BundleError::None;
    if (is_alu_tag(tag)) {
      b.kind = BundleKind::Alu;
      e = unpack_alu_bundle(rest, &b.alu, &used);
    } else if (tag == kLoadStoreTag) {
      b.kind = BundleKind::LoadStore;
      e = unpack_load_store_bundle(rest, &b.load_store);
    } else if (tag >= 2 && tag <= 4) {
      b.kind = BundleKind::Texture;
      e = unpack_texture(rest, &b.texture);
    } else {
      e = BundleError::BadTag;
    }
    if (e != BundleError::None) [[unlikely]] {
      result.status = MidgardProgramStatus::BadBundle;
      result.bundle = e;
      result.offset = static_cast<uint32_t>(offset);
      return result;
    }
    if (offset == 0) result.first_tag = tag;
    if (!out.push_back(b)) [[unlikely]] {
      result.status = MidgardProgramStatus::OutOfMemory;
      return result;
    }
    offset += used;
    expected = next_of(b);
    if (expected == kBreakTag) break;
  }
  for (uint64_t i = offset; i < bytes.size(); ++i) {
    if (bytes[i] != 0) [[unlikely]] {
      result.status = MidgardProgramStatus::NonZeroTail;
      result.offset = static_cast<uint32_t>(i);
      return result;
    }
  }
  return result;
}

Optional<uint64_t> shader_pointer(uint64_t address, uint8_t first_tag) {
  if ((address & 15) != 0 || !start_tag(first_tag)) [[unlikely]] return {};
  return address | first_tag;
}

}  // namespace hardware::mali_isa::midgard
