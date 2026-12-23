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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa {

using table::Instruction;
using table::Kind;
using table::Op;
using table::Role;
using table::Slot;

const char* codec_status_name(CodecStatus status) {
  static constexpr const char* kNames[] = {"ok", "no instruction", "wrong architecture", "bad value", "bad combination"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < 5 ? kNames[i] : "?";
}

namespace {

constexpr uint32_t kMaxStack = 32;
constexpr uint32_t kMaxCandidates = 4;          // explicit candidates of one per-state field (its value at each of its positions, and the default)
constexpr uint64_t kMaxSearch = 1u << 16;       // the generator reports the largest product it produced (1440 for Bifrost)

bool is_signed(Kind kind) { return kind == Kind::Int || kind == Kind::PcRelSigned; }
bool has_bits(const Slot& slot) { return slot.width != 0; }
bool in_state(const Slot& slot, uint8_t state) { return slot.states == 0 || (state < 16 && ((slot.states >> state) & 1u) != 0); }

// The bits of a field as the value it stands for: sign-extended for signed kinds, then shifted back by its "encoded shr".
int64_t extract(const Slot& slot, uint64_t word) {
  const uint64_t raw = bits::field(word, slot.pos, slot.width);
  const int64_t v = is_signed(slot.kind) ? bits::sign_extend(raw, slot.width) : static_cast<int64_t>(raw);
  return static_cast<int64_t>(static_cast<uint64_t>(v) << slot.shr);
}

// The field bits for `value`, or false when it does not fit (after the shift of "encoded shr").
[[nodiscard]] bool field_bits(const Slot& slot, int64_t value, uint64_t* out) {
  const int64_t stored = value >> slot.shr;   // arithmetic: a negative offset stays negative
  if (is_signed(slot.kind)) {
    if (!bits::fits_signed(stored, slot.width)) [[unlikely]] return false;
  } else if (!bits::fits_unsigned(stored, slot.width)) [[unlikely]] {
    return false;
  }
  *out = (static_cast<uint64_t>(stored) & bits::ones(slot.width)) << slot.pos;
  return true;
}

}  // namespace

const table::EnumVersion* Codec::enum_version(uint16_t enum_name, uint8_t arch) const {
  for (const table::EnumVersion& e : tables_.enums)
    if (e.name == enum_name && arch >= e.arch_lo && arch <= e.arch_hi) return &e;
  return nullptr;
}

Optional<uint32_t> Codec::enum_value(uint16_t enum_name, uint8_t arch, StringView symbol) const {
  const table::EnumVersion* e = enum_version(enum_name, arch);
  if (!e) [[unlikely]] return {};
  for (uint32_t i = 0; i < e->count; ++i) {
    const table::EnumValue& v = tables_.enum_values[e->first + i];
    if (tables_.name(v.name) == symbol) return Optional<uint32_t>(v.value);
  }
  return {};
}

Optional<StringView> Codec::enum_symbol(uint16_t enum_name, uint8_t arch, int64_t value) const {
  const table::EnumVersion* e = enum_version(enum_name, arch);
  if (!e) [[unlikely]] return {};
  Optional<StringView> alias;
  for (uint32_t i = 0; i < e->count; ++i) {
    const table::EnumValue& v = tables_.enum_values[e->first + i];
    if (v.value != value) continue;
    if (v.canonical) return Optional<StringView>(tables_.name(v.name));
    if (!alias.has_value()) alias = tables_.name(v.name);
  }
  return alias;
}

Optional<uint16_t> Codec::find(StringView mnemonic, uint8_t arch, Optional<table::Unit> unit, uint16_t from) const {
  const uint32_t n = instruction_count();
  for (uint32_t i = from; i < n; ++i) {
    const Instruction& ins = tables_.instructions[i];
    if (!exists_on(ins, arch) || (unit.has_value() && ins.unit != unit.value())) continue;
    if (tables_.name(ins.name) == mnemonic) return Optional<uint16_t>(static_cast<uint16_t>(i));
  }
  return {};
}

Optional<uint32_t> Codec::slot_named(uint16_t index, StringView name) const {
  if (index >= instruction_count()) [[unlikely]] return {};
  const Instruction& ins = tables_.instructions[index];
  for (uint32_t i = 0; i < ins.slot_count; ++i)
    if (tables_.name(tables_.slot(ins, i).name) == name) return Optional<uint32_t>(i);
  return {};
}

void Codec::set_defaults(uint16_t index, int64_t (&values)[kMaxSlots]) const {
  for (int64_t& v : values) v = 0;
  if (index >= instruction_count()) [[unlikely]] return;
  const Instruction& ins = tables_.instructions[index];
  for (uint32_t i = 0; i < ins.slot_count && i < kMaxSlots; ++i) {
    const Slot& s = tables_.slot(ins, i);
    const bool user = s.role == Role::Field || s.role == Role::Virtual || s.role == Role::StateField ||
                      (s.role == Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0);
    if ((s.flags & table::kSlotHasDefault) != 0 && s.canon < kMaxSlots && user) values[s.canon] = s.value;
  }
}

bool Codec::evaluate(uint32_t first, uint16_t count, const int64_t (&values)[kMaxSlots], int64_t* out) const {
  struct Entry {
    int64_t v;
    bool fail;
  };
  Entry stack[kMaxStack];
  uint32_t depth = 0;
  ArrayView<const table::ExprOp> code;
  if (!tables_.expr.try_subview(first, count, &code)) [[unlikely]] return false;
  for (const table::ExprOp& op : code) {
    switch (op.op) {
      case Op::Const:
      case Op::Var:
      case Op::Fail: {
        if (depth == kMaxStack) [[unlikely]] return false;
        if (op.op == Op::Var && op.arg >= kMaxSlots) [[unlikely]] return false;
        const int64_t v = op.op == Op::Const ? op.imm : op.op == Op::Var ? values[op.arg] : 0;
        stack[depth++] = Entry{v, op.op == Op::Fail};
        break;
      }
      case Op::Slice:
      case Op::Ones:
      case Op::Popcount: {
        if (depth == 0) [[unlikely]] return false;
        Entry& a = stack[depth - 1];
        if (op.op == Op::Slice) {
          const int64_t lo = op.imm, hi = op.arg;
          if (lo < 0 || lo > 63 || hi < lo) [[unlikely]] return false;
          a.v = static_cast<int64_t>(bits::field(static_cast<uint64_t>(a.v), static_cast<uint32_t>(lo), static_cast<uint32_t>(hi - lo + 1)));
        } else if (op.op == Op::Ones) {
          a.v = a.v <= 0 ? 0 : static_cast<int64_t>(bits::ones(a.v >= 64 ? 64u : static_cast<uint32_t>(a.v)));
        } else {
          a.v = bits::popcount(static_cast<uint64_t>(a.v));
        }
        break;
      }
      case Op::Select: {
        if (depth < 3) [[unlikely]] return false;
        const Entry otherwise = stack[--depth];
        const Entry then = stack[--depth];
        Entry& cond = stack[depth - 1];
        const bool fail = cond.fail;
        cond = cond.v != 0 ? then : otherwise;
        cond.fail = cond.fail || fail;
        break;
      }
      default: {
        if (depth < 2) [[unlikely]] return false;
        const Entry b = stack[--depth];
        Entry& a = stack[depth - 1];
        const int64_t x = a.v, y = b.v;
        int64_t r = 0;
        switch (op.op) {
          case Op::Add: r = static_cast<int64_t>(static_cast<uint64_t>(x) + static_cast<uint64_t>(y)); break;
          case Op::Sub: r = static_cast<int64_t>(static_cast<uint64_t>(x) - static_cast<uint64_t>(y)); break;
          case Op::Shl: r = (y < 0 || y > 63) ? 0 : static_cast<int64_t>(static_cast<uint64_t>(x) << y); break;
          case Op::Shr: r = (y < 0) ? 0 : y > 63 ? (x < 0 ? -1 : 0) : (x >> y); break;
          case Op::And: r = x & y; break;
          case Op::Or: r = x | y; break;
          case Op::Xor: r = x ^ y; break;
          case Op::Eq: r = x == y; break;
          case Op::Ne: r = x != y; break;
          case Op::Lt: r = x < y; break;
          case Op::Gt: r = x > y; break;
          case Op::Le: r = x <= y; break;
          case Op::Ge: r = x >= y; break;
          case Op::LogicAnd: r = (x != 0) & (y != 0); break;
          case Op::LogicOr: r = (x != 0) | (y != 0); break;
          case Op::Order: r = x < y ? 0 : x == y ? 1 : 2; break;   // SrcOrdering: lt, eq, gt
          default: return false;
        }
        a.v = r;
        a.fail = a.fail || b.fail;
        break;
      }
    }
  }
  if (depth != 1 || stack[0].fail) return false;
  *out = stack[0].v;
  return true;
}

bool Codec::value_allowed(const Slot& slot, uint8_t arch, int64_t value) const {
  if (slot.kind == Kind::Enum) {
    if (value < 0 || value > 0xFFFF) [[unlikely]] return false;
    if (slot.only != 0 && (value >= 64 || ((slot.only >> value) & 1u) == 0)) [[unlikely]] return false;
    const table::EnumVersion* e = enum_version(slot.enum_name, arch);
    if (!e) [[unlikely]] return false;
    for (uint32_t i = 0; i < e->count; ++i)
      if (tables_.enum_values[e->first + i].value == value) return true;
    return false;
  }
  if (!is_signed(slot.kind) && value < 0) [[unlikely]] return false;
  if (slot.max != 0 && value > slot.max) [[unlikely]] return false;
  if (slot.align > 1 && value % slot.align != 0) [[unlikely]] return false;
  if (slot.shr != 0 && (static_cast<uint64_t>(value) & bits::ones(slot.shr)) != 0) [[unlikely]] return false;
  return true;
}

bool Codec::recover_virtuals(const Instruction& ins, uint64_t word, const int64_t (&values)[kMaxSlots], int64_t (&out)[kMaxSlots]) const {
  for (uint32_t i = 0; i < kMaxSlots; ++i) out[i] = values[i];
  for (uint32_t i = 0; i < ins.slot_count; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if ((s.role == Role::Field || (s.role == Role::Computed && s.states == 0)) && has_bits(s)) out[s.canon] = extract(s, word);
  }
  for (uint32_t i = 0; i < ins.slot_count; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if (s.role == Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0 && !evaluate(s.expr_first, s.expr_count, out, &out[s.canon]))
      return false;
  }
  return true;
}

CodecStatus Codec::encode(uint16_t index, uint8_t arch, int64_t (&values)[kMaxSlots], uint64_t* word) const {
  CodecStatus status = encode_once(index, arch, values, word);
  if (status != CodecStatus::Ok) [[unlikely]] return status;
  const Instruction& ins = tables_.instructions[index];
  for (uint32_t round = 0; round < 2; ++round) {
    int64_t recovered[kMaxSlots];
    if (!recover_virtuals(ins, *word, values, recovered)) [[unlikely]] return CodecStatus::BadCombination;
    bool same = true;
    for (uint32_t i = 0; i < ins.slot_count; ++i) {
      const Slot& s = tables_.slot(ins, i);
      if (s.role == Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0) same = same && recovered[s.canon] == values[s.canon];
    }
    if (same) return CodecStatus::Ok;
    // Another spelling of the same encoding: take the decoder's and encode again (MaliIsaCodec.hpp, "Canonical form").
    for (uint32_t i = 0; i < ins.slot_count; ++i) {
      const Slot& s = tables_.slot(ins, i);
      if (s.role == Role::ComputedVirtual && (s.flags & table::kSlotDecodeOnly) != 0) values[s.canon] = recovered[s.canon];
    }
    status = encode_once(index, arch, values, word);
    if (status != CodecStatus::Ok) [[unlikely]] return status;
  }
  return CodecStatus::BadCombination;
}

CodecStatus Codec::encode_once(uint16_t index, uint8_t arch, int64_t (&values)[kMaxSlots], uint64_t* word) const {
  if (index >= instruction_count()) [[unlikely]] return CodecStatus::NoInstruction;
  const Instruction& ins = tables_.instructions[index];
  if (!exists_on(ins, arch)) [[unlikely]] return CodecStatus::WrongArchitecture;
  if (ins.slot_count > kMaxSlots) [[unlikely]] return CodecStatus::NoInstruction;
  const uint32_t n = ins.slot_count;

  // Fixed values, then the virtual values the syntax derives from fields (a source ordering), then the state.
  for (uint32_t i = 0; i < n; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if (s.role == Role::Fixed) values[s.canon] = s.value;
  }
  for (uint32_t i = 0; i < n; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if (s.role != Role::ComputedVirtual || (s.flags & table::kSlotDecodeOnly) != 0) continue;
    if (!evaluate(s.expr_first, s.expr_count, values, &values[s.canon])) [[unlikely]] return CodecStatus::BadCombination;
  }
  uint8_t state = 0xFF;
  for (uint32_t k = 0; k < ins.state_count; ++k) {
    const table::State& st = tables_.states[ins.state_first + k];
    int64_t holds = 0;
    if (!evaluate(st.expr_first, st.expr_count, values, &holds)) [[unlikely]] return CodecStatus::BadCombination;
    if (holds != 0) {
      state = static_cast<uint8_t>(k);
      break;
    }
  }
  if (ins.state_count != 0 && state == 0xFF) [[unlikely]] return CodecStatus::BadCombination;

  // Computed fields, twice: one may read another that comes later in the list.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t i = 0; i < n; ++i) {
      const Slot& s = tables_.slot(ins, i);
      if (s.role != Role::Computed || !in_state(s, state)) continue;
      if (!evaluate(s.expr_first, s.expr_count, values, &values[s.canon])) [[unlikely]] return CodecStatus::BadCombination;
    }
  }

  // Check every value, and that a per-state field absent in this state keeps its default.
  for (uint32_t i = 0; i < n; ++i) {
    const Slot& s = tables_.slot(ins, i);
    const int64_t v = values[s.canon];
    switch (s.role) {
      case Role::Field:
      case Role::Virtual:
      case Role::Computed:
        if ((s.role != Role::Computed || in_state(s, state)) && !value_allowed(s, arch, v)) [[unlikely]] return CodecStatus::BadValue;
        break;
      case Role::StateField: {
        bool present = false;
        for (uint32_t j = 0; j < n; ++j) {
          const Slot& o = tables_.slot(ins, j);
          present = present || (o.role == Role::StateField && o.canon == s.canon && in_state(o, state));
        }
        if (present) {
          if (!value_allowed(s, arch, v)) [[unlikely]] return CodecStatus::BadValue;
        } else {
          const int64_t absent = (s.flags & table::kSlotHasDefault) != 0 ? static_cast<int64_t>(s.value) : 0;
          if (v != absent) [[unlikely]] return CodecStatus::BadCombination;
        }
        break;
      }
      default:
        break;
    }
  }

  // Place the bits. Bits already given (the opcode, the must-be-zero ranges, an earlier field) may only be written again with the same value.
  uint64_t w = ins.match, written = ins.mask;
  for (uint32_t i = 0; i < n; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if (!has_bits(s)) continue;
    bool place = false;
    switch (s.role) {
      case Role::Field:
      case Role::Fixed: place = true; break;
      case Role::Computed:
      case Role::StateFixed:
      case Role::StateField: place = in_state(s, state); break;
      default: break;
    }
    if (!place) continue;
    uint64_t b = 0;
    const int64_t v = s.role == Role::StateFixed ? static_cast<int64_t>(s.value) : values[s.canon];
    if (s.role == Role::Fixed || s.role == Role::StateFixed) {
      b = (static_cast<uint64_t>(v) & bits::ones(s.width)) << s.pos;
    } else if (!field_bits(s, v, &b)) [[unlikely]] {
      return CodecStatus::BadValue;
    }
    const uint64_t m = bits::ones(s.width) << s.pos;
    if (((w ^ b) & m & written) != 0) [[unlikely]] return CodecStatus::BadCombination;
    w = (w & ~m) | b;
    written |= m;
  }
  if ((w & ins.mask) != ins.match) [[unlikely]] return CodecStatus::BadCombination;
  if (ins.bits < 64 && (w >> ins.bits) != 0) [[unlikely]] return CodecStatus::BadValue;
  *word = w;
  return CodecStatus::Ok;
}

