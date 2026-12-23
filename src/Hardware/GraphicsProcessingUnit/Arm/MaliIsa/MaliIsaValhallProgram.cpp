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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"

namespace hardware::mali_isa::valhall {

using table::Instruction;
using table::Kind;
using table::OperandKind;
using table::Slot;

namespace {

bool is_source_kind(Kind kind) { return kind == Kind::Source || kind == Kind::Source64; }

int64_t slot_value(const Codec& codec, const DecodedWord& d, uint32_t local) {
  const table::TableSet& t = codec.tables();
  return d.values[t.slot(t.instructions[d.index], local).canon];
}

bool named_value(const Codec& codec, const DecodedWord& d, StringView name, int64_t* out) {
  const Optional<uint32_t> local = codec.slot_named(d.index, name);
  if (!local.has_value()) return false;
  *out = slot_value(codec, d, local.value());
  return true;
}

// The enumeration symbol of a named field, or empty (no such field, or a fixed field without an enumeration).
StringView named_symbol(const Codec& codec, uint8_t arch, const DecodedWord& d, StringView name) {
  const Optional<uint32_t> local = codec.slot_named(d.index, name);
  if (!local.has_value()) return StringView();
  const table::TableSet& t = codec.tables();
  const Slot& s = t.slot(t.instructions[d.index], local.value());
  if (s.enum_name == table::kNone) return StringView();
  const Optional<StringView> sym = codec.enum_symbol(s.enum_name, arch, d.values[s.canon]);
  return sym.has_value() ? sym.value() : StringView();
}

// The number of staging registers a count field names: sr_count_t counts 0 to 7, the texture form sr_count_tex_t has 0 for 8, LD_MULTI and ST_MULTI's
// ls_multi_sr_count_m counts 32-bit words from 1 (i32 = 0).
uint32_t staging_count(const Codec& codec, const DecodedWord& d) {
  const Optional<uint32_t> local = codec.slot_named(d.index, "sr_count");
  if (!local.has_value()) return 0;
  const table::TableSet& t = codec.tables();
  const Slot& s = t.slot(t.instructions[d.index], local.value());
  const uint32_t v = static_cast<uint32_t>(d.values[s.canon]) & 63;
  if (s.enum_name != table::kNone) {
    const StringView e = t.name(s.enum_name);
    if (e == "sr_count_tex_t") return v == 0 ? 8 : v;
    if (e == "ls_multi_sr_count_m") return v + 1;
  }
  return v;
}

// Registers as a 128-bit mask (v15 has 128).
struct RegisterMask {
  uint64_t bits[2] = {0, 0};
  void add(uint32_t first, uint32_t count) {
    for (uint32_t r = first; r < first + count && r < 128; ++r) bits[r >> 6] |= uint64_t{1} << (r & 63);
  }
  bool intersects(const RegisterMask& o) const { return ((bits[0] & o.bits[0]) | (bits[1] & o.bits[1])) != 0; }
  void merge(const RegisterMask& o) {
    bits[0] |= o.bits[0];
    bits[1] |= o.bits[1];
  }
};

RegisterMask reads_of(const InstructionInfo& info) {
  RegisterMask m;
  for (uint32_t k = 0; k < info.source_count; ++k) {
    const Source& s = info.sources[k];
    if (s.kind == SourceKind::Register) m.add(s.index, s.wide ? 2 : 1);
  }
  m.add(info.staging_read.first, info.staging_read.count);
  return m;
}

RegisterMask writes_of(const InstructionInfo& info) {
  RegisterMask m;
  m.add(info.dest.first, info.dest.count);
  m.add(info.staging_write.first, info.staging_write.count);
  return m;
}

// v9 to v14 with 32 registers per thread use r0 to r15 and r48 to r63; v15 uses r0 up to its count.
bool register_allowed(uint32_t r, uint8_t arch, uint32_t registers) {
  if (r >= register_limit(arch)) return false;
  if (registers == 0 || registers >= register_limit(arch)) return true;
  if (is_v15(arch)) return r < registers;
  return r < 16 || r >= 48;
}

bool range_allowed(const RegisterRange& range, uint8_t arch, uint32_t registers) {
  for (uint32_t r = range.first; r < static_cast<uint32_t>(range.first) + range.count; ++r)
    if (!register_allowed(r, arch, registers)) return false;
  return true;
}

}  // namespace

bool analyze(const Codec& codec, uint8_t arch, uint64_t word, InstructionInfo* out) {
  DecodedWord d;
  if (codec.decode(word, arch, Optional<table::Unit>(), &d) != CodecStatus::Ok) [[unlikely]] return false;
  const table::TableSet& t = codec.tables();
  const Instruction& ins = t.instructions[d.index];
  const bool v15 = t.isa == Isa::V15;
  InstructionInfo info;
  info.index = d.index;
  info.unit = ins.unit;
  info.message = ins.unit == table::Unit::Msg;

  const StringView name = t.name(ins.name);
  if (name == "NOP") info.role = Role::Nop;
  else if (name == "ATEST") info.role = Role::Atest;
  else if (name == "ZS_EMIT") info.role = Role::ZsEmit;
  else if (name == "BLEND") info.role = Role::Blend;
  else if (name == "ST_TILE") info.role = Role::StTile;
  else if (name == "LD_TILE") info.role = Role::LdTile;
  else if (name == "BARRIER") info.role = Role::Barrier;
  else if (name == "BRANCH") info.role = Role::Branch;
  else if (name == "JUMP" || name == "JUMP_EX") info.role = Role::Jump;
  else if (name.starts_with("DISCARD")) info.role = Role::Discard;

  int64_t v = 0;
  if (named_value(codec, d, "flow", &v)) info.flow = static_cast<uint8_t>(v);
  if (named_value(codec, d, "fau_page_index", &v)) info.fau_page = static_cast<uint8_t>(v & 3);
  const Optional<uint32_t> slot_local = codec.slot_named(d.index, "message_slot_index");
  if (slot_local.has_value()) {
    const Slot& s = t.slot(ins, slot_local.value());
    uint8_t slot = static_cast<uint8_t>(d.values[s.canon]);
    if (v15 && slot == 3) slot = 7;   // v15's narrow field: slot7 = 3
    info.message_slot = slot;
    info.slot_assignable = s.role == table::Role::Field && (s.only & 7) == 7 && (s.only >> 3) == 0;
  }

  const uint32_t sr_count = staging_count(codec, d);
  int64_t write_count = 0;
  const bool has_write_count = named_value(codec, d, "sr_write_count", &write_count);
  for (uint32_t k = 0; k < ins.operand_count; ++k) {
    const table::Operand& op = t.operands[ins.operand_first + k];
    if (op.slot == table::kNone) continue;
    const Slot& s = t.slot(ins, op.slot);
    const int64_t value = d.values[s.canon];
    switch (op.kind) {
      case OperandKind::Dest:
        info.dest.first = static_cast<uint8_t>(value);
        info.dest.count = s.align == 2 ? 2 : 1;   // a 64-bit result: dest_register_index "encoded align(2)"
        break;
      case OperandKind::StagingRead:
        info.staging_read.first = static_cast<uint8_t>(value);
        info.staging_read.count = static_cast<uint8_t>(sr_count);
        break;
      case OperandKind::StagingWrite:
        info.staging_write.first = static_cast<uint8_t>(value);
        info.staging_write.count = static_cast<uint8_t>(has_write_count ? (write_count & 7) + 1 : sr_count);
        break;
      case OperandKind::Source:
        if (is_source_kind(s.kind) && info.source_count < kMaxSources) {
          Source src = decode_source(static_cast<uint16_t>(value), info.fau_page, v15);
          src.wide = s.kind == Kind::Source64;
          info.sources[info.source_count++] = src;
        }
        break;
      case OperandKind::Label:
        info.has_label = true;
        info.label_bytes = value;
        break;
      default:
        break;
    }
  }

  const StringView update = named_symbol(codec, arch, d, "update");
  info.varying_load = !update.empty() && update != "none";
  info.updates_varying = update == "store" || update == "clobber";
  info.needs_helpers = named_symbol(codec, arch, d, "lod_mode").starts_with("computed") || name.starts_with("CLPER");
  *out = info;
  return true;
}

const char* instruction_error_name(InstructionError error) {
  static constexpr const char* kNames[] = {"none", "not decodable", "register out of range", "odd register pair", "unknown source coding",
                                           "bad special value", "FAU limits", "message slot", "destination byte", "hardware bug"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < 10 ? kNames[i] : "?";
}

InstructionCheck validate_instruction(const Codec& codec, uint8_t arch, uint64_t word, uint32_t registers) {
  InstructionCheck check;
  InstructionInfo info;
  if (!analyze(codec, arch, word, &info)) [[unlikely]] {
    check.error = InstructionError::NotDecodable;
    return check;
  }
  const table::TableSet& t = codec.tables();
  const Instruction& ins = t.instructions[info.index];

  if (!range_allowed(info.dest, arch, registers) || !range_allowed(info.staging_read, arch, registers) ||
      !range_allowed(info.staging_write, arch, registers)) [[unlikely]] {
    check.error = InstructionError::RegisterRange;
    return check;
  }
  if (info.dest.count == 2 && (info.dest.first & 1) != 0) [[unlikely]] {
    check.error = InstructionError::OddRegisterPair;
    return check;
  }
  for (uint32_t k = 0; k < info.source_count; ++k) {
    const Source& s = info.sources[k];
    if (s.kind == SourceKind::Unknown) [[unlikely]] {
      check.error = InstructionError::UnknownSource;
      return check;
    }
    if (s.kind == SourceKind::Register) {
      if (!range_allowed(RegisterRange{s.index, static_cast<uint8_t>(s.wide ? 2 : 1)}, arch, registers)) [[unlikely]] {
        check.error = InstructionError::RegisterRange;
        return check;
      }
      if (s.wide && (s.index & 1) != 0) [[unlikely]] {
        check.error = InstructionError::OddRegisterPair;
        return check;
      }
    }
    if (s.kind == SourceKind::Special && (special_name(s.page, s.index).empty() || !special_exists(s.page, s.index, arch))) [[unlikely]] {
      check.error = InstructionError::BadSpecial;
      return check;
    }
  }

  const FauUse use = !info.message ? FauUse::Arithmetic
                     : (info.role == Role::Atest || info.role == Role::Blend) ? FauUse::AtestOrBlend
                                                                                : FauUse::Message;
  check.fau = check_fau(ArrayView<const Source>(info.sources, info.source_count), use, arch);
  if (check.fau != FauError::None) [[unlikely]] {
    check.error = InstructionError::Fau;
    return check;
  }

  if (info.message_slot != kNoMessageSlot) {
    const bool fixed0 = info.role == Role::Atest || info.role == Role::ZsEmit;
    const bool ok = info.role == Role::Barrier ? info.message_slot == 7 : fixed0 ? info.message_slot == 0 : info.message_slot <= 2;
    if (!ok) [[unlikely]] {
      check.error = InstructionError::MessageSlot;
      return check;
    }
  }

  // v9 to v14: an instruction without a result has write width 3 in bits 47:46 (section 9.1). Message instructions whose byte is a staging control
  // (ATOM1 fixes "read" with no staging register) are not of that kind.
  if (!is_v15(arch) && !codec.slot_named(info.index, "staging_register_control_32").has_value()) {
    bool has_result = false;
    for (uint32_t k = 0; k < ins.operand_count; ++k) {
      const OperandKind kind = t.operands[ins.operand_first + k].kind;
      has_result = has_result || kind == OperandKind::Dest || kind == OperandKind::StagingRead || kind == OperandKind::StagingWrite;
    }
    if (!has_result && bits::field(word, 46, 2) != 3) [[unlikely]] {
      check.error = InstructionError::DestinationByte;
      return check;
    }
  }

  if (t.name(ins.name).starts_with("LD_PKA")) {
    DecodedWord d;
    if (codec.decode(word, arch, Optional<table::Unit>(), &d) == CodecStatus::Ok) {
      const StringView lane = named_symbol(codec, arch, d, "lane");
      if (lane == "b1" || lane == "b3") [[unlikely]] {
        check.error = InstructionError::HardwareBug;
        return check;
      }
    }
  }
  return check;
}

uint64_t nop_word(uint8_t arch, uint8_t flow) {
  if (is_v15(arch)) return 0x02A10000'01E000C0ULL | (uint64_t{flow & 15u} << 58);
  return 0x0000C000'00000000ULL | (uint64_t{flow & 15u} << 59);
}

Optional<uint64_t> with_field(const Codec& codec, uint8_t arch, uint64_t word, StringView name, int64_t value) {
  DecodedWord d;
  if (codec.decode(word, arch, Optional<table::Unit>(), &d) != CodecStatus::Ok) [[unlikely]] return {};
  const Optional<uint32_t> local = codec.slot_named(d.index, name);
  if (!local.has_value()) [[unlikely]] return {};
  const table::TableSet& t = codec.tables();
  d.values[t.slot(t.instructions[d.index], local.value()).canon] = value;
  uint64_t out = 0;
  if (codec.encode(d.index, arch, d.values, &out) != CodecStatus::Ok) [[unlikely]] return {};
  return Optional<uint64_t>(out);
}

Optional<uint64_t> with_flow(const Codec& codec, uint8_t arch, uint64_t word, uint8_t flow) {
  return with_field(codec, arch, word, "flow", flow);
}

Optional<uint32_t> resource_handle(uint32_t table, uint32_t index) {
  if (table >= 64 || index > 0xFFFFFF) [[unlikely]] return {};
  return Optional<uint32_t>((table << 24) | index);
}

Optional<uint8_t> fold_table(uint32_t table) {
  if (table < 12) return Optional<uint8_t>(static_cast<uint8_t>(table));
  if (table >= 60 && table < 64) return Optional<uint8_t>(static_cast<uint8_t>(table - 48));
  return {};
}

const char* layout_error_name(LayoutError error) {
  static constexpr const char* kNames[] = {"none", "out of memory", "constant pool without code", "all-zero program", "too large"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < 5 ? kNames[i] : "?";
}

LayoutError layout_program(ArrayView<const uint64_t> instructions, ArrayView<const uint8_t> pool, List<uint8_t>& out, ProgramLayout* layout) {
  out.clear();
  *layout = ProgramLayout();
  if (instructions.empty()) {
    if (!pool.empty()) [[unlikely]] return LayoutError::PoolWithoutCode;
    return LayoutError::None;   // an empty program stays empty
  }
  bool any = false;
  for (const uint64_t w : instructions) any = any || w != 0;
  if (!any) [[unlikely]] return LayoutError::AllZero;
  constexpr uint64_t kLimit = uint64_t{1} << 32;
  if (instructions.size() > kLimit / 8 || pool.size() > kLimit) [[unlikely]] return LayoutError::TooLarge;
  const uint64_t code = instructions.size() * 8;
  const uint64_t pool_offset = pool.empty() ? 0 : constant_pool_offset(instructions.size());
  const uint64_t end = pool.empty() ? code : pool_offset + pool.size();
  const uint64_t total = (end + kMinimumPadding + kProgramAlignment - 1) & ~uint64_t{kProgramAlignment - 1};
  if (total >= kLimit) [[unlikely]] return LayoutError::TooLarge;
  if (!out.resize(total)) [[unlikely]] return LayoutError::OutOfMemory;   // zero-filled
  ArrayView<uint8_t> bytes = out.view();
  for (uint64_t i = 0; i < instructions.size(); ++i) {
    const uint64_t w = instructions[i];
    for (uint32_t b = 0; b < 8; ++b) bytes[i * 8 + b] = static_cast<uint8_t>(w >> (8 * b));
  }
  if (!pool.empty()) (void)bytes.subview(pool_offset, pool.size()).copy_from(pool);   // (the size was made above)
  layout->code_bytes = static_cast<uint32_t>(code);
  layout->pool_offset = static_cast<uint32_t>(pool_offset);
  layout->pool_bytes = static_cast<uint32_t>(pool.size());
  layout->total_bytes = static_cast<uint32_t>(total);
  return LayoutError::None;
}

bool placement_ok(uint64_t address, uint64_t bytes, bool blend_shader) {
  const uint64_t align = blend_shader ? kBlendEntryAlignment : kProgramAlignment;
  if ((address & (align - 1)) != 0) return false;
  if (bytes == 0) return true;
  if (bytes - 1 > ~uint64_t{0} - address) return false;
  return (address >> 32) == ((address + bytes - 1) >> 32);
}

const char* program_error_name(ProgramError error) {
  static constexpr const char* kNames[] = {"none", "out of memory", "not decodable", "bad target", "offset out of range", "bound pair split",
                                           "not encodable"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < 7 ? kNames[i] : "?";
}

ProgramError resolve_targets(const Codec& codec, uint8_t arch, ArrayView<ProgramItem> items, uint32_t* failed) {
  const table::TableSet& t = codec.tables();
  for (uint64_t i = 0; i < items.size(); ++i) {
    ProgramItem& item = items[i];
    if (item.target == kNoTarget) continue;
    if (failed) *failed = static_cast<uint32_t>(i);
    if (item.target > items.size()) [[unlikely]] return ProgramError::BadTarget;
    DecodedWord d;
    if (codec.decode(item.word, arch, Optional<table::Unit>(), &d) != CodecStatus::Ok) [[unlikely]] return ProgramError::NotDecodable;
    const Instruction& ins = t.instructions[d.index];
    const Slot* label = nullptr;
    for (uint32_t k = 0; k < ins.operand_count; ++k) {
      const table::Operand& op = t.operands[ins.operand_first + k];
      if (op.kind == OperandKind::Label && op.slot != table::kNone) label = &t.slot(ins, op.slot);
    }
    if (!label) [[unlikely]] return ProgramError::BadTarget;
    d.values[label->canon] = (static_cast<int64_t>(item.target) - static_cast<int64_t>(i + 1)) * 8;
    if (codec.encode(d.index, arch, d.values, &item.word) != CodecStatus::Ok) [[unlikely]] return ProgramError::OffsetRange;
  }
  return ProgramError::None;
}

namespace {

constexpr uint8_t kGeneralSlots = 0x07;   // slots 0, 1, 2
constexpr uint8_t kWait0126 = 0x47;
constexpr uint8_t kWaitEverything = 0xC7;

bool is_wait_flow(uint8_t flow) { return flow <= flow::kWaitAll; }

struct OutItem {
  uint64_t word;
  uint32_t target;    // an input index (kNoTarget: none)
  uint8_t flags;
  uint8_t flow;
  bool message;
};

// The messages in flight inside one block: per slot, the registers they will write.
struct Pending {
  RegisterMask writes[8];
  uint8_t slots = 0;     // bit n: slot n has a message in flight
  uint8_t varying = 0;   // bit n: a varying load in flight on slot n

  uint8_t conflicts(const RegisterMask& reads, const RegisterMask& writes_of_next) const {
    uint8_t w = 0;
    for (uint32_t s = 0; s < 8; ++s)
      if (((slots >> s) & 1) != 0 && (writes[s].intersects(reads) || writes[s].intersects(writes_of_next))) w = static_cast<uint8_t>(w | (1u << s));
    return w;
  }
  // The slots a flow value waits for are drained.
  void drain(uint8_t flow_value) {
    const uint8_t mask = flow_waits(flow_value);
    for (uint32_t s = 0; s < 8; ++s)
      if (((mask >> s) & 1) != 0) writes[s] = RegisterMask();
    slots = static_cast<uint8_t>(slots & ~mask);
    varying = static_cast<uint8_t>(varying & ~mask);
  }
};

class Scheduler {
 public:
  Scheduler(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, const ScheduleOptions& options)
      : codec_(codec), arch_(arch), options_(options), allocator_(allocator), out_(allocator), in_to_out_(allocator), infos_(allocator), is_target_(allocator) {}

  ProgramError run(List<ProgramItem>& items, ScheduleStats* stats) {
    const uint64_t n = items.count();
    if (n >= kNoTarget) [[unlikely]] return ProgramError::BadTarget;
    if (!infos_.resize(n) || !is_target_.resize(n + 1) || !in_to_out_.resize(n + 1) || !out_.reserve(n + n / 4 + 4)) [[unlikely]]
      return ProgramError::OutOfMemory;
    for (uint64_t i = 0; i < n; ++i) {
      if (!analyze(codec_, arch_, items[i].word, &infos_[i])) [[unlikely]] return ProgramError::NotDecodable;
      const uint32_t target = items[i].target;
      if (target == kNoTarget) continue;
      if (target > n || !infos_[i].has_label) [[unlikely]] return ProgramError::BadTarget;
      is_target_[target] = 1;
    }
    const int64_t discard_at = discard_position(items);

    bool after_branch = false;
    for (uint64_t i = 0; i < n; ++i) {
      if (i > 0 && (is_target_[i] != 0 || after_branch)) block_first_ = out_.count();
      after_branch = false;
      in_to_out_[i] = static_cast<uint32_t>(out_.count());
      // No instruction needs helper threads: discard at the start (a branch back to the first instruction runs it again, which changes nothing).
      // Otherwise in front of the instruction the discard position names (a branch to that instruction lands on the discard).
      if (options_.fragment && (discard_at < 0 ? i == 0 : static_cast<int64_t>(i) == discard_at) && !emit_nop(flow::kDiscard)) [[unlikely]]
        return error_;
      if (!place(items[i], infos_[i])) [[unlikely]] return error_;

      const InstructionInfo& x = infos_[i];
      const bool branch = x.role == Role::Branch || x.role == Role::Jump;
      if (branch) {
        after_branch = true;
        continue;
      }
      if (i + 1 < n && is_target_[i + 1] != 0 && !fall_into_target()) [[unlikely]] return error_;
    }
    // The end of the program: a target there gets an instruction of its own.
    const bool tail_call = n > 0 && (items[n - 1].flags & kItemTailCall) != 0;
    if (n > 0 && is_target_[n] != 0) {
      const bool last_branch = infos_[n - 1].role == Role::Branch || infos_[n - 1].role == Role::Jump;
      if (!last_branch && !fall_into_target()) [[unlikely]] return error_;
      block_first_ = out_.count();
      in_to_out_[n] = static_cast<uint32_t>(out_.count());
      if (options_.fragment && discard_at == static_cast<int64_t>(n) && !emit_nop(flow::kDiscard)) [[unlikely]] return error_;
      if (options_.end && !emit_nop(flow::kEnd)) [[unlikely]] return error_;
    } else {
      const bool ends_on_branch = n > 0 && (infos_[n - 1].role == Role::Branch || infos_[n - 1].role == Role::Jump);
      if (options_.fragment && discard_at == static_cast<int64_t>(n)) {
        // The discard after the last instruction (in the branch's fall-through block when the program ends on a branch).
        if (ends_on_branch) block_first_ = out_.count();
        if (!emit_nop(flow::kDiscard)) [[unlikely]] return error_;
      }
      if (n > 0 && options_.end && !tail_call) {
        // A program that ends on a branch ends on a NOP after it (the branch's fall-through path); otherwise on its last instruction.
        if (ends_on_branch) block_first_ = out_.count();
        if (!finish_end()) [[unlikely]] return error_;
      }
      in_to_out_[n] = static_cast<uint32_t>(out_.count());
    }

    // The result, flows written into the words and targets mapped onto the new positions.
    List<ProgramItem> result(allocator_);
    if (!result.resize(out_.count())) [[unlikely]] return ProgramError::OutOfMemory;
    ScheduleStats s;
    for (uint64_t k = 0; k < out_.count(); ++k) {
      const OutItem& o = out_[k];
      ProgramItem& r = result[k];
      const Optional<uint64_t> w = with_flow(codec_, arch_, o.word, o.flow);
      if (!w.has_value()) [[unlikely]] return ProgramError::NotEncodable;
      r.word = w.value();
      r.flags = o.flags;
      r.target = o.target == kNoTarget ? kNoTarget : in_to_out_[o.target];
      s.waits += (o.flow != 0 && is_wait_flow(o.flow)) ? 1 : 0;
    }
    s.nops = nops_;
    const ProgramError resolved = resolve_targets(codec_, arch_, result.view());
    if (resolved != ProgramError::None) [[unlikely]] return resolved;
    // Copied back into the caller's list (which may use another allocator): room first, so that a failure leaves the input as it was.
    if (!items.reserve(result.count())) [[unlikely]] return ProgramError::OutOfMemory;
    items.clear();
    if (!items.append(result.view())) [[unlikely]] return ProgramError::OutOfMemory;
    if (stats) *stats = s;
    return ProgramError::None;
  }

 private:
  // Where the discard goes: in front of item p (p = items.count(): after the last one), the first point after the last instruction that needs
  // helper threads that every path through such an instruction reaches without running one again. It moves past every loop (a backward branch
  // from p or later to a target before p) and to the target of every forward branch that jumps over it (a branch before p to a target after p:
  // the end of an IF or ELSE block), so that no path to the end skips it. -1: no instruction needs helper threads.
  int64_t discard_position(const List<ProgramItem>& items) const {
    const uint64_t n = items.count();
    int64_t p = -1;
    for (uint64_t i = 0; i < n; ++i)
      if (infos_[i].needs_helpers || (items[i].flags & kItemNeedsHelpers) != 0) p = static_cast<int64_t>(i) + 1;
    if (p < 0) return p;
    for (bool moved = true; moved;) {
      moved = false;
      for (uint64_t b = 0; b < n; ++b) {
        const uint32_t target = items[b].target;
        const bool branch = infos_[b].role == Role::Branch || infos_[b].role == Role::Jump;
        if (!branch || target == kNoTarget) continue;
        const int64_t from = static_cast<int64_t>(b), to = static_cast<int64_t>(target);
        int64_t next = p;
        if (from >= p && to < p) next = from + 1;        // a loop around it
        else if (from < p && to > p) next = to;          // a jump over it
        if (next > p) {
          p = next;
          moved = true;
        }
      }
    }
    return p;
  }

  OutItem* last_in_block() { return out_.count() > block_first_ ? &out_[out_.count() - 1] : nullptr; }

  bool emit(const OutItem& item) {
    if (!out_.push_back(item)) [[unlikely]] return fail(ProgramError::OutOfMemory);
    return true;
  }

  // A NOP carrying `flow_value`. A wait owed to the instruction right after ATEST or BARRIER goes on it (or, when it carries a control value, on a NOP
  // of its own first).
  bool emit_nop(uint8_t flow_value) {
    if (out_.count() > 0 && (out_[out_.count() - 1].flags & kItemBoundToNext) != 0) [[unlikely]] return fail(ProgramError::BoundSplit);
    if (forced_ != 0) {
      const uint8_t owed = forced_;
      forced_ = 0;
      if (is_wait_flow(flow_value)) {
        flow_value = flow_for_waits(static_cast<uint8_t>(flow_waits(flow_value) | owed));
      } else if (!emit_nop(flow_for_waits(owed))) [[unlikely]] {
        return false;
      }
    }
    ++nops_;
    pending_.drain(flow_value);
    return emit(OutItem{nop_word(arch_, flow_value), kNoTarget, 0, flow_value, false});
  }

  // A wait the document puts on the instruction immediately before the next one: merged into the last instruction of the block when that one is
  // not a message and carries only waits, otherwise a NOP.
  bool wait_before(uint8_t slots) {
    if (slots == 0) return true;
    OutItem* p = last_in_block();
    if (p && !p->message && is_wait_flow(p->flow)) {
      p->flow = flow_for_waits(static_cast<uint8_t>(flow_waits(p->flow) | slots));
      pending_.drain(p->flow);
      return true;
    }
    return emit_nop(flow_for_waits(slots));
  }

  // A control value (reconverge) on the last instruction of the block when it has no flow yet, otherwise on a NOP.
  bool control_last(uint8_t control) {
    OutItem* p = last_in_block();
    if (p && p->flow == flow::kNone) {
      p->flow = control;
      return true;
    }
    return emit_nop(control);
  }

  bool place(const ProgramItem& item, const InstructionInfo& info) {
    InstructionInfo x = info;
    uint64_t word = item.word;
    if (x.message && x.slot_assignable && options_.assign_slots) {
      const Optional<uint64_t> w = with_field(codec_, arch_, word, "message_slot_index", rotation_);
      if (!w.has_value()) [[unlikely]] return fail(ProgramError::NotEncodable);
      word = w.value();
      x.message_slot = rotation_;
      rotation_ = static_cast<uint8_t>(rotation_ == 2 ? 0 : rotation_ + 1);
    }

    // Waits the document puts on the instruction before this one.
    uint8_t before = 0;
    switch (x.role) {
      case Role::Atest: before = kWait0126; break;
      case Role::ZsEmit: before = options_.blend_shader ? 0 : kWait0126; break;
      case Role::Blend:
      case Role::StTile:
      case Role::LdTile: before = options_.blend_shader ? 0 : kWaitEverything; break;
      case Role::Barrier: before = static_cast<uint8_t>(pending_.slots & kGeneralSlots); break;
      default: break;
    }
    if (!wait_before(before)) [[unlikely]] return false;
    const bool branch = x.role == Role::Branch || x.role == Role::Jump;
    if (branch && (item.flags & kItemUniform) == 0 && !control_last(flow::kReconverge)) [[unlikely]] return false;

    // Its own waits: what it reads or overwrites that a message in flight writes, the varying state, and at a branch everything in flight.
    uint8_t waits = static_cast<uint8_t>(forced_ | pending_.conflicts(reads_of(x), writes_of(x)));
    if (x.updates_varying) waits = static_cast<uint8_t>(waits | pending_.varying);
    if (branch) waits = static_cast<uint8_t>(waits | pending_.slots);
    forced_ = 0;
    const uint8_t flow_value = waits != 0 ? flow_for_waits(waits) : flow::kNone;
    pending_.drain(flow_value);
    if (!emit(OutItem{word, item.target, item.flags, flow_value, x.message})) [[unlikely]] return false;

    if (x.message && x.message_slot < 8) {
      const uint8_t bit = static_cast<uint8_t>(1u << x.message_slot);
      pending_.slots = static_cast<uint8_t>(pending_.slots | bit);
      pending_.writes[x.message_slot].merge(writes_of(x));
      if (x.varying_load) pending_.varying = static_cast<uint8_t>(pending_.varying | bit);
    }
    if (x.role == Role::Atest) forced_ = static_cast<uint8_t>(forced_ | 0x01);   // a wait on slot 0 right after ATEST
    if (x.role == Role::Barrier) forced_ = kWaitEverything;                     // flow 9 right after BARRIER
    return true;
  }

  // The block falls through into a branch target: drain what is in flight, then reconverge on its last instruction.
  bool fall_into_target() {
    if (!wait_before(static_cast<uint8_t>(pending_.slots | forced_))) [[unlikely]] return false;
    forced_ = 0;
    return control_last(flow::kReconverge);
  }

  bool finish_end() {
    if (forced_ != 0 && !emit_nop(flow_for_waits(forced_))) [[unlikely]] return false;
    forced_ = 0;
    OutItem* p = last_in_block();
    if (p) {
      const Optional<uint8_t> combined = combine_flow(p->flow, flow::kEnd, arch_);
      if (combined.has_value()) {
        p->flow = combined.value();
        return true;
      }
    }
    return emit_nop(flow::kEnd);
  }

  bool fail(ProgramError error) {
    error_ = error;
    return false;
  }

  const Codec& codec_;
  uint8_t arch_;
  const ScheduleOptions& options_;
  allocators::IAllocator& allocator_;
  List<OutItem> out_;
  List<uint32_t> in_to_out_;
  List<InstructionInfo> infos_;
  List<uint8_t> is_target_;
  Pending pending_;
  uint64_t block_first_ = 0;
  uint8_t forced_ = 0;
  uint8_t rotation_ = 0;
  uint32_t nops_ = 0;
  ProgramError error_ = ProgramError::OutOfMemory;
};

}  // namespace

ProgramError schedule_flow(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, List<ProgramItem>& items, const ScheduleOptions& options,
                           ScheduleStats* stats) {
  Scheduler scheduler(codec, arch, allocator, options);
  return scheduler.run(items, stats);
}

Optional<uint64_t> assemble_one(const Codec& codec, uint8_t arch, StringView text) {
  const ParsedInstruction parsed = parse_instruction(codec, arch, Optional<table::Unit>(), text);
  if (parsed.error != ParseError::None) [[unlikely]] return {};
  return Optional<uint64_t>(parsed.word);
}

ProgramError append_blend_call(const Codec& codec, uint8_t arch, List<ProgramItem>& items, const BlendCall& call) {
  if (call.render_target > 7 || items.count() >= kNoTarget - 3) [[unlikely]] return ProgramError::NotEncodable;
  const uint32_t first = static_cast<uint32_t>(items.count());
  char buffer[128];
  TextWriter text(ArrayView<char>(buffer, sizeof(buffer)));

  // BLEND: colour, descriptor of the render target, continue offset (resolved from the target), coverage (set below as a field).
  text.put("BLEND.slot0.v4.");
  text.put(call.register_format);
  text.put(" @r");
  text.put_unsigned(call.colour);
  text.put(", blend_descriptor_");
  text.put_unsigned(call.render_target);
  text.put(".w0, #0, r60");
  if (text.overflow()) [[unlikely]] return ProgramError::NotEncodable;
  Optional<uint64_t> blend = assemble_one(codec, arch, text.text());
  if (!blend.has_value()) {
    // Where vecsize is fixed by the opcode the syntax may not take it.
    text.clear();
    text.put("BLEND.slot0.");
    text.put(call.register_format);
    text.put(" @r");
    text.put_unsigned(call.colour);
    text.put(", blend_descriptor_");
    text.put_unsigned(call.render_target);
    text.put(".w0, #0, r60");
    blend = assemble_one(codec, arch, text.text());
  }
  if (!blend.has_value()) [[unlikely]] return ProgramError::NotEncodable;
  uint16_t coverage = 0;
  uint8_t page = 0;   // the blend descriptor is on FAU page 0
  if (!encode_source(call.coverage, is_v15(arch), &coverage, &page)) [[unlikely]] return ProgramError::NotEncodable;
  blend = with_field(codec, arch, blend.value(), "src2", coverage);
  if (!blend.has_value()) [[unlikely]] return ProgramError::NotEncodable;

  // The return address: PC (the address of the next instruction, the JUMP) + 8, or zero. IADD_IMM of the program counter is the ADR alias, whose
  // offset is a label: it names the instruction after the JUMP, so it stays right whatever the dependency pass inserts.
  const Optional<uint64_t> link = assemble_one(codec, arch, call.last ? StringView("MOV_IMM.i32 r48, #0") : StringView("ADR r48, #8"));
  if (!link.has_value()) [[unlikely]] return ProgramError::NotEncodable;

  // BRANCHZI: JUMP taken when the zero source equals zero, to the shader address in the descriptor's high word.
  text.clear();
  text.put("JUMP.not.absolute 0x0, blend_descriptor_");
  text.put_unsigned(call.render_target);
  text.put(".w1");
  Optional<uint64_t> jump = assemble_one(codec, arch, text.text());
  if (!jump.has_value()) {
    text.clear();
    text.put("JUMP.not 0x0, blend_descriptor_");
    text.put_unsigned(call.render_target);
    text.put(".w1");
    jump = assemble_one(codec, arch, text.text());
  }
  if (!jump.has_value()) [[unlikely]] return ProgramError::NotEncodable;

  if (!items.push_back(ProgramItem{blend.value(), first + 3, 0}) || !items.push_back(ProgramItem{link.value(), call.last ? kNoTarget : first + 3, 0}) ||
      !items.push_back(ProgramItem{jump.value(), kNoTarget, static_cast<uint8_t>(kItemUniform | (call.last ? kItemTailCall : 0))})) [[unlikely]] {
    while (items.count() > first) (void)items.remove_at(items.count() - 1);
    return ProgramError::OutOfMemory;
  }
  return ProgramError::None;
}

}  // namespace hardware::mali_isa::valhall
