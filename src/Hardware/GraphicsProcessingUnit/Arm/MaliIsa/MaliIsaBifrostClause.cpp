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

// The Bifrost clause layer (MaliIsaBifrostClause.hpp): header, register block, FAU index, tuples, the quadword formats and the embedded constants of
// docs/Hardware/Arm/MaliShaderIsa.md sections 8.2 to 8.6.
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostClause.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa::bifrost {

namespace {

using bits::field;
using bits::insert;
using bits::ones;

}  // namespace

// ---- header

Optional<uint64_t> pack_header(const ClauseHeader& h) {
  if (h.flush_to_zero > 3 || h.float_exceptions > 3 || h.flow_control > 7 || h.staging_register > 63 || h.dependency_slot > 7 ||
      h.message_type > 31 || h.next_message_type > 31) [[unlikely]] {
    return {};
  }
  uint64_t v = 0;
  v = insert(v, 5, 2, h.flush_to_zero);
  v = insert(v, 7, 1, h.suppress_inf);
  v = insert(v, 8, 1, h.suppress_nan);
  v = insert(v, 9, 2, h.float_exceptions);
  v = insert(v, 11, 3, h.flow_control);
  v = insert(v, 15, 1, h.terminate_discarded_threads);
  v = insert(v, 16, 1, h.next_clause_prefetch);
  v = insert(v, 17, 1, h.staging_barrier);
  v = insert(v, 18, 6, h.staging_register);
  v = insert(v, 24, 8, h.dependency_wait);
  v = insert(v, 32, 3, h.dependency_slot);
  v = insert(v, 35, 5, h.message_type);
  v = insert(v, 40, 5, h.next_message_type);
  return v;
}

Optional<ClauseHeader> unpack_header(uint64_t v) {
  if ((v & 0x1Fu) != 0 || field(v, 14, 1) != 0 || (v >> kHeaderBits) != 0) [[unlikely]] return {};
  ClauseHeader h;
  h.flush_to_zero = static_cast<uint8_t>(field(v, 5, 2));
  h.suppress_inf = field(v, 7, 1) != 0;
  h.suppress_nan = field(v, 8, 1) != 0;
  h.float_exceptions = static_cast<uint8_t>(field(v, 9, 2));
  h.flow_control = static_cast<uint8_t>(field(v, 11, 3));
  h.terminate_discarded_threads = field(v, 15, 1) != 0;
  h.next_clause_prefetch = field(v, 16, 1) != 0;
  h.staging_barrier = field(v, 17, 1) != 0;
  h.staging_register = static_cast<uint8_t>(field(v, 18, 6));
  h.dependency_wait = static_cast<uint8_t>(field(v, 24, 8));
  h.dependency_slot = static_cast<uint8_t>(field(v, 32, 3));
  h.message_type = static_cast<uint8_t>(field(v, 35, 5));
  h.next_message_type = static_cast<uint8_t>(field(v, 40, 5));
  return h;
}

// ---- register block

uint64_t pack_raw_block(const RawBlock& r) {
  uint64_t v = 0;
  v = insert(v, 0, 8, r.fau_idx);
  v = insert(v, 8, 6, r.reg3);
  v = insert(v, 14, 6, r.reg2);
  v = insert(v, 20, 5, r.reg0);
  v = insert(v, 25, 6, r.reg1);
  v = insert(v, 31, 4, r.ctrl);
  return v;
}

RawBlock unpack_raw_block(uint64_t v) {
  RawBlock r;
  r.fau_idx = static_cast<uint8_t>(field(v, 0, 8));
  r.reg3 = static_cast<uint8_t>(field(v, 8, 6));
  r.reg2 = static_cast<uint8_t>(field(v, 14, 6));
  r.reg0 = static_cast<uint8_t>(field(v, 20, 5));
  r.reg1 = static_cast<uint8_t>(field(v, 25, 6));
  r.ctrl = static_cast<uint8_t>(field(v, 31, 4));
  return r;
}

namespace {

constexpr SlotOp I = SlotOp::Idle, R = SlotOp::Read, W = SlotOp::Write, WL = SlotOp::WriteLow, WH = SlotOp::WriteHigh;

// The mode table of section 8.4, indexed by mode.
constexpr BlockMode kModes[32] = {
    {false, I, I, false},  {true, R, WL, true},   {true, R, WH, true},   {true, R, W, true},    {true, R, WL, false},  {true, R, WH, false},
    {true, R, W, false},   {true, WL, WL, false}, {true, WL, WH, false}, {true, WL, W, false},  {true, WH, WL, false}, {true, WH, WH, false},
    {true, WH, W, false},  {true, W, WL, false},  {true, W, WH, false},  {true, W, W, false},   {true, I, I, false},   {true, I, W, true},
    {true, I, WL, true},   {true, I, WH, true},   {true, R, I, false},   {true, I, W, false},   {true, I, WL, false},  {true, I, WH, false},
    {true, WL, WH, false}, {false, I, I, false},  {true, WH, WL, false}, {true, I, I, false},   {false, I, I, false},  {false, I, I, false},
    {false, I, I, false},  {false, I, I, false},
};

bool is_write(SlotOp op) { return op == SlotOp::Write || op == SlotOp::WriteLow || op == SlotOp::WriteHigh; }

Part part_of(SlotOp op) { return op == SlotOp::WriteLow ? Part::Low : (op == SlotOp::WriteHigh ? Part::High : Part::Full); }

uint8_t part_index(Part p) { return p == Part::Low ? 0 : (p == Part::High ? 1 : 2); }

// The mode of a single write: index by part (Low, High, Full).
constexpr uint8_t kFmaWithRead[3] = {1, 2, 3};
constexpr uint8_t kAddWithRead[3] = {4, 5, 6};
constexpr uint8_t kFmaAlone[3] = {18, 19, 17};
constexpr uint8_t kAddAlone[3] = {22, 23, 21};

}  // namespace

BlockMode block_mode(uint8_t mode) { return kModes[mode & 31]; }

const char* block_error_name(BlockError error) {
  switch (error) {
    case BlockError::None: return "none";
    case BlockError::BadRegister: return "bad register";
    case BlockError::PortOrder: return "port order";
    case BlockError::ReadAndTwoWrites: return "port 2 read with two writes";
    case BlockError::SameRegister: return "same register in slots 2 and 3";
    case BlockError::FirstTupleWrites: return "two writes in the first tuple";
    case BlockError::ReservedMode: return "reserved mode";
    case BlockError::FirstTupleSlots: return "first tuple reg2 != reg3";
  }
  return "?";
}

BlockError encode_block(const RegisterBlock& b, bool first, uint64_t* bits) {
  for (uint8_t r : b.read) {
    if (r != kNoRegister && r >= kRegisters) [[unlikely]] return BlockError::BadRegister;
  }
  if ((b.fma.used() && b.fma.reg >= kRegisters) || (b.add.used() && b.add.reg >= kRegisters)) [[unlikely]] return BlockError::BadRegister;
  const bool r0 = b.read[0] != kNoRegister, r1 = b.read[1] != kNoRegister, r2 = b.read[2] != kNoRegister;
  if (r1 && (!r0 || b.read[0] > b.read[1] || (b.read[0] == b.read[1] && b.read[0] >= 32))) [[unlikely]] return BlockError::PortOrder;

  // The slot 2/3 operation and the registers they name.
  uint8_t mode = 0;
  uint8_t reg2 = 0, reg3 = 0;
  const bool both = b.fma.used() && b.add.used();
  if (both) {
    if (r2) [[unlikely]] return BlockError::ReadAndTwoWrites;
    if (first) [[unlikely]] return BlockError::FirstTupleWrites;
    reg2 = b.fma.reg;
    reg3 = b.add.reg;
    if (reg2 == reg3) {
      if (b.fma.part == Part::Low && b.add.part == Part::High) {
        mode = 24;
      } else if (b.fma.part == Part::High && b.add.part == Part::Low) {
        mode = 26;
      } else [[unlikely]] {
        return BlockError::SameRegister;
      }
    } else {
      mode = static_cast<uint8_t>(7 + 3 * part_index(b.fma.part) + part_index(b.add.part));
    }
  } else if (b.fma.used() || b.add.used()) {
    const RegisterWrite& w = b.fma.used() ? b.fma : b.add;
    reg3 = w.reg;
    if (r2) {
      mode = (b.fma.used() ? kFmaWithRead : kAddWithRead)[part_index(w.part)];
      reg2 = b.read[2];
    } else {
      mode = (b.fma.used() ? kFmaAlone : kAddAlone)[part_index(w.part)];
      reg2 = reg3;
    }
  } else if (r2) {
    mode = 20;
    reg2 = reg3 = b.read[2];
  } else {
    mode = first ? 16 : 27;
  }

  uint8_t ctrl = 0;
  if (first) {
    // The decoder moves bit 3 to bit 4: only modes with bit 3 clear exist here (the two-write modes are refused above).
    ctrl = static_cast<uint8_t>((mode & 7) | ((mode & 16) >> 1));
  } else {
    // Modes 16 and above are read when reg2 == reg3; below 16 the registers must differ.
    if (mode < 16 && reg2 == reg3) [[unlikely]] return BlockError::SameRegister;
    ctrl = static_cast<uint8_t>(mode & 15);
  }

  RawBlock raw;
  raw.fau_idx = b.fau_idx;
  raw.reg2 = reg2;
  raw.reg3 = reg3;
  if (r1) {
    // Two reads a <= b: stored as is when a < 32, else as 63 - a, 63 - b (the decoder tells them apart by reg0 > reg1).
    const uint8_t a = b.read[0], c = b.read[1];
    raw.reg0 = a < 32 ? a : static_cast<uint8_t>(63 - a);
    raw.reg1 = a < 32 ? c : static_cast<uint8_t>(63 - c);
    raw.ctrl = ctrl;
    if (ctrl == 0) [[unlikely]] return BlockError::ReservedMode;   // cannot happen for the modes chosen above
  } else {
    raw.ctrl = 0;
    raw.reg1 = static_cast<uint8_t>(ctrl << 2);
    if (r0) {
      raw.reg0 = b.read[0] & 31;
      raw.reg1 = static_cast<uint8_t>(raw.reg1 | (b.read[0] >> 5));
    } else {
      raw.reg1 = static_cast<uint8_t>(raw.reg1 | 2);
    }
  }
  *bits = pack_raw_block(raw);
  return BlockError::None;
}

BlockError decode_block(uint64_t bits, bool first, RegisterBlock* out) {
  const RawBlock raw = unpack_raw_block(bits);
  RegisterBlock b;
  b.fau_idx = raw.fau_idx;
  uint8_t c = 0;
  if (raw.ctrl == 0) {
    c = static_cast<uint8_t>(raw.reg1 >> 2);
    if ((raw.reg1 & 2) == 0) b.read[0] = static_cast<uint8_t>(raw.reg0 | ((raw.reg1 & 1) << 5));
  } else {
    c = raw.ctrl;
    if (raw.reg0 <= raw.reg1) {
      b.read[0] = raw.reg0;
      b.read[1] = raw.reg1;
    } else {
      b.read[0] = static_cast<uint8_t>(63 - raw.reg0);
      b.read[1] = static_cast<uint8_t>(63 - raw.reg1);
    }
  }
  const uint8_t mode = first ? static_cast<uint8_t>((c & 7) | ((c & 8) << 1)) : static_cast<uint8_t>(c + (raw.reg2 == raw.reg3 ? 16 : 0));
  const BlockMode m = kModes[mode];
  if (!m.valid) [[unlikely]] return BlockError::ReservedMode;
  const bool writes2 = is_write(m.slot2), writes3 = is_write(m.slot3);
  if (first) {
    if (writes2 && writes3) [[unlikely]] return BlockError::FirstTupleWrites;
    const bool uses2 = m.slot2 != SlotOp::Idle, uses3 = m.slot3 != SlotOp::Idle;
    if (uses2 != uses3 && raw.reg2 != raw.reg3) [[unlikely]] return BlockError::FirstTupleSlots;
  }
  if (m.slot2 == SlotOp::Read) b.read[2] = raw.reg2;
  if (writes2) b.fma = RegisterWrite{raw.reg2, part_of(m.slot2)};
  if (writes3) (m.slot3_fma ? b.fma : b.add) = RegisterWrite{raw.reg3, part_of(m.slot3)};
  *out = b;
  return BlockError::None;
}

// ---- FAU index

namespace {
// fau_idx >> 4 (2 to 7) to the constant number.
constexpr uint8_t kConstantOfNibble[8] = {0xFF, 0xFF, 4, 5, 0, 1, 2, 3};
constexpr uint8_t kNibbleOfConstant[6] = {4, 5, 6, 7, 2, 3};
}  // namespace

uint8_t constant_nibble(uint8_t number) { return kNibbleOfConstant[number < 6 ? number : 0]; }

Optional<FauRef> decode_fau(uint8_t idx) {
  if (idx & 0x80) return FauRef{FauKind::Uniform, static_cast<uint8_t>(idx & 0x7F), 0};
  if (idx >= 0x20) return FauRef{FauKind::Constant, kConstantOfNibble[idx >> 4], static_cast<uint8_t>(idx & 15)};
  if (idx == 7 || idx >= 16) [[unlikely]] return {};
  return FauRef{FauKind::Special, idx, 0};
}

Optional<uint8_t> encode_fau(const FauRef& ref) {
  switch (ref.kind) {
    case FauKind::Uniform:
      if (ref.index > 127 || ref.low_nibble != 0) [[unlikely]] return {};
      return static_cast<uint8_t>(0x80 | ref.index);
    case FauKind::Constant:
      if (ref.index > 5 || ref.low_nibble > 15) [[unlikely]] return {};
      return static_cast<uint8_t>(kNibbleOfConstant[ref.index] << 4 | ref.low_nibble);
    case FauKind::Special:
      if (ref.index == 7 || ref.index >= 16 || ref.low_nibble != 0) [[unlikely]] return {};
      return ref.index;
  }
  return {};
}

// ---- tuples

uint64_t Bits128::get(uint32_t pos, uint32_t width) const {
  if (width == 0) return 0;
  uint64_t v = 0;
  if (pos < 64) {
    v = lo >> pos;
    if (pos != 0 && pos + width > 64) v |= hi << (64 - pos);
  } else {
    v = hi >> (pos - 64);
  }
  return v & ones(width);
}

void Bits128::set(uint32_t pos, uint32_t width, uint64_t value) {
  value &= ones(width);
  if (pos < 64) {
    const uint32_t low_width = pos + width > 64 ? 64 - pos : width;
    lo = insert(lo, pos, low_width, value);
    if (low_width < width) hi = insert(hi, 0, width - low_width, value >> low_width);
  } else {
    hi = insert(hi, pos - 64, width, value);
  }
}

Bits128 tuple_bits(const Tuple& t) {
  Bits128 b;
  b.set(0, kBlockBits, t.regs);
  b.set(35, kFmaBits, t.fma);
  b.set(58, kAddBits, t.add);
  return b;
}

Tuple tuple_from_bits(const Bits128& b) {
  return Tuple{b.get(0, kBlockBits), static_cast<uint32_t>(b.get(35, kFmaBits)), static_cast<uint32_t>(b.get(58, kAddBits))};
}

// ---- clause formats

namespace {

// Field sources of the format table (section 8.6).
enum Src : uint8_t {
  kR,      // reserved zero
  kL,      // the literal arg
  kZ,      // tag1 of the last instruction word: 1 when no constant quadword follows
  kU,      // tuple arg bits 77:75 (in s7: << 12)
  kT,      // tuple arg: s0_s3 bits 59:0, s4 74:60, s5_s6 74:45, s7 44:30
  kTLow,   // s5_s6 of rows 3 and 9: tuple arg bits 29:0
  kH,      // header: s5_s6 bits 29:0, s7 bits 44:30
  kEc,     // EC0: s0_s3 all 60 bits, s5_s6 44:15, s7 59:45
  kEcLow,  // s7 of rows 7 and 12: EC0 bits 14:0
  kM,      // the M sub-field
  kU2x,    // s7: U(arg) << 12 | U(arg + 1) << 9
};

struct F {
  uint8_t src, arg;
};
struct Row {
  F tag1, tag2, tag3, s03, s4, s56, s7;
};

constexpr Row kRows[14] = {
    {{kL, 0}, {kL, 5}, {kU, 0}, {kT, 0}, {kT, 0}, {kH, 0}, {kH, 0}},
    {{kZ, 0}, {kL, 1}, {kU, 0}, {kT, 0}, {kT, 0}, {kH, 0}, {kH, 0}},
    {{kZ, 0}, {kL, 0}, {kL, 3}, {kT, 1}, {kT, 1}, {kR, 0}, {kU, 1}},
    {{kL, 0}, {kL, 4}, {kU, 1}, {kT, 1}, {kT, 1}, {kTLow, 2}, {kT, 2}},
    {{kZ, 0}, {kL, 0}, {kL, 4}, {kEc, 0}, {kM, 0}, {kT, 2}, {kU, 2}},
    {{kL, 0}, {kL, 0}, {kL, 1}, {kT, 3}, {kT, 3}, {kT, 2}, {kU2x, 2}},
    {{kZ, 0}, {kL, 0}, {kL, 5}, {kT, 3}, {kT, 3}, {kT, 2}, {kU2x, 2}},
    {{kL, 2}, {kU, 3}, {kU, 2}, {kT, 3}, {kT, 3}, {kT, 2}, {kEcLow, 0}},
    {{kZ, 0}, {kL, 2}, {kU, 4}, {kT, 4}, {kT, 4}, {kEc, 0}, {kEc, 0}},
    {{kL, 1}, {kL, 4}, {kU, 4}, {kT, 4}, {kT, 4}, {kTLow, 5}, {kT, 5}},
    {{kZ, 0}, {kL, 0}, {kL, 6}, {kEc, 0}, {kM, 0}, {kT, 5}, {kU, 5}},
    {{kZ, 0}, {kL, 0}, {kL, 7}, {kT, 6}, {kT, 6}, {kT, 5}, {kU2x, 5}},
    {{kL, 3}, {kU, 6}, {kU, 5}, {kT, 6}, {kT, 6}, {kT, 5}, {kEcLow, 0}},
    {{kZ, 0}, {kL, 3}, {kU, 7}, {kT, 7}, {kT, 7}, {kEc, 0}, {kEc, 0}},
};

struct RowList {
  uint8_t count;
  uint8_t rows[6];
};
// Rows per tuple count (index 1 to 8).
constexpr RowList kRowLists[9] = {
    {0, {}}, {1, {1}}, {2, {0, 2}}, {3, {0, 3, 4}}, {3, {0, 3, 6}}, {4, {0, 3, 7, 8}}, {5, {0, 3, 5, 9, 10}}, {5, {0, 3, 5, 9, 11}}, {6, {0, 3, 5, 9, 12, 13}},
};

struct PositionList {
  uint8_t count;
  uint8_t positions[3];
};
constexpr PositionList kPositions[9] = {
    {0, {}}, {1, {0}}, {1, {1}}, {1, {3}}, {2, {2, 5}}, {2, {4, 8}}, {3, {7, 11, 14}}, {3, {6, 10, 13}}, {2, {9, 12}},
};

// Position nibble to (first constant, tuple count); index 15 invalid.
constexpr PositionInfo kPositionInfo[15] = {
    {0, 1}, {0, 2}, {0, 4}, {1, 3}, {1, 5}, {2, 4}, {0, 7}, {1, 6}, {3, 5}, {1, 8}, {2, 7}, {3, 6}, {3, 8}, {4, 7}, {5, 6},
};

constexpr uint64_t kSlot60 = (uint64_t{1} << 60) - 1;

// The working form of a clause while it is packed or unpacked.
struct Work {
  Bits128 tuples[kMaxTuples];
  uint64_t header = 0;
  uint64_t ec = 0;        // EC0's 60 stored bits
  uint64_t marker = 0;
};

uint64_t upper3(const Work& w, uint8_t n) { return w.tuples[n].get(75, 3); }

uint64_t tag_part(const F& f, const Work& w, bool stop) {
  switch (f.src) {
    case kL: return f.arg;
    case kZ: return stop ? 1 : 0;
    case kU: return upper3(w, f.arg);
    default: return 0;
  }
}

Quadword pack_row(const Row& row, const Work& w, bool stop) {
  const uint64_t tag = tag_part(row.tag3, w, stop) | tag_part(row.tag2, w, stop) << 3 | tag_part(row.tag1, w, stop) << 6;
  uint64_t s03 = 0, s4 = 0, s56 = 0, s7 = 0;
  switch (row.s03.src) {
    case kT: s03 = w.tuples[row.s03.arg].get(0, 60); break;
    case kEc: s03 = w.ec; break;
    default: break;
  }
  switch (row.s4.src) {
    case kT: s4 = w.tuples[row.s4.arg].get(60, 15); break;
    case kM: s4 = w.marker; break;
    default: break;
  }
  switch (row.s56.src) {
    case kT: s56 = w.tuples[row.s56.arg].get(45, 30); break;
    case kTLow: s56 = w.tuples[row.s56.arg].get(0, 30); break;
    case kH: s56 = field(w.header, 0, 30); break;
    case kEc: s56 = field(w.ec, 15, 30); break;
    default: break;
  }
  switch (row.s7.src) {
    case kT: s7 = w.tuples[row.s7.arg].get(30, 15); break;
    case kH: s7 = field(w.header, 30, 15); break;
    case kU: s7 = upper3(w, row.s7.arg) << 12; break;
    case kU2x: s7 = upper3(w, row.s7.arg) << 12 | upper3(w, static_cast<uint8_t>(row.s7.arg + 1)) << 9; break;
    case kEc: s7 = field(w.ec, 45, 15); break;
    case kEcLow: s7 = field(w.ec, 0, 15); break;
    default: break;
  }
  Quadword q;
  q.lo = tag | (s03 & ones(56)) << 8;
  q.hi = (s03 >> 56) | s4 << 4 | s56 << 19 | s7 << 49;
  return q;
}

// The inverse of pack_row for the fields that carry data (literals and reserved bits are checked by packing again).
void unpack_row(const Row& row, const Quadword& q, Work& w) {
  const uint64_t tag = q.lo & 0xFF;
  const uint64_t s03 = (q.lo >> 8) | (q.hi & 15) << 56;
  const uint64_t s4 = field(q.hi, 4, 15), s56 = field(q.hi, 19, 30), s7 = field(q.hi, 49, 15);
  const F tags[3] = {row.tag3, row.tag2, row.tag1};
  for (uint32_t k = 0; k < 3; ++k) {
    if (tags[k].src == kU) w.tuples[tags[k].arg].set(75, 3, field(tag, 3 * k, 3));
  }
  switch (row.s03.src) {
    case kT: w.tuples[row.s03.arg].set(0, 60, s03); break;
    case kEc: w.ec = s03; break;
    default: break;
  }
  switch (row.s4.src) {
    case kT: w.tuples[row.s4.arg].set(60, 15, s4); break;
    case kM: w.marker = s4; break;
    default: break;
  }
  switch (row.s56.src) {
    case kT: w.tuples[row.s56.arg].set(45, 30, s56); break;
    case kTLow: w.tuples[row.s56.arg].set(0, 30, s56); break;
    case kH: w.header = insert(w.header, 0, 30, s56); break;
    case kEc: w.ec = insert(w.ec, 15, 30, s56); break;
    default: break;
  }
  switch (row.s7.src) {
    case kT: w.tuples[row.s7.arg].set(30, 15, s7); break;
    case kH: w.header = insert(w.header, 30, 15, s7); break;
    case kU: w.tuples[row.s7.arg].set(75, 3, s7 >> 12); break;
    case kU2x:
      w.tuples[row.s7.arg].set(75, 3, s7 >> 12);
      w.tuples[row.s7.arg + 1].set(75, 3, s7 >> 9);
      break;
    case kEc: w.ec = insert(w.ec, 45, 15, s7); break;
    case kEcLow: w.ec = insert(w.ec, 0, 15, s7); break;
    default: break;
  }
}

// Whether the tag byte fits a row: the literal parts equal, bit 7 clear where tag1 is Z.
bool tag_fits(const Row& row, uint8_t tag) {
  const F parts[3] = {row.tag3, row.tag2, row.tag1};
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t v = (tag >> (3 * k)) & (k == 2 ? 3u : 7u);
    if (parts[k].src == kL && v != parts[k].arg) return false;
    if (parts[k].src == kZ && (v & 2) != 0) return false;
  }
  return true;
}

uint32_t ec0_slots(uint32_t tuples) { return carries_ec0(tuples) ? 1 : 0; }

Quadword constant_word(uint64_t first, uint64_t second, uint8_t position, bool final_word) {
  Quadword q;
  q.set(0, 4, position);
  q.set(4, 4, final_word ? 7 : 3);
  q.set(8, 60, first >> 4);
  q.set(68, 60, second >> 4);
  return q;
}

}  // namespace