CodecStatus Codec::try_decode(uint16_t index, uint64_t word, uint8_t arch, DecodedWord* out) const {
  const Instruction& ins = tables_.instructions[index];
  if (ins.slot_count > kMaxSlots) [[unlikely]] return CodecStatus::NoInstruction;
  const uint32_t n = ins.slot_count;
  int64_t base[kMaxSlots] = {};
  for (uint32_t i = 0; i < n; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if (s.role == Role::Field || (s.role == Role::Computed && s.states == 0)) base[s.canon] = has_bits(s) ? extract(s, word) : 0;
    else if (s.role == Role::Fixed) base[s.canon] = s.value;
  }

  // The unknowns: virtual values without a decoder expression (every value of their enumeration) and per-state fields (their bits at each of
  // their positions, or their default).
  struct Unknown {
    uint8_t canon;
    bool from_enum;
    uint32_t enum_first, count;
    int64_t explicit_values[kMaxCandidates];
  };
  Unknown unknowns[kMaxSlots];
  uint32_t unknown_count = 0;
  uint64_t product = 1;
  for (uint32_t i = 0; i < n; ++i) {
    const Slot& s = tables_.slot(ins, i);
    if (s.role == Role::Virtual) {
      const table::EnumVersion* e = s.kind == Kind::Enum ? enum_version(s.enum_name, arch) : nullptr;
      if (!e || e->count == 0) [[unlikely]] return CodecStatus::NoInstruction;
      unknowns[unknown_count++] = Unknown{s.canon, true, e->first, e->count, {}};
      product *= e->count;
    } else if (s.role == Role::StateField) {
      Unknown* u = nullptr;
      for (uint32_t k = 0; k < unknown_count; ++k)
        if (!unknowns[k].from_enum && unknowns[k].canon == s.canon) u = &unknowns[k];
      if (!u) {
        u = &unknowns[unknown_count++];
        *u = Unknown{s.canon, false, 0, 0, {}};
        u->explicit_values[u->count++] = (s.flags & table::kSlotHasDefault) != 0 ? static_cast<int64_t>(s.value) : 0;
      } else {
        product /= u->count;
      }
      const int64_t v = extract(s, word);
      bool seen = false;
      for (uint32_t k = 0; k < u->count; ++k) seen = seen || u->explicit_values[k] == v;
      if (!seen && u->count < kMaxCandidates) u->explicit_values[u->count++] = v;
      product *= u->count;
    }
    if (product > kMaxSearch) [[unlikely]] return CodecStatus::NoInstruction;
  }

  uint32_t digit[kMaxSlots] = {};
  const uint64_t ignore = ~ins.ignore;
  for (uint64_t attempt = 0; attempt < product; ++attempt) {
    DecodedWord candidate;
    candidate.index = index;
    for (uint32_t i = 0; i < kMaxSlots; ++i) candidate.values[i] = base[i];
    bool skip = false;
    for (uint32_t k = 0; k < unknown_count; ++k) {
      const Unknown& u = unknowns[k];
      candidate.values[u.canon] = u.from_enum ? tables_.enum_values[u.enum_first + digit[k]].value : u.explicit_values[digit[k]];
    }
    // The decoder expressions (a source split over two fields, a mask recovered from a count).
    for (uint32_t i = 0; i < n && !skip; ++i) {
      const Slot& s = tables_.slot(ins, i);
      if (s.role == Role::ComputedVirtual && !evaluate(s.expr_first, s.expr_count, candidate.values, &candidate.values[s.canon])) skip = true;
    }
    uint64_t again = 0;
    if (!skip && encode(index, arch, candidate.values, &again) == CodecStatus::Ok && ((again ^ word) & ignore) == 0) {
      for (uint32_t k = 0; k < ins.state_count; ++k) {
        const table::State& st = tables_.states[ins.state_first + k];
        int64_t holds = 0;
        if (evaluate(st.expr_first, st.expr_count, candidate.values, &holds) && holds != 0) {
          candidate.state = static_cast<uint8_t>(k);
          break;
        }
      }
      *out = candidate;
      return CodecStatus::Ok;
    }
    for (uint32_t k = 0; k < unknown_count; ++k) {   // next combination
      if (++digit[k] < unknowns[k].count) break;
      digit[k] = 0;
    }
  }
  return CodecStatus::NoInstruction;
}

