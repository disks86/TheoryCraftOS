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

// Bifrost programs of clauses (MaliIsaBifrostProgram.hpp): tuple analysis, the program in memory, text, the scheduling rules, the first-clause
// waits and the per-chip encoding selection.
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa::bifrost {

namespace {

using table::OperandKind;
using table::Unit;

constexpr uint64_t bit(uint32_t r) { return r < 64 ? uint64_t{1} << r : 0; }

// A range of registers as a mask (clipped at r63).
uint64_t range_mask(uint32_t first, uint32_t count) {
  uint64_t m = 0;
  for (uint32_t r = first; r < first + count && r < 64; ++r) m |= bit(r);
  return m;
}

StringView mnemonic(const Codec& codec, const HalfInfo& half) { return codec.tables().name(codec.instruction(half.decoded.index).name); }

Optional<StringView> slot_symbol(const Codec& codec, uint8_t arch, const HalfInfo& half, StringView name) {
  const Optional<uint32_t> slot = codec.slot_named(half.decoded.index, name);
  if (!slot.has_value()) return {};
  const table::Slot& s = codec.tables().slot(codec.instruction(half.decoded.index), slot.value());
  if (s.kind != table::Kind::Enum) return {};
  return codec.enum_symbol(s.enum_name, arch, half.decoded.values[slot.value()]);
}

void analyze_half(const Codec& codec, uint8_t arch, uint32_t word, Unit unit, HalfInfo* out) {
  HalfInfo h;
  if (codec.decode(word, arch, unit, &h.decoded) != CodecStatus::Ok) {
    *out = h;
    return;
  }
  h.valid = true;
  h.row = row_of(codec, h.decoded.index);
  const table::TableSet& t = codec.tables();
  const table::Instruction& ins = codec.instruction(h.decoded.index);
  for (uint32_t k = 0; k < ins.operand_count; ++k) {
    const table::Operand& op = t.operands[ins.operand_first + k];
    if (op.kind == OperandKind::StagingBifrost) h.has_staging = true;
    if (op.kind != OperandKind::Source || op.slot == table::kNone || h.source_count >= kMaxHalfSources) continue;
    const table::Slot& s = t.slot(ins, op.slot);
    h.selector[h.source_count] = static_cast<uint8_t>(h.decoded.values[s.canon] & 7);
    h.operand[h.source_count] = static_cast<uint8_t>(k);
    ++h.source_count;
  }
  const Optional<uint32_t> vecsize = codec.slot_named(h.decoded.index, "vecsize");
  if (vecsize.has_value()) {
    const uint32_t n = static_cast<uint32_t>(h.decoded.values[vecsize.value()] & 3) + 1;
    const Optional<StringView> format = slot_symbol(codec, arch, h, "register_format");
    uint32_t registers = n;
    if (format.has_value()) {
      const StringView f = format.value();
      if (f == "f16" || f == "s16" || f == "u16") registers = (n + 1) / 2;
      else if (f == "f64" || f == "i64") registers = 2 * n;
    }
    h.format_registers = static_cast<uint8_t>(registers);
  }
  *out = h;
}

const char* const kMessageNames[16] = {"none", "varying", "attribute", "texture", "var_tex", "load",    "store", "atomic",
                                       "barrier", "blend", "tile",     "reserved", "zs_emit", "atest", "job",   "64bit"};

const char* message_name(uint8_t type) { return type < 16 ? kMessageNames[type] : "?"; }

// ---- G72+ temporary swizzle limits (section 8.5)

bool is_identity(StringView sym) { return sym == "none" || sym == "h01" || sym == "b0123"; }

bool is_swizzle_modifier(StringView name) {
  return name.starts_with("widen") || name.starts_with("swz") || name.starts_with("lane") || name.starts_with("swizzle");
}

bool is_conversion_from(StringView m, StringView width) {
  // F16_TO_*, S16_TO_*, U16_TO_* (width "16"), S8_TO_*, U8_TO_* (width "8").
  if (m.size() < width.size() + 4) return false;
  const char lead = m[0];
  if (lead != 'F' && lead != 'S' && lead != 'U') return false;
  if (!m.substr(1).starts_with(width)) return false;
  return m.substr(1 + width.size()).starts_with("_TO_");
}

// Whether the swizzle modifiers of source k (read from a passthrough) are ones the G72+ hardware supports.
bool temporary_swizzle_ok(const Codec& codec, uint8_t arch, const HalfInfo& h, uint32_t k) {
  const table::TableSet& t = codec.tables();
  const table::Instruction& ins = codec.instruction(h.decoded.index);
  const table::Operand& op = t.operands[ins.operand_first + h.operand[k]];
  const StringView m = t.name(ins.name);
  const bool no_swizzle = m.starts_with("FADD.") || m.starts_with("FCMP.") || m.starts_with("FROUND.") || m.starts_with("FREXPE.") ||
                          m.starts_with("FREXPM.") || m.starts_with("LOGB.") || m == "BRANCH.f32";
  const bool to32_from16 = is_conversion_from(m, "16") || m == "MKVEC.v2i16";
  const bool from8 = is_conversion_from(m, "8");
  const bool from_v2i8 = m.starts_with("V2S8_TO_") || m.starts_with("V2U8_TO_");
  const bool int_add = (m.starts_with("IADD.") || m.starts_with("ISUB.")) && k == 1;
  const bool int_add_v2 = int_add && m.contains(StringView(".v2"));
  for (uint32_t j = 0; j < op.modifier_count; ++j) {
    const table::Slot& s = t.slot(ins, t.modifier_refs[op.modifier_first + j]);
    if (!is_swizzle_modifier(t.name(s.name)) || s.kind != table::Kind::Enum) continue;
    const int64_t value = h.decoded.values[s.canon];
    const Optional<StringView> symbol = codec.enum_symbol(s.enum_name, arch, value);
    if (!symbol.has_value()) [[unlikely]] return false;
    const StringView sym = symbol.value();
    if (no_swizzle && !is_identity(sym)) return false;
    if (to32_from16 && sym != "h0" && sym != "h00") return false;
    if (from8 && sym != "b0") return false;
    if (from_v2i8 && sym != "b02") return false;
    if (int_add_v2 && value >= 3) return false;          // h11 and above
    if (int_add && !int_add_v2 && !is_identity(sym)) return false;
  }
  return true;
}

// ---- bytes

Quadword read_quadword(ArrayView<const uint8_t> bytes, uint64_t offset) {
  Quadword q;
  for (uint32_t i = 0; i < 8; ++i) {
    q.lo |= uint64_t{bytes[offset + i]} << (8 * i);
    q.hi |= uint64_t{bytes[offset + 8 + i]} << (8 * i);
  }
  return q;
}

bool append_quadword(List<uint8_t>& out, const Quadword& q) {
  uint8_t b[16];
  for (uint32_t i = 0; i < 8; ++i) {
    b[i] = static_cast<uint8_t>(q.lo >> (8 * i));
    b[8 + i] = static_cast<uint8_t>(q.hi >> (8 * i));
  }
  return out.append(ArrayView<const uint8_t>(b, 16));
}

void put_register(TextWriter& out, uint8_t r) {
  out.put('r');
  out.put_unsigned(r);
}

void put_write(TextWriter& out, StringView name, const RegisterWrite& w) {
  out.put(' ');
  out.put(name);
  out.put('=');
  put_register(out, w.reg);
  if (w.part == Part::Low) out.put(".h0");
  if (w.part == Part::High) out.put(".h1");
}

const char* special_name(uint8_t index) {
  switch (index) {
    case special::kZero: return "zero";
    case special::kLaneId: return "lane_id";
    case special::kWarpId: return "warp_id";
    case special::kCoreId: return "core_id";
    case special::kFramebufferSize: return "fb_extent";
    case special::kAtestDatum: return "atest_datum";
    case special::kSamplePositions: return "sample_positions";
    default: return nullptr;
  }
}

void put_fau(TextWriter& out, uint8_t fau_idx) {
  const Optional<FauRef> ref = decode_fau(fau_idx);
  if (!ref.has_value()) {
    out.put("reserved");
    out.put_unsigned(fau_idx, true);
    return;
  }
  const FauRef& r = ref.value();
  switch (r.kind) {
    case FauKind::Uniform:
      out.put('u');
      out.put_unsigned(r.index);
      return;
    case FauKind::Constant:
      out.put('k');
      out.put_unsigned(r.index);
      if (r.low_nibble != 0) {
        out.put('+');
        out.put_unsigned(r.low_nibble, true);
      }
      return;
    case FauKind::Special:
      if (r.index >= special::kBlendDescriptor0) {
        out.put("blend_descriptor_");
        out.put_unsigned(r.index - special::kBlendDescriptor0);
      } else {
        out.put(special_name(r.index));
      }
      return;
  }
}

void put_half(const Codec& codec, uint8_t arch, const HalfInfo& h, uint32_t word, TextWriter& out) {
  if (h.valid && format_instruction(codec, arch, h.decoded, out)) return;
  out.put("<invalid ");
  out.put_unsigned(word, true);
  out.put('>');
}

const char* mode_name(ConstantMode m) {
  switch (m) {
    case ConstantMode::Absolute: return "";
    case ConstantMode::PcLo: return " pc_lo";
    case ConstantMode::PcHi: return " pc_hi";
    case ConstantMode::LoHi: return " lohi";
  }
  return "";
}

}  // namespace

// ---- tuples

TupleInfo analyze_tuple(const Codec& codec, uint8_t arch, const Tuple& tuple, bool first) {
  TupleInfo info;
  info.block_error = decode_block(tuple.regs, first, &info.block);
  analyze_half(codec, arch, tuple.fma, Unit::Fma, &info.fma);
  analyze_half(codec, arch, tuple.add, Unit::Add, &info.add);
  return info;
}

uint8_t staging_count(const HalfInfo& half, uint8_t sr_count) {
  if (!half.valid || half.row == nullptr) return 0;
  return staging_registers(*half.row, sr_count, half.format_registers);
}

// ---- programs in memory

const char* program_status_name(ProgramStatus status) {
  switch (status) {
    case ProgramStatus::Ok: return "ok";
    case ProgramStatus::OutOfMemory: return "out of memory";
    case ProgramStatus::Misaligned: return "misaligned";
    case ProgramStatus::BadClause: return "bad clause";
    case ProgramStatus::NonZeroPadding: return "non-zero padding";
    case ProgramStatus::NoPadding: return "no padding";
    case ProgramStatus::TooLarge: return "too large";
  }
  return "?";
}

ProgramDecode decode_program(ArrayView<const uint8_t> bytes, List<ProgramClause>& out) {
  out.clear();
  ProgramDecode result;
  if ((bytes.size() & 15) != 0) [[unlikely]] {
    result.status = ProgramStatus::Misaligned;
    return result;
  }
  if (bytes.size() > 0xFFFFFFF0u) [[unlikely]] {
    result.status = ProgramStatus::TooLarge;
    return result;
  }
  uint64_t offset = 0;
  while (offset < bytes.size()) {
    const Quadword head = read_quadword(bytes, offset);
    if (head.lo == 0 && head.hi == 0) {
      for (uint64_t i = offset; i < bytes.size(); ++i) {
        if (bytes[i] != 0) [[unlikely]] {
          result.status = ProgramStatus::NonZeroPadding;
          result.offset = static_cast<uint32_t>(offset);
          return result;
        }
      }
      break;
    }
    Quadword words[kMaxQuadwords];
    uint32_t available = 0;
    for (; available < kMaxQuadwords && offset + 16 * (available + 1) <= bytes.size(); ++available) {
      words[available] = read_quadword(bytes, offset + 16 * available);
    }
    ProgramClause pc;
    pc.offset = static_cast<uint32_t>(offset);
    const ClauseError e = unpack_clause(ArrayView<const Quadword>(words, available), &pc.clause, &pc.quadwords);
    if (e != ClauseError::None) [[unlikely]] {
      result.status = ProgramStatus::BadClause;
      result.clause = e;
      result.offset = static_cast<uint32_t>(offset);
      return result;
    }
    if (!out.push_back(pc)) [[unlikely]] {
      result.status = ProgramStatus::OutOfMemory;
      return result;
    }
    offset += uint64_t{16} * pc.quadwords;
  }
  return result;
}

ProgramStatus layout_program(ArrayView<const Clause> clauses, List<uint8_t>& out, ClauseError* clause_error) {
  out.clear();
  uint64_t last_start = 0;
  for (const Clause& c : clauses) {
    Quadword words[kMaxQuadwords];
    uint32_t count = 0;
    const ClauseError e = pack_clause(c, words, &count);
    if (e != ClauseError::None) [[unlikely]] {
      if (clause_error != nullptr) *clause_error = e;
      return ProgramStatus::BadClause;
    }
    last_start = out.count();
    if (last_start + uint64_t{16} * count + kPrefetchPadding > 0xFFFFFFF0u) [[unlikely]] return ProgramStatus::TooLarge;
    for (uint32_t k = 0; k < count; ++k) {
      if (!append_quadword(out, words[k])) [[unlikely]] return ProgramStatus::OutOfMemory;
    }
  }
  if (clauses.size() == 0) return ProgramStatus::Ok;
  const uint64_t want = last_start + kPrefetchPadding;
  if (out.count() < want && !out.resize(want)) [[unlikely]] return ProgramStatus::OutOfMemory;
  return ProgramStatus::Ok;
}

// ---- text

bool format_clause(const Codec& codec, uint8_t arch, const Clause& c, TextWriter& out) {
  const ClauseHeader& h = c.header;
  out.put("clause flow=");
  out.put_unsigned(h.flow_control);
  out.put(" slot=");
  out.put_unsigned(h.dependency_slot);
  out.put(" msg=");
  out.put(message_name(h.message_type));
  out.put(" next=");
  out.put(message_name(h.next_message_type));
  out.put(" wait=");
  out.put_unsigned(h.dependency_wait, true);
  out.put(" sr=");
  put_register(out, h.staging_register);
  if (h.staging_barrier) out.put(" staging_barrier");
  if (h.next_clause_prefetch) out.put(" prefetch");
  if (h.terminate_discarded_threads) out.put(" terminate_discarded");
  if (h.flush_to_zero != 0) {
    out.put(" ftz=");
    out.put_unsigned(h.flush_to_zero);
  }
  if (h.suppress_inf) out.put(" suppress_inf");
  if (h.suppress_nan) out.put(" suppress_nan");
  if (h.float_exceptions != 0) {
    out.put(" fexc=");
    out.put_unsigned(h.float_exceptions);
  }
  out.put('\n');
  for (uint32_t i = 0; i < c.tuple_count && i < kMaxTuples; ++i) {
    const TupleInfo info = analyze_tuple(codec, arch, c.tuples[i], i == 0);
    out.put("  t");
    out.put_unsigned(i);
    if (info.block_error != BlockError::None) {
      out.put(" <bad block: ");
      out.put(block_error_name(info.block_error));
      out.put('>');
    } else {
      for (uint32_t p = 0; p < 3; ++p) {
        if (info.block.read[p] == kNoRegister) continue;
        out.put(" p");
        out.put_unsigned(p);
        out.put('=');
        put_register(out, info.block.read[p]);
      }
      if (info.block.fma.used()) put_write(out, "fma", info.block.fma);
      if (info.block.add.used()) put_write(out, "add", info.block.add);
      if (info.block.fau_idx != 0) {
        out.put(" fau=");
        put_fau(out, info.block.fau_idx);
      }
    }
    out.put(" : ");
    put_half(codec, arch, info.fma, c.tuples[i].fma, out);
    out.put(" ; ");
    put_half(codec, arch, info.add, c.tuples[i].add, out);
    out.put('\n');
  }
  ConstantMode modes[kMaxConstantSlots];
  const bool markers = constant_modes(c, modes);
  for (uint32_t k = 0; k < c.constant_count && k < kMaxConstantSlots; ++k) {
    out.put("  k");
    out.put_unsigned(k);
    out.put(" = ");
    out.put_unsigned(markers ? logical_constant(c.constants[k], modes[k]) : c.constants[k], true);
    out.put(markers ? mode_name(modes[k]) : " <invalid marker>");
    out.put('\n');
  }
  return !out.overflow();
}

ProgramDecode disassemble_program(const Codec& codec, uint8_t arch, ArrayView<const uint8_t> bytes, allocators::IAllocator& allocator, TextWriter& out) {
  List<ProgramClause> clauses(allocator);
  ProgramDecode result = decode_program(bytes, clauses);
  if (result.status != ProgramStatus::Ok) return result;
  for (const ProgramClause& pc : clauses.view()) {
    out.put('@');
    out.put_unsigned(pc.offset, true);
    out.put(' ');
    if (!format_clause(codec, arch, pc.clause, out)) [[unlikely]] break;
  }
  return result;
}

// ---- scheduling rules

const char* schedule_error_name(ScheduleError error) {
  switch (error) {
    case ScheduleError::None: return "none";
    case ScheduleError::RegisterBlock: return "register block";
    case ScheduleError::NotDecodable: return "not decodable";
    case ScheduleError::SelectorPort: return "source not supplied";
    case ScheduleError::PassthroughFirst: return "passthrough in first tuple";
    case ScheduleError::PassthroughSource: return "passthrough not allowed";
    case ScheduleError::AtestCoverage: return "ATEST coverage not from a register";
    case ScheduleError::TemporarySwizzle: return "temporary swizzle";
    case ScheduleError::TwoMessages: return "two messages";
    case ScheduleError::MessageType: return "message type";
    case ScheduleError::UnknownMessage: return "unknown message type";
    case ScheduleError::LastTupleOnly: return "last tuple only";
    case ScheduleError::MessageSlot: return "message slot";
    case ScheduleError::StagingRange: return "staging range";
    case ScheduleError::MissingWait: return "missing wait";
    case ScheduleError::StagingBarrier: return "staging barrier";
    case ScheduleError::DepthStencilWait: return "slot 6 wait";
    case ScheduleError::ColourWait: return "slot 7 wait";
    case ScheduleError::BarrierWait: return "wait after barrier";
    case ScheduleError::VaryingOrder: return "varying order";
    case ScheduleError::FirstClauseWait: return "first clause wait";
    case ScheduleError::NextMessageType: return "next message type";
    case ScheduleError::EndFlow: return "end flow";
  }
  return "?";
}

namespace {

// What one clause does, as the scoreboard sees it.
struct ClauseFacts {
  ScheduleCheck error;              // the first rule broken inside the clause
  bool has_message = false;
  HalfInfo message;                 // the message half (valid when has_message)
  uint8_t message_type = 0;         // the header value the message needs (0: none or DISCARD)
  bool discard = false;
  bool barrier = false, blend = false, atest = false, st_tile = false;
  uint64_t reads = 0, writes = 0;   // register block reads and writes
  uint64_t staging_reads = 0, staging_writes = 0;
};

uint8_t waits_needed(const ClauseFacts& f) {
  uint8_t w = 0;
  if (f.blend || f.atest) w |= 1u << 6;
  if (f.blend || f.st_tile) w |= 1u << 7;
  return w;
}

ScheduleCheck fail(ScheduleError e, uint32_t clause, uint32_t tuple, BlockError block = BlockError::None) {
  ScheduleCheck c;
  c.error = e;
  c.block = block;
  c.clause = clause;
  c.tuple = tuple;
  return c;
}

// The source rules of one half (section 8.5).
ScheduleError check_sources(const Codec& codec, uint8_t arch, const Clause& c, const TupleInfo& t, const HalfInfo& h, Unit unit, uint32_t tuple,
                            uint32_t quirks) {
  const StringView m = mnemonic(codec, h);
  for (uint32_t k = 0; k < h.source_count; ++k) {
    const uint8_t sel = h.selector[k];
    if (sel <= selector::kPort2 && t.block.read[sel] == kNoRegister) [[unlikely]] return ScheduleError::SelectorPort;
    if (sel == selector::kFauLow || sel == selector::kFauHigh) {
      const Optional<FauRef> ref = decode_fau(t.block.fau_idx);
      if (!ref.has_value()) [[unlikely]] return ScheduleError::SelectorPort;
      if (ref.value().kind == FauKind::Constant) {
        const uint32_t held = c.constant_count == 0 && carries_ec0(c.tuple_count) ? 1 : c.constant_count;
        if (ref.value().index >= held) [[unlikely]] return ScheduleError::SelectorPort;
      }
    }
    if (m == "ATEST" && k == 0 && sel > selector::kPort2) [[unlikely]] return ScheduleError::AtestCoverage;
    if (!is_temporary(unit, sel)) continue;
    if (sel >= selector::kT0 && tuple == 0) [[unlikely]] return ScheduleError::PassthroughFirst;
    // Table-based instructions, CLPER's source 0, and the offset of a branch or JUMP (its src2) take no passthrough.
    const table::TableSet& tables = codec.tables();
    const table::Instruction& ins = codec.instruction(h.decoded.index);
    const bool offset = (m.starts_with("BRANCH") || m.starts_with("JUMP")) && tables.name(tables.operands[ins.operand_first + h.operand[k]].name) == "src2";
    if ((h.row != nullptr && h.row->no_t_sources) || (m.starts_with("CLPER") && k == 0) || offset) [[unlikely]] return ScheduleError::PassthroughSource;
    if ((quirks & quirk::kTemporarySwizzleLimits) != 0 && !temporary_swizzle_ok(codec, arch, h, k)) [[unlikely]] return ScheduleError::TemporarySwizzle;
  }
  return ScheduleError::None;
}

void clause_facts(const Codec& codec, uint8_t arch, const Clause& c, uint32_t index, const ValidateOptions& options, ClauseFacts* f) {
  const uint32_t n = c.tuple_count > kMaxTuples ? kMaxTuples : c.tuple_count;
  uint32_t messages = 0;
  for (uint32_t i = 0; i < n && f->error.error == ScheduleError::None; ++i) {
    const TupleInfo t = analyze_tuple(codec, arch, c.tuples[i], i == 0);
    if (t.block_error != BlockError::None) {
      f->error = fail(ScheduleError::RegisterBlock, index, i, t.block_error);
      break;
    }
    if (!t.fma.valid || !t.add.valid) {
      f->error = fail(ScheduleError::NotDecodable, index, i);
      break;
    }
    for (uint8_t r : t.block.read) f->reads |= r == kNoRegister ? 0 : bit(r);
    if (t.block.fma.used()) f->writes |= bit(t.block.fma.reg);
    if (t.block.add.used()) f->writes |= bit(t.block.add.reg);
    const HalfInfo* halves[2] = {&t.fma, &t.add};
    const Unit units[2] = {Unit::Fma, Unit::Add};
    for (uint32_t u = 0; u < 2; ++u) {
      const HalfInfo& h = *halves[u];
      const ScheduleError e = check_sources(codec, arch, c, t, h, units[u], i, options.quirks);
      if (e != ScheduleError::None) {
        f->error = fail(e, index, i);
        break;
      }
      if (h.row == nullptr) continue;
      if (h.row->last_tuple_only && i + 1 != n) {
        f->error = fail(ScheduleError::LastTupleOnly, index, i);
        break;
      }
      if (!is_message(*h.row)) continue;
      if (++messages > 1) {
        f->error = fail(ScheduleError::TwoMessages, index, i);
        break;
      }
      if (h.row->message_type == kUnknownMessageType) {
        f->error = fail(ScheduleError::UnknownMessage, index, i);
        break;
      }
      f->has_message = true;
      f->message = h;
      f->discard = h.row->message_type == kScheduleAsMessage;
      f->message_type = f->discard ? 0 : h.row->message_type;
      const StringView m = mnemonic(codec, h);
      f->barrier = f->message_type == message::kBarrier;
      f->blend = f->message_type == message::kBlend;
      f->atest = f->message_type == message::kAtest;
      f->st_tile = m == "ST_TILE";
    }
  }
}

}  // namespace

ScheduleCheck validate_program(const Codec& codec, uint8_t arch, ArrayView<const Clause> clauses, const ValidateOptions& options) {
  struct Pending {
    uint64_t writes = 0, reads = 0;
    bool varying = false;
  };
  Pending pending[8];
  const uint32_t n = static_cast<uint32_t>(clauses.size());
  for (uint32_t i = 0; i < n; ++i) {
    const Clause& c = clauses[i];
    const ClauseHeader& h = c.header;
    ClauseFacts f;
    clause_facts(codec, arch, c, i, options, &f);
    if (f.error.error != ScheduleError::None) return f.error;

    // The header against the clause's message.
    if (h.message_type > 15 || h.message_type == 11 || h.message_type != f.message_type) [[unlikely]] return fail(ScheduleError::MessageType, i, 0);
    const bool signals = f.has_message && !f.discard;
    if (f.barrier ? h.dependency_slot != 7
                  : ((f.atest || f.message_type == message::kZStencil || !signals) ? h.dependency_slot != 0 : h.dependency_slot > 5)) {
      return fail(ScheduleError::MessageSlot, i, 0);
    }
    uint32_t count = 0;
    if (signals) {
      const uint8_t sr = i < options.sr_counts.size() ? options.sr_counts[i] : 0;
      count = staging_count(f.message, sr);
      if (h.staging_register + count > kRegisters) [[unlikely]] return fail(ScheduleError::StagingRange, i, 0);
      const StagingUse use = f.message.row->staging;
      if (use == StagingUse::Read || use == StagingUse::ReadWrite) f.staging_reads = range_mask(h.staging_register, count);
      if (use == StagingUse::Write || use == StagingUse::ReadWrite) f.staging_writes = range_mask(h.staging_register, count);
    }

    // The waits before this clause: the previous header's (the renderer state's for the first clause).
    const uint8_t waits = i == 0 ? options.first_clause_waits : clauses[i - 1].header.dependency_wait;
    const bool staging_barrier = i > 0 && clauses[i - 1].header.staging_barrier;
    for (uint32_t s = 0; s < 8; ++s) {
      if ((waits >> s) & 1) pending[s] = Pending{};
      if (staging_barrier) pending[s].reads = 0;
    }
    const uint8_t needed = options.blend_shader ? 0 : waits_needed(f);
    if (i == 0 && (arch >> 4) == 6 && needed != 0) [[unlikely]] return fail(ScheduleError::FirstClauseWait, i, 0);
    if ((needed & ~waits & (1u << 6)) != 0) [[unlikely]] return fail(ScheduleError::DepthStencilWait, i, 0);
    if ((needed & ~waits & (1u << 7)) != 0) [[unlikely]] return fail(ScheduleError::ColourWait, i, 0);

    uint64_t pending_writes = 0, pending_reads = 0;
    bool varying_pending = false;
    for (const Pending& p : pending) {
      pending_writes |= p.writes;
      pending_reads |= p.reads;
      varying_pending = varying_pending || p.varying;
    }
    const uint64_t reads = f.reads | f.staging_reads, writes = f.writes | f.staging_writes;
    if (((reads | writes) & pending_writes) != 0) [[unlikely]] return fail(ScheduleError::MissingWait, i, 0);
    if ((writes & pending_reads) != 0) [[unlikely]] return fail(ScheduleError::StagingBarrier, i, 0);
    const bool varying = f.message_type == message::kVarying || f.message_type == message::kVaryingTexture;
    if (varying && varying_pending) [[unlikely]] return fail(ScheduleError::VaryingOrder, i, 0);
    if (signals) {
      Pending& p = pending[h.dependency_slot];
      p.writes |= f.staging_writes;
      p.reads |= f.staging_reads;
      p.varying = p.varying || varying;
    }
    if (f.barrier && i + 1 < n && (h.dependency_wait & 0x80) == 0) [[unlikely]] return fail(ScheduleError::BarrierWait, i, 0);
    const uint8_t next = i + 1 < n ? clauses[i + 1].header.message_type : 0;
    if (h.next_message_type != next) [[unlikely]] return fail(ScheduleError::NextMessageType, i, 0);
    if (i + 1 == n && h.flow_control != flow::kEnd) [[unlikely]] return fail(ScheduleError::EndFlow, i, 0);
  }
  return ScheduleCheck{};
}

uint8_t first_clause_waits(const Codec& codec, uint8_t arch, ArrayView<const Clause> clauses) {
  if (clauses.size() == 0) return 0;
  ClauseFacts f;
  ValidateOptions none;
  clause_facts(codec, arch, clauses[0], 0, none, &f);
  return waits_needed(f);
}

Optional<uint32_t> renderer_state_wait_bits(uint8_t arch, uint8_t waits) {
  if ((arch >> 4) != 7) [[unlikely]] return {};
  return ((waits >> 6) & 1u) << 30 | ((waits >> 7) & 1u) << 31;
}

// ---- per-chip encoding selection

bool instruction_allowed(const Codec& codec, const GpuId& gpu, uint16_t index) {
  if (codec.tables().isa != Isa::Bifrost || gpu.isa != Isa::Bifrost || index >= codec.instruction_count()) [[unlikely]] return false;
  const table::Instruction& ins = codec.instruction(index);
  if (!Codec::exists_on(ins, gpu.table_arch)) return false;
  const StringView name = codec.tables().name(ins.name);
  // G71: the full-precision FP32 transcendentals (the "fast" forms) do not exist; the approximation sequences do.
  if ((gpu.quirks & quirk::kNoFp32Transcendentals) != 0 && ins.unit == Unit::Add &&
      (name == "FRCP.f32" || name == "FRSQ.f32" || name == "FEXP.f32" || name == "FLOGD.f32")) {
    return false;
  }
  // LIMITED_CLPER: only the old CLPER form (no lane operation or subgroup modifiers).
  if ((gpu.quirks & quirk::kLimitedClper) != 0 && name == "CLPER.i32" && ins.match != 0x3F0C0) return false;
  return true;
}

Optional<uint16_t> clper_instruction(const Codec& codec, const GpuId& gpu) {
  for (uint16_t from = 0;;) {
    const Optional<uint16_t> found = codec.find("CLPER.i32", gpu.table_arch, Unit::Add, from);
    if (!found.has_value()) return {};
    if (instruction_allowed(codec, gpu, found.value())) return found;
    from = static_cast<uint16_t>(found.value() + 1);
  }
}

}  // namespace hardware::mali_isa::bifrost