bool Clause::operator==(const Clause& o) const {
  if (!(header == o.header) || tuple_count != o.tuple_count || constant_count != o.constant_count || ec0_marker != o.ec0_marker) return false;
  for (uint32_t i = 0; i < tuple_count && i < kMaxTuples; ++i) {
    if (!(tuples[i] == o.tuples[i])) return false;
  }
  for (uint32_t i = 0; i < constant_count && i < kMaxConstantSlots; ++i) {
    if (constants[i] != o.constants[i]) return false;
  }
  return true;
}

bool carries_ec0(uint32_t t) { return t == 3 || t == 5 || t == 6 || t == 8; }
bool ec0_has_marker(uint32_t t) { return t == 3 || t == 6; }
uint32_t instruction_quadwords(uint32_t t) { return t >= 1 && t <= 8 ? kRowLists[t].count : 0; }
uint32_t constant_word_limit(uint32_t t) { return t >= 1 && t <= 8 ? kPositions[t].count : 0; }

Optional<uint8_t> constant_position(uint32_t t, uint32_t word) {
  if (t < 1 || t > 8 || word >= kPositions[t].count) [[unlikely]] return {};
  return kPositions[t].positions[word];
}

Optional<PositionInfo> position_info(uint8_t position) {
  if (position >= 15) [[unlikely]] return {};
  return kPositionInfo[position];
}