CodecStatus Codec::decode(uint64_t word, uint8_t arch, Optional<table::Unit> unit, DecodedWord* out) const {
  // The instructions whose match/mask fit, most specific first (an alias fixes more bits than the instruction it renames).
  constexpr uint32_t kMaxMatches = 16;
  uint16_t matches[kMaxMatches];
  uint32_t count = 0;
  const uint32_t n = instruction_count();
  for (uint32_t i = 0; i < n; ++i) {
    const Instruction& ins = tables_.instructions[i];
    if (!exists_on(ins, arch) || (unit.has_value() && ins.unit != unit.value())) continue;
    if ((word & ins.mask) != ins.match) continue;
    if (ins.bits < 64 && (word >> ins.bits) != 0) continue;
    if (count == kMaxMatches) [[unlikely]] break;
    uint32_t at = count++;
    const uint32_t weight = bits::popcount(ins.mask);
    while (at > 0 && bits::popcount(tables_.instructions[matches[at - 1]].mask) < weight) {
      matches[at] = matches[at - 1];
      --at;
    }
    matches[at] = static_cast<uint16_t>(i);
  }
  for (uint32_t k = 0; k < count; ++k)
    if (try_decode(matches[k], word, arch, out) == CodecStatus::Ok) return CodecStatus::Ok;
  return CodecStatus::NoInstruction;
}

}  // namespace hardware::mali_isa