const char* clause_error_name(ClauseError error) {
  switch (error) {
    case ClauseError::None: return "none";
    case ClauseError::TupleCount: return "tuple count";
    case ClauseError::ConstantCount: return "constant count";
    case ClauseError::Header: return "header";
    case ClauseError::ConstantBits: return "constant low bits";
    case ClauseError::Truncated: return "truncated";
    case ClauseError::BadTag: return "bad tag";
    case ClauseError::BadPosition: return "bad constant position";
    case ClauseError::Reserved: return "reserved bits";
    case ClauseError::Marker: return "constant marker";
    case ClauseError::BadReference: return "constant reference";
  }
  return "?";
}

ClauseError pack_clause(const Clause& c, Quadword (&out)[kMaxQuadwords], uint32_t* quadwords) {
  const uint32_t t = c.tuple_count;
  if (t < 1 || t > kMaxTuples) [[unlikely]] return ClauseError::TupleCount;
  const uint32_t ec0 = ec0_slots(t);
  // Constant slots past EC0 come in pairs, one quadword each.
  const uint32_t extra = c.constant_count > ec0 ? c.constant_count - ec0 : 0;
  if (c.constant_count > kMaxConstantSlots || (extra & 1) != 0 || extra / 2 > constant_word_limit(t) || (c.constant_count == 1 && ec0 == 0))
      [[unlikely]] {
    return ClauseError::ConstantCount;
  }
  for (uint32_t i = 0; i < c.constant_count; ++i) {
    if ((c.constants[i] & 15) != 0) [[unlikely]] return ClauseError::ConstantBits;
  }
  if (c.ec0_marker > 0x7FFF || (c.ec0_marker != 0 && !ec0_has_marker(t))) [[unlikely]] return ClauseError::Marker;
  const Optional<uint64_t> header = pack_header(c.header);
  if (!header.has_value()) [[unlikely]] return ClauseError::Header;

  Work w;
  w.header = header.value();
  for (uint32_t i = 0; i < t; ++i) w.tuples[i] = tuple_bits(c.tuples[i]);
  w.ec = ec0 != 0 && c.constant_count != 0 ? c.constants[0] >> 4 : 0;
  w.marker = c.ec0_marker;
  const uint32_t words = extra / 2;
  const RowList& rows = kRowLists[t];
  for (uint32_t k = 0; k < rows.count; ++k) out[k] = pack_row(kRows[rows.rows[k]], w, words == 0);
  for (uint32_t j = 0; j < words; ++j) {
    const uint32_t first = ec0 + 2 * j;
    out[rows.count + j] = constant_word(c.constants[first], c.constants[first + 1], kPositions[t].positions[j], j + 1 == words);
  }
  *quadwords = rows.count + words;
  return ClauseError::None;
}

ClauseError unpack_clause(ArrayView<const Quadword> words, Clause* out, uint32_t* used) {
  if (words.size() == 0) [[unlikely]] return ClauseError::Truncated;
  // The tuple count whose rows the tags fit.
  uint32_t t = 0;
  bool partial = false;
  for (uint32_t candidate = 1; candidate <= kMaxTuples && t == 0; ++candidate) {
    const RowList& rows = kRowLists[candidate];
    bool fits = true;
    uint32_t k = 0;
    for (; k < rows.count && k < words.size(); ++k) fits = fits && tag_fits(kRows[rows.rows[k]], static_cast<uint8_t>(words[k].lo & 0xFF));
    if (!fits) continue;
    if (k < rows.count) {
      partial = true;
      continue;
    }
    t = candidate;
  }
  if (t == 0) [[unlikely]] return partial ? ClauseError::Truncated : ClauseError::BadTag;

  const RowList& rows = kRowLists[t];
  Work w;
  for (uint32_t k = 0; k < rows.count; ++k) unpack_row(kRows[rows.rows[k]], words[k], w);
  const bool stop = (words[rows.count - 1].lo & 0x40) != 0;

  Clause c;
  c.tuple_count = static_cast<uint8_t>(t);
  const Optional<ClauseHeader> header = unpack_header(w.header);
  if (!header.has_value()) [[unlikely]] return ClauseError::Header;
  c.header = header.value();
  for (uint32_t i = 0; i < t; ++i) c.tuples[i] = tuple_from_bits(w.tuples[i]);
  const uint32_t ec0 = ec0_slots(t);
  if (ec0 != 0) c.constants[0] = (w.ec & kSlot60) << 4;
  c.ec0_marker = static_cast<uint16_t>(w.marker);

  uint32_t constant_words = 0;
  if (!stop) {
    for (bool final_word = false; !final_word; ++constant_words) {
      const uint32_t index = rows.count + constant_words;
      if (index >= words.size()) [[unlikely]] return ClauseError::Truncated;
      const Quadword& q = words[index];
      const uint64_t tag = field(q.lo, 4, 4);
      if ((tag != 3 && tag != 7) || constant_words >= kPositions[t].count || field(q.lo, 0, 4) != kPositions[t].positions[constant_words]) [[unlikely]] {
        return ClauseError::BadPosition;
      }
      final_word = tag == 7;
      c.constants[ec0 + 2 * constant_words] = q.get(8, 60) << 4;
      c.constants[ec0 + 2 * constant_words + 1] = q.get(68, 60) << 4;
    }
  }
  c.constant_count = static_cast<uint8_t>(ec0 + 2 * constant_words);

  // Everything the fields do not carry (literals, reserved bits, the stop bit, the zero bits under U) must be what the format writes.
  Quadword again[kMaxQuadwords];
  uint32_t count = 0;
  if (pack_clause(c, again, &count) != ClauseError::None) [[unlikely]] return ClauseError::Reserved;
  for (uint32_t k = 0; k < count; ++k) {
    if (!(again[k] == words[k])) [[unlikely]] return ClauseError::Reserved;
  }
  *out = c;
  *used = count;
  return ClauseError::None;
}

// ---- constants

namespace {

// The modes of a pair from its markers (section 8.6). False for an invalid marker.
bool pair_modes(uint8_t m1, uint8_t m2, ConstantMode* first, ConstantMode* second) {
  *first = *second = ConstantMode::Absolute;
  switch (m1) {
    case 0: return true;
    case 1:
    case 6: *first = ConstantMode::PcLo; return true;
    case 2: *first = *second = ConstantMode::PcLo; return true;
    case 3: return false;
    case 4: *first = ConstantMode::PcHi; return true;
    case 5: *first = *second = ConstantMode::PcHi; return true;
    case 7:
      *first = ConstantMode::LoHi;
      switch (m2) {
        case 0: return true;
        case 1:
        case 3: *second = ConstantMode::PcHi; return true;
        case 2: *second = ConstantMode::LoHi; return true;
        default: return false;
      }
    default: return true;   // 8 to 15: none
  }
}

constexpr uint64_t kTopNibble = uint64_t{15} << 60;

uint64_t with_top(uint64_t value, uint64_t nibble) { return (value & ~kTopNibble) | (nibble & 15) << 60; }
uint64_t top(uint64_t value) { return value >> 60; }

// A pc_hi value: its high word must be a signed 28-bit number (bits 63:60 copies of bit 59).
bool fits_pc_hi(uint64_t value) {
  const uint64_t high = value >> 32;
  return bits::sign_extend(high & 0x0FFFFFFF, 28) == bits::sign_extend(high, 32);
}

}  // namespace

bool constant_modes(const Clause& c, ConstantMode (&out)[kMaxConstantSlots]) {
  for (ConstantMode& m : out) m = ConstantMode::Absolute;
  const uint32_t ec0 = ec0_slots(c.tuple_count);
  if (ec0 != 0 && ec0_has_marker(c.tuple_count)) {
    ConstantMode unused = ConstantMode::Absolute;
    if (!pair_modes(static_cast<uint8_t>(c.ec0_marker & 15), static_cast<uint8_t>((c.ec0_marker >> 4) & 15), &out[0], &unused)) [[unlikely]] return false;
  }
  for (uint32_t a = ec0; a + 1 < c.constant_count && a + 1 < kMaxConstantSlots; a += 2) {
    if (!pair_modes(pair_m1(c.constants[a], c.constants[a + 1]), pair_m2(c.constants[a], c.constants[a + 1]), &out[a], &out[a + 1])) [[unlikely]] {
      return false;
    }
  }
  return true;
}

uint64_t logical_constant(uint64_t stored, ConstantMode mode) {
  if (mode != ConstantMode::PcHi) return stored;
  const uint64_t high = static_cast<uint64_t>(bits::sign_extend((stored >> 32) & 0x0FFFFFFF, 28)) & 0xFFFFFFFF;
  return high << 32 | (stored & 0xFFFFFFFF);
}

ClauseError arrange_constants(Clause& c, ArrayView<const LogicalConstant> constants) {
  const uint32_t t = c.tuple_count;
  if (t < 1 || t > kMaxTuples) [[unlikely]] return ClauseError::TupleCount;
  const uint32_t ec0 = ec0_slots(t);
  uint32_t capacity = ec0 + 2 * constant_word_limit(t);
  capacity = capacity > kMaxConstants ? kMaxConstants : capacity;
  const uint32_t n = static_cast<uint32_t>(constants.size());
  if (n > capacity) [[unlikely]] return ClauseError::ConstantCount;

  uint64_t value[kMaxConstantSlots] = {};
  bool pc[kMaxConstantSlots] = {};
  uint8_t physical[kMaxConstants] = {0, 1, 2, 3, 4, 5};   // logical constant number -> constant number in the clause
  for (uint32_t i = 0; i < n; ++i) {
    value[i] = constants[i].value;
    pc[i] = constants[i].pc_relative;
    if ((value[i] & 15) != 0) [[unlikely]] return ClauseError::ConstantBits;
    if (pc[i] && !fits_pc_hi(value[i])) [[unlikely]] return ClauseError::Marker;
  }
  for (uint32_t i = 0; i < t; ++i) {
    const Optional<FauRef> ref = decode_fau(static_cast<uint8_t>(c.tuples[i].regs & 0xFF));
    if (ref.has_value() && ref.value().kind == FauKind::Constant && ref.value().index >= n) [[unlikely]] return ClauseError::BadReference;
  }

  auto swap_slots = [&](uint32_t a, uint32_t b) {
    const uint64_t v = value[a];
    value[a] = value[b];
    value[b] = v;
    const bool p = pc[a];
    pc[a] = pc[b];
    pc[b] = p;
    for (uint8_t& slot : physical) slot = slot == a ? static_cast<uint8_t>(b) : (slot == b ? static_cast<uint8_t>(a) : slot);
  };

  uint32_t count = n;
  // EC0 of 5 and 8 tuples has no marker: a PC-relative constant there moves to the first ordinary one (one is added when there is none).
  if (ec0 != 0 && count > 0 && pc[0] && !ec0_has_marker(t)) {
    uint32_t j = 1;
    while (j < count && pc[j]) ++j;
    if (j == count) {
      if (count >= capacity) [[unlikely]] return ClauseError::Marker;
      value[count] = 0;
      pc[count] = false;
      ++count;
    }
    swap_slots(0, j);
  }
  uint32_t slots = count;
  for (uint32_t a = ec0; a < count; a += 2) {
    const uint32_t b = a + 1;
    if (b >= count) {
      // An unpaired last constant: the padding constant takes a nibble that makes the pair read as intended.
      if (pc[a]) {
        value[b] = 0;
        value[a] = with_top(value[a], 4);
      } else {
        value[b] = value[a] & kTopNibble;
      }
      pc[b] = false;
      slots = b + 1;
      continue;
    }
    if (pc[a] && pc[b]) {
      // M1 = 5: both pc_hi. The second keeps its own sign nibble, the first takes it plus 5.
      value[a] = with_top(value[a], top(value[b]) + 5);
    } else if (pc[a] || pc[b]) {
      if (pc[b]) swap_slots(a, b);
      value[a] = with_top(value[a], top(value[b]) + 4);   // M1 = 4: the first is pc_hi
    } else {
      const uint8_t m1 = pair_m1(value[a], value[b]);
      if (m1 >= 1 && m1 <= 7) swap_slots(a, b);   // 16 - m1 is 9 to 15: none
    }
  }

  c.ec0_marker = static_cast<uint16_t>(ec0 != 0 && ec0_has_marker(t) && count > 0 && pc[0] ? 4 : 0);
  c.constant_count = static_cast<uint8_t>(slots);
  for (uint32_t i = 0; i < kMaxConstantSlots; ++i) c.constants[i] = i < slots ? value[i] : 0;
  for (uint32_t i = 0; i < t; ++i) {
    const uint8_t idx = static_cast<uint8_t>(c.tuples[i].regs & 0xFF);
    const Optional<FauRef> ref = decode_fau(idx);
    if (!ref.has_value() || ref.value().kind != FauKind::Constant) continue;
    FauRef moved = ref.value();
    moved.index = physical[moved.index];
    const Optional<uint8_t> encoded = encode_fau(moved);
    if (!encoded.has_value()) [[unlikely]] return ClauseError::BadReference;
    c.tuples[i].regs = (c.tuples[i].regs & ~uint64_t{0xFF}) | encoded.value();
  }
  return ClauseError::None;
}

}  // namespace hardware::mali_isa::bifrost
