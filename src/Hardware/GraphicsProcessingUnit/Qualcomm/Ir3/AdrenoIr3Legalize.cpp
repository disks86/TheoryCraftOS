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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Legalize.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

namespace hardware::adreno_ir3 {
namespace {

int64_t get(Encoding e, uint64_t word, Field f) {
  int64_t v = 0;
  return read_field(e, word, f, &v) ? v : 0;
}
bool has(Encoding e, uint64_t word, Field f) { return find_field(e, f, uses_bindless_layout(e, word)) != nullptr; }

// The word with one field set to `value` (unchanged when the encoding has no such field).
uint64_t with_field(Encoding e, uint64_t word, Field f, uint64_t value) {
  const FieldInfo* info = find_field(e, f, uses_bindless_layout(e, word));
  if (info == nullptr) return word;
  const uint64_t mask = (info->width >= 64 ? ~uint64_t{0} : (uint64_t{1} << info->width) - 1) << info->low;
  return (word & ~mask) | ((value << info->low) & mask);
}
bool flag(Encoding e, uint64_t word, Field f) { return get(e, word, f) != 0; }
uint64_t plain(Encoding e) { return kEncodingValue[static_cast<uint16_t>(e)]; }

uint8_t class_last(uint8_t reg) {
  switch (reg_class(reg)) {
    case RegClass::Gpr: return kRegSharedFirst - 1;
    case RegClass::Shared: return 0xdf;
    default: return reg;
  }
}

// --- effects ---------------------------------------------------------------------------------------------------------------------------

class EffectsBuilder {
 public:
  explicit EffectsBuilder(InstrEffects& e) : e_(e) {}

  void write(uint8_t reg, uint32_t count, bool half, bool advance = false, uint8_t cycle = 0) {
    add(e_.writes, e_.write_count, 4, reg, count, half, advance, cycle, 0, true);
  }
  void read(uint8_t reg, uint32_t count, bool half, uint8_t source, bool advance = false, uint8_t cycle = 0) {
    add(e_.reads, e_.read_count, 8, reg, count, half, advance, cycle, source, false);
  }
  void source(const Source& s, bool half, uint8_t number, bool advance, uint32_t count) {
    switch (s.kind) {
      case SrcKind::Gpr:
        read(static_cast<uint8_t>(s.reg), advance ? count : 1, half, number, advance);
        return;
      case SrcKind::Const:
        e_.reads_const = true;
        return;
      case SrcKind::RelativeGpr:
        e_.reads_any_gpr = true;
        read(kRegA0, 1, false, number);
        return;
      case SrcKind::RelativeConst:
        e_.reads_const = true;
        read(kRegA0, 1, false, number);
        return;
      case SrcKind::Immediate:
      case SrcKind::FloatLookup:
        return;
    }
  }

 private:
  void add(RegRun* runs, uint8_t& n, uint8_t cap, uint8_t reg, uint32_t count, bool half, bool advance, uint8_t cycle, uint8_t source,
           bool is_write) {
    const RegClass c = reg_class(reg);
    if (count == 0 || c == RegClass::Reserved || c == RegClass::NotUsed) return;   // nothing the hardware tracks
    const uint32_t last = class_last(reg);
    if (count > last - reg + 1u) count = last - reg + 1u;
    if (n >= cap) [[unlikely]] {
      // More register operands than the model holds: fall back to "any register", which only adds waits.
      if (is_write) e_.writes_any_gpr = true;
      else e_.reads_any_gpr = true;
      return;
    }
    RegRun& r = runs[n++];
    r.reg = reg;
    r.count = static_cast<uint8_t>(count);
    r.half = half;
    r.advance = advance;
    r.cycle = cycle;
    r.source = source;
  }

  InstrEffects& e_;
};

void cat1_effects(EffectsBuilder& b, InstrEffects& e, Encoding enc, uint64_t word, uint32_t repeat) {
  const OperandSizes sizes = operand_sizes(enc, word);
  switch (cat1_form(enc, word)) {
    case Cat1Form::Mov:
    case Cat1Form::Cov:
    case Cat1Form::Mova:
    case Cat1Form::Mova1: {
      if (get(enc, word, Field::DstRel)) {
        e.writes_any_gpr = true;
        b.read(kRegA0, 1, false, 1);
      } else {
        b.write(static_cast<uint8_t>(get(enc, word, Field::Dst)), repeat + 1, sizes.dst_half, true);
      }
      Source s;
      if (cat1_source(enc, word, &s)) b.source(s, sizes.src_half, 1, get(enc, word, Field::SrcR) != 0, repeat + 1);
      return;
    }
    case Cat1Form::MovaR: {
      b.write(kRegA0, 1, false);
      Source s;
      if (cat1_source(enc, word, &s)) b.source(s, sizes.src_half, 1, false, 1);
      return;
    }
    case Cat1Form::Movs:
      b.write(static_cast<uint8_t>(get(enc, word, Field::Dst)), repeat + 1, sizes.dst_half, true);
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src)), 1, sizes.src_half, 1);
      if (enc == Encoding::MovsA0) b.read(kRegA0, 1, false, 1);
      return;
    case Cat1Form::Movmsk:
      b.write(static_cast<uint8_t>(get(enc, word, Field::Dst)), repeat + 1, false, true);
      return;
    case Cat1Form::Swz:
      // Source n read and destination n written at cycle n (6.1).
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src0)), 1, sizes.src_half, 1, false, 0);
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src1)), 1, sizes.src_half, 1, false, 1);
      b.write(static_cast<uint8_t>(get(enc, word, Field::Dst0)), 1, sizes.dst_half, false, 0);
      b.write(static_cast<uint8_t>(get(enc, word, Field::Dst1)), 1, sizes.dst_half, false, 1);
      e.cycles = 2;
      return;
    case Cat1Form::Gat: {
      static constexpr Field kSrc[4] = {Field::Src0, Field::Src1, Field::Src2, Field::Src3};
      for (uint8_t i = 0; i < 4; ++i) b.read(static_cast<uint8_t>(get(enc, word, kSrc[i])), 1, sizes.src_half, 1, false, i);
      // The document gives no write cycle for the gathered vec4: taken as the last cycle (the latest, so the most delay).
      b.write(static_cast<uint8_t>(get(enc, word, Field::Dst0)), 4, sizes.dst_half, false, 3);
      e.cycles = 4;
      return;
    }
    case Cat1Form::Sct: {
      // The source vec4 is read from the first cycle (no cycle given: the earliest, so the most delay); destination n at cycle n.
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src0)), 4, sizes.src_half, 1, false, 0);
      static constexpr Field kDst[4] = {Field::Dst0, Field::Dst1, Field::Dst2, Field::Dst3};
      for (uint8_t i = 0; i < 4; ++i) b.write(static_cast<uint8_t>(get(enc, word, kDst[i])), 1, sizes.dst_half, false, i);
      e.cycles = 4;
      return;
    }
    case Cat1Form::NotCat1:
      return;
  }
}

void multisrc_effects(EffectsBuilder& b, Encoding enc, uint64_t word, Field field, Field r_field, bool half, uint8_t number, bool repeats,
                      uint32_t repeat) {
  Source s;
  if (!has(enc, word, field) || !decode_multisrc(static_cast<uint16_t>(get(enc, word, field)), &s)) return;
  b.source(s, half, number, repeats && get(enc, word, r_field) != 0, repeat + 1);
}

void cat3_src_effects(EffectsBuilder& b, uint8_t gen, Encoding enc, uint64_t word, Field field, Field r_field, bool half, uint8_t number,
                      bool repeats, uint32_t repeat) {
  Source s;
  if (!decode_cat3_src(gen, static_cast<uint16_t>(get(enc, word, field)), &s)) return;
  b.source(s, half, number, repeats && get(enc, word, r_field) != 0, repeat + 1);
}

void cat5_effects(EffectsBuilder& b, uint8_t gen, Encoding enc, uint64_t word) {
  const OperandSizes sizes = operand_sizes(enc, word);
  const uint32_t mask = static_cast<uint32_t>(get(enc, word, Field::Wrmask)) & 0xf;
  const bool rck = (get(enc, word, Field::Type) & 7) == 7;
  // The destination covers the components up to the highest one written (a superset: holes are not assumed to be compacted).
  if (has(enc, word, Field::Dst) && mask != 0) {
    b.write(static_cast<uint8_t>(get(enc, word, Field::Dst)), 32 - static_cast<uint32_t>(__builtin_clz(mask)), sizes.dst_half && !rck);
  }
  // The coordinate vectors: their length depends on the opcode and flags in ways the document leaves to the compiler, so up to 4
  // registers each are taken as read (a superset).
  if (has(enc, word, Field::Src1)) b.read(static_cast<uint8_t>(get(enc, word, Field::Src1)), 4, sizes.src_half, 1);
  if (has(enc, word, Field::Src2) && (get(enc, word, Field::Src2) != 0 || get(enc, word, Field::O) != 0)) {
    b.read(static_cast<uint8_t>(get(enc, word, Field::Src2)), 4, sizes.src_half, 2);
  }
  TextureSelect sel;
  if (cat5_texture_select(enc, gen, word, &sel) && sel.s2en) {
    if (sel.src3_is_register) b.read(sel.src3_reg, 2, !desc_mode_is_bindless(sel.mode), 3);
    if (desc_mode_uses_a1(sel.mode)) b.read(kRegA1, 1, false, 3);
  }
}

void cat6_effects(EffectsBuilder& b, InstrEffects& e, Encoding enc, uint64_t word) {
  const bool half = operand_sizes(enc, word).dst_half;
  const uint32_t size = static_cast<uint32_t>(get(enc, word, Field::Size));
  const uint8_t dst = static_cast<uint8_t>(get(enc, word, Field::Dst));
  switch (enc) {
    case Encoding::Ldg:
      b.write(dst, size, half);
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src1)), 2, false, 1);
      return;
    case Encoding::Stg:
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src3)), size, half, 3);
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src1)), 2, false, 1);
      return;
    case Encoding::Ldl:
    case Encoding::Ldp:
    case Encoding::Ldlw:
      b.write(dst, size, half);
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src)), 1, false, 1);
      return;
    case Encoding::Stl:
    case Encoding::Stp:
    case Encoding::Stlw:
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src)), size, half, 1);
      b.read(dst, 1, false, 2);   // DST is the address register of a store
      return;
    case Encoding::Ldlv:
      b.write(dst, size, half);
      return;
    case Encoding::Stc:
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src)), size, half, 1);
      if (get(enc, word, Field::Dst) & 0x100) b.read(kRegA1, 1, false, 2);
      e.writes_const = true;
      return;
    case Encoding::Stsc:
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src)), size, half, 1);
      e.writes_const = true;
      return;
    case Encoding::LdgK:
      b.read(static_cast<uint8_t>(get(enc, word, Field::Src1)), 2, false, 1);
      if (!get(enc, word, Field::LoadSizeIm)) b.read(static_cast<uint8_t>(get(enc, word, Field::LoadSize)), 1, false, 2);
      if (get(enc, word, Field::Dst) & 0x100) b.read(kRegA1, 1, false, 3);
      e.writes_const = true;
      return;
    case Encoding::LdcA6p:
    case Encoding::LdcK:
      if (enc == Encoding::LdcA6p) {
        b.write(dst, static_cast<uint32_t>(get(enc, word, Field::TypeSizeMinusOne)) + 1, half);
      } else {
        b.read(kRegA1, 1, false, 3);   // the destination is c[a1.x]
        e.writes_const = true;
      }
      if (!get(enc, word, Field::Src1Im)) b.read(static_cast<uint8_t>(get(enc, word, Field::Src1)), 1, false, 1);
      if (get(enc, word, Field::Mode) != 0) b.read(static_cast<uint8_t>(get(enc, word, Field::Ubo)), 1, false, 2);
      return;
    default:
      break;
  }
  // The other forms: every register field is taken as read and written, four registers each (a superset: their exact operand
  // lengths are not modelled), the cat6 sources only when their immediate bit is clear.
  const FieldInfo* fields[24] = {};
  const uint32_t n = layout_fields(enc, false, ArrayView<const FieldInfo*>(fields, 24));
  for (uint32_t i = 0; i < n && i < 24; ++i) {
    const FieldInfo& f = *fields[i];
    const uint8_t reg = static_cast<uint8_t>(get(enc, word, f.name));
    bool is_reg = f.type == FieldType::RegGpr || f.type == FieldType::Cat6SrcConstOrGpr;
    if (f.type == FieldType::Cat6Src || f.type == FieldType::Cat6SrcSp) {
      is_reg = (f.name == Field::Src1 && !get(enc, word, Field::Src1Im)) || (f.name == Field::Src2 && !get(enc, word, Field::Src2Im)) ||
               (f.name == Field::Uav && get(enc, word, Field::Mode) != 0 && !get(enc, word, Field::UavIm));
    }
    if (!is_reg) continue;
    b.read(reg, 4, half, 1);
    if (f.type == FieldType::RegGpr) b.write(reg, 4, half);
  }
}

}  // namespace

bool instruction_effects(const ChipInfo& chip, uint64_t word, InstrEffects* out) {
  const DecodeResult d = decode(word, chip.gen());
  if (d.status != DecodeStatus::Ok) [[unlikely]] return false;
  InstrEffects e;
  e.encoding = d.encoding;
  e.category = category_of(word);
  const Encoding enc = d.encoding;
  EffectsBuilder b(e);
  const uint32_t repeat = static_cast<uint32_t>(get(enc, word, Field::Repeat));
  switch (e.category) {
    case 0: {
      const uint8_t comps = cat0_condition_components(enc, word);
      for (uint8_t c = 0; c < 4; ++c)
        if (comps & (1u << c)) b.read(static_cast<uint8_t>(kRegP0 + c), 1, false, 1);
      e.cycles = static_cast<uint8_t>(enc == Encoding::Nop ? repeat + 1 : 1);
      break;
    }
    case 1:
      e.cycles = static_cast<uint8_t>(repeat + 1);
      cat1_effects(b, e, enc, word, repeat);
      break;
    case 2:
    case 3:
    case 4: {
      e.cycles = static_cast<uint8_t>(repeat + 1);
      const OperandSizes sizes = operand_sizes(enc, word);
      const uint32_t nop = nop_modifier(chip, enc, word);
      e.nops_after = static_cast<uint8_t>(nop);
      const bool repeats = repeat != 0;
      b.write(static_cast<uint8_t>(get(enc, word, Field::Dst)), repeat + 1, sizes.dst_half, true);
      if (e.category == 2) {
        multisrc_effects(b, enc, word, Field::Src1, Field::Src1R, sizes.src_half, 1, repeats, repeat);
        multisrc_effects(b, enc, word, Field::Src2, Field::Src2R, sizes.src_half, 2, repeats, repeat);
      } else if (e.category == 3) {
        cat3_src_effects(b, chip.gen(), enc, word, Field::Src1, Field::Src1R, sizes.src_half, 1, repeats, repeat);
        b.read(static_cast<uint8_t>(get(enc, word, Field::Src2)), repeats && get(enc, word, Field::Src2R) ? repeat + 1 : 1, sizes.src_half, 2,
               repeats && get(enc, word, Field::Src2R) != 0);
        cat3_src_effects(b, chip.gen(), enc, word, Field::Src3, Field::Src3R, sizes.src_half, 3, repeats, repeat);
      } else {
        multisrc_effects(b, enc, word, Field::Src, Field::SrcR, sizes.src_half, 1, repeats, repeat);
      }
      break;
    }
    case 5:
      cat5_effects(b, chip.gen(), enc, word);
      break;
    case 6:
      cat6_effects(b, e, enc, word);
      break;
    default:
      if (enc == Encoding::Alias) {
        const int64_t type = get(enc, word, Field::SrcRegType);
        const bool half = get(enc, word, Field::TypeSize) == 0;
        if (type == 0) b.read(static_cast<uint8_t>(get(enc, word, Field::Src)), 1, half, 1);
        if (type == 1) e.reads_const = true;
      }
      break;
  }
  const bool real_destination = !has(enc, word, Field::Dst) || e.category == 7 || get(enc, word, Field::Dst) != kRegNotUsed;
  e.result = result_sync(enc, real_destination);
  e.war = write_after_read_sync(enc);
  if (is_alu(enc)) {
    // ALU writes to shared registers are tracked by (ss) (6.1); the scalar ALU form reads only shared registers, constants and
    // immediates.
    bool writes_shared = false;
    for (uint8_t i = 0; i < e.write_count; ++i) writes_shared |= reg_class(e.writes[i].reg) == RegClass::Shared;
    if (writes_shared && chip.has(kFeatureSharedRegisters)) {
      e.result = Sync::Short;
      bool shared_sources = !e.reads_any_gpr;
      for (uint8_t i = 0; i < e.read_count; ++i) {
        const RegClass c = reg_class(e.reads[i].reg);
        shared_sources &= c == RegClass::Shared;
      }
      e.scalar_alu = shared_sources && chip.has(kFeatureScalarAlu);
    }
  }
  *out = e;
  return true;
}

const char* legalize_status_name(LegalizeStatus status) {
  switch (status) {
    case LegalizeStatus::Ok: return "ok";
    case LegalizeStatus::OutOfMemory: return "out of memory";
    case LegalizeStatus::BadInstruction: return "bad instruction";
    case LegalizeStatus::BadBranch: return "bad branch";
    case LegalizeStatus::NoEnd: return "no end";
    case LegalizeStatus::BranchOutOfRange: return "branch out of range";
    case LegalizeStatus::QuirkViolation: return "quirk violation";
    case LegalizeStatus::EarlyPreamble: return "early preamble";
    case LegalizeStatus::AliasTooLong: return "alias too long";
    case LegalizeStatus::NoFixedPoint: return "no fixed point";
  }
  return "unknown";
}

namespace {

// --- program structure ---------------------------------------------------------------------------------------------------------------

constexpr int32_t kNoTarget = -1;

struct Program {
  explicit Program(allocators::IAllocator& allocator) : encodings(allocator), targets(allocator) {}
  List<Encoding> encodings;
  List<int32_t> targets;   // the branch target of each instruction, kNoTarget for the others
};

LegalizeResult fail(LegalizeStatus status, uint32_t index) {
  LegalizeResult r;
  r.status = status;
  r.index = index;
  return r;
}

LegalizeResult analyse(const ChipInfo& chip, ArrayView<const uint64_t> words, Program& p) {
  p.encodings.clear();
  p.targets.clear();
  if (!p.encodings.reserve(words.size()) || !p.targets.reserve(words.size())) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  const int64_t n = static_cast<int64_t>(words.size());
  for (uint32_t i = 0; i < words.size(); ++i) {
    const DecodeResult d = decode(words[i], chip.gen());
    if (d.status != DecodeStatus::Ok) [[unlikely]] return fail(LegalizeStatus::BadInstruction, i);
    int32_t target = kNoTarget;
    if (is_branch(d.encoding)) {
      const int64_t t = static_cast<int64_t>(i) + get(d.encoding, words[i], Field::Immed);
      if (t < 0 || t > n) [[unlikely]] return fail(LegalizeStatus::BadBranch, i);
      target = static_cast<int32_t>(t);
    }
    if (!p.encodings.push_back(d.encoding) || !p.targets.push_back(target)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, i);
  }
  if (words.empty() || (p.encodings[words.size() - 1] != Encoding::End && p.encodings[words.size() - 1] != Encoding::Chsh)) [[unlikely]] {
    return fail(LegalizeStatus::NoEnd, static_cast<uint32_t>(words.size()));
  }
  return LegalizeResult{};
}

bool ends_flow(Encoding e) { return e == Encoding::End || e == Encoding::Ret || e == Encoding::Chsh || e == Encoding::Jump; }

// Branches that can take different directions in different fibers of a wave (6.3): the per-fiber conditions, and getone/getlast/shps,
// which send all fibers but one (or one cluster) to their target. bany, ball and brac are uniform; jump is unconditional.
bool divergent_branch(Encoding e) {
  return e == Encoding::Br || e == Encoding::Brao || e == Encoding::Braa || e == Encoding::Brax || e == Encoding::Getone ||
         e == Encoding::Getlast || e == Encoding::Shps;
}

// --- rewriting with branch fix-ups ------------------------------------------------------------------------------------------------------

class Rewriter {
 public:
  Rewriter(allocators::IAllocator& allocator, List<uint64_t>& out) : out_(out), start_(allocator), fixups_(allocator) {}

  [[nodiscard]] bool reset(uint32_t input_count) {
    out_.clear();
    start_.clear();
    fixups_.clear();
    return start_.resize(input_count + 1u) && out_.reserve(input_count + input_count / 4 + 8);
  }
  // Marks where input instruction `index` begins in the output (a branch to it lands here, before any inserted word).
  void begin(uint32_t index) { start_[index] = static_cast<uint32_t>(out_.count()); }
  [[nodiscard]] bool emit(uint64_t word, int32_t target) {
    if (target != kNoTarget && !fixups_.push_back(Fixup{static_cast<uint32_t>(out_.count()), static_cast<uint32_t>(target)})) [[unlikely]] {
      return false;
    }
    ++emitted_;
    return out_.push_back(word);
  }
  uint64_t& last() { return out_[out_.count() - 1]; }
  uint64_t size() const { return out_.count(); }
  uint32_t inserted(uint32_t input_count) const { return static_cast<uint32_t>(out_.count()) - input_count; }

  // Patches every branch for the new positions. False when an offset no longer fits.
  [[nodiscard]] LegalizeStatus finish(const ChipInfo& chip, uint32_t input_count) {
    start_[input_count] = static_cast<uint32_t>(out_.count());
    for (const Fixup& f : fixups_) {
      const int64_t offset = static_cast<int64_t>(start_[f.target]) - static_cast<int64_t>(f.at);
      if (!fits_signed(offset, chip.branch_immediate_bits)) [[unlikely]] return LegalizeStatus::BranchOutOfRange;
      out_[f.at] = (out_[f.at] & ~uint64_t{0xffffffff}) | (static_cast<uint64_t>(offset) & 0xffffffff);
    }
    return LegalizeStatus::Ok;
  }

 private:
  struct Fixup {
    uint32_t at;
    uint32_t target;
  };
  List<uint64_t>& out_;
  List<uint32_t> start_;
  List<Fixup> fixups_;
  uint64_t emitted_ = 0;
};

uint64_t nop_word(uint32_t slots) {
  uint64_t w = 0;
  (void)nop_for_slots(slots, &w);   // (1..6 by construction of every caller)
  return w;
}

// --- stage 1: structure ------------------------------------------------------------------------------------------------------------------

bool needs_helpers(Encoding e) {
  switch (e) {
    case Encoding::Sam: case Encoding::Samb: case Encoding::Getlod: case Encoding::Dsx: case Encoding::Dsy: case Encoding::Dsxpp1:
    case Encoding::Dsypp1: case Encoding::QuadShuffleBrcst: case Encoding::QuadShuffleHoriz: case Encoding::QuadShuffleVert:
    case Encoding::QuadShuffleDiag:
      return true;
    default:
      return false;
  }
}

bool is_varying_fetch(Encoding e) { return e == Encoding::BaryF || e == Encoding::FlatB || e == Encoding::Ldlv; }

bool is_tex_alias(Encoding e, uint64_t word) {
  return e == Encoding::Alias && get(e, word, Field::ScopeLo) == 0 && get(e, word, Field::ScopeHi) == 0;
}

struct Structure {
  explicit Structure(allocators::IAllocator& allocator) : divergent(allocator) {}
  List<bool> divergent;
  int32_t shps = -1, shpe = -1;
  uint32_t main_start = 0;   // the first instruction after the preamble (after shpe), 0 without a preamble
};

LegalizeResult find_structure(const ChipInfo& chip, ArrayView<const uint64_t> in, const Program& p, Structure& s) {
  const uint32_t n = static_cast<uint32_t>(in.size());
  if (!s.divergent.resize(n)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  for (uint32_t i = 0; i < n; ++i) {
    if (p.encodings[i] == Encoding::Shps && s.shps < 0) s.shps = static_cast<int32_t>(i);
    if (p.encodings[i] == Encoding::Shpe && s.shpe < 0) s.shpe = static_cast<int32_t>(i);
  }
  if (s.shpe >= 0) s.main_start = static_cast<uint32_t>(s.shpe) + 1;
  if ((s.shps >= 0 || s.shpe >= 0) && !chip.has(kFeaturePreamble)) [[unlikely]] {
    return fail(LegalizeStatus::EarlyPreamble, static_cast<uint32_t>(s.shps >= 0 ? s.shps : s.shpe));
  }
  // Divergent regions: the instructions a divergent branch skips (forward) or repeats (backward), the predicated ranges, and,
  // repeatedly, what a jump inside a divergent region skips.
  auto mark = [&](uint32_t from, uint32_t to, bool& changed) {
    for (uint32_t k = from; k < to && k < n; ++k) {
      if (!s.divergent[k]) {
        s.divergent[k] = true;
        changed = true;
      }
    }
  };
  bool changed = true;
  bool in_pred = false;
  bool unused = false;
  for (uint32_t i = 0; i < n; ++i) {
    const Encoding e = p.encodings[i];
    if (e == Encoding::Predt) in_pred = true;
    if (e == Encoding::Prede) in_pred = false;
    if (in_pred && e != Encoding::Predt) mark(i, i + 1, unused);
  }
  for (uint32_t round = 0; changed && round <= n + 1; ++round) {
    changed = false;
    for (uint32_t i = 0; i < n; ++i) {
      const int32_t t = p.targets[i];
      if (t == kNoTarget) continue;
      const bool divergent = divergent_branch(p.encodings[i]) || (p.encodings[i] == Encoding::Jump && s.divergent[i]);
      if (!divergent) continue;
      if (static_cast<uint32_t>(t) > i) {
        mark(i + 1, static_cast<uint32_t>(t), changed);
      } else {
        mark(static_cast<uint32_t>(t), i + 1, changed);
      }
    }
  }
  return LegalizeResult{};
}

// The first instruction at or after `from` that runs in uniform control flow and lies in the main shader (the final end always does).
uint32_t uniform_point(const Structure& s, uint32_t from, uint32_t n) {
  uint32_t i = from < s.main_start ? s.main_start : from;
  while (i < n - 1 && s.divergent[i]) ++i;
  return i < n ? i : n - 1;
}

// The checks of section 16 an instruction placement can fail, and the early preamble rules of 11.5.
LegalizeResult check_placement(const ChipInfo& chip, ArrayView<const uint64_t> in, const Program& p, const Structure& s) {
  const uint32_t n = static_cast<uint32_t>(in.size());
  bool after_mova = false, in_pred = false;
  uint32_t table_start = 0;
  bool in_table = false;
  for (uint32_t i = 0; i < n; ++i) {
    const Encoding e = p.encodings[i];
    const uint64_t w = in[i];
    if (e == Encoding::Predt || e == Encoding::Predf) in_pred = true;
    if (e == Encoding::Prede) in_pred = false;
    const bool tex_alias = is_tex_alias(e, w);
    if (tex_alias) {
      if (chip.quirk(kQuirkAliasAfterMova) && after_mova) [[unlikely]] return fail(LegalizeStatus::QuirkViolation, i);
      if (chip.quirk(kQuirkAliasInPredication) && in_pred) [[unlikely]] return fail(LegalizeStatus::QuirkViolation, i);
      if (!in_table) {
        in_table = true;
        table_start = i;
      }
      if (chip.quirk(kQuirkAliasHalfFullClash)) {
        // QCTDD07824087: a half and a full alias register with the same number in one table.
        const uint8_t dst = static_cast<uint8_t>(get(e, w, Field::Dst));
        const bool half = get(e, w, Field::TypeSize) == 0;
        for (uint32_t k = table_start; k < i; ++k) {
          if (!is_tex_alias(p.encodings[k], in[k])) continue;
          const uint8_t other = static_cast<uint8_t>(get(Encoding::Alias, in[k], Field::Dst));
          const bool other_half = get(Encoding::Alias, in[k], Field::TypeSize) == 0;
          if (other == dst && other_half != half) [[unlikely]] return fail(LegalizeStatus::QuirkViolation, i);
        }
      }
    } else if (category_of(w) == 5) {
      in_table = false;
    }
    if (category_of(w) == 1 && cat1_form(e, w) == Cat1Form::Mova) after_mova = true;
    if (flag(e, w, Field::Ul)) after_mova = false;
  }
  // The early preamble: everything before shps (11.5).
  if (s.shps > 0) {
    if (!chip.has(kFeatureEarlyPreamble)) [[unlikely]] return fail(LegalizeStatus::EarlyPreamble, 0);
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.shps); ++i) {
      const Encoding e = p.encodings[i];
      const uint32_t c = category_of(in[i]);
      if ((c == 5 || c == 6) && e != Encoding::Stc && e != Encoding::Stsc && e != Encoding::LdcA6p && e != Encoding::LdcK &&
          e != Encoding::LdgK) [[unlikely]] {
        return fail(LegalizeStatus::EarlyPreamble, i);
      }
      InstrEffects fx;
      if (!instruction_effects(chip, in[i], &fx)) [[unlikely]] return fail(LegalizeStatus::BadInstruction, i);
      if (fx.reads_any_gpr || fx.writes_any_gpr) [[unlikely]] {
        return fail(chip.quirk(kQuirkNoA0InEarlyPreamble) ? LegalizeStatus::QuirkViolation : LegalizeStatus::EarlyPreamble, i);
      }
      for (uint8_t k = 0; k < fx.read_count + fx.write_count; ++k) {
        const RegRun& r = k < fx.read_count ? fx.reads[k] : fx.writes[k - fx.read_count];
        const RegClass rc = reg_class(r.reg);
        if (rc == RegClass::Gpr || rc == RegClass::Predicate) [[unlikely]] return fail(LegalizeStatus::EarlyPreamble, i);
        if (rc == RegClass::A0 && chip.quirk(kQuirkNoA0InEarlyPreamble)) [[unlikely]] return fail(LegalizeStatus::QuirkViolation, i);
      }
    }
  }
  return LegalizeResult{};
}

// Rebuilds a samgq word as samgp<piece>, every field kept.
bool samgp_piece(const ChipInfo& chip, uint64_t word, uint32_t piece, uint64_t* out) {
  static constexpr Encoding kPieces[4] = {Encoding::Samgp0, Encoding::Samgp1, Encoding::Samgp2, Encoding::Samgp3};
  const bool bindless = uses_bindless_layout(Encoding::Samgq, word);
  const FieldInfo* fields[24] = {};
  const uint32_t n = layout_fields(Encoding::Samgq, bindless, ArrayView<const FieldInfo*>(fields, 24));
  FieldValue values[24] = {};
  uint32_t count = 0;
  for (uint32_t i = 0; i < n && i < 24; ++i) {
    int64_t v = 0;
    if (!read_field(Encoding::Samgq, word, fields[i]->name, &v)) [[unlikely]] return false;
    if (fields[i]->name == Field::Sy && piece >= 2) v = 1;
    values[count++] = {fields[i]->name, v};
  }
  return encode(kPieces[piece], chip.gen(), ArrayView<const FieldValue>(values, count), out) == EncodeStatus::Ok;
}

struct StructureInsertions {
  uint32_t ei_at = UINT32_MAX;        // the dummy (ss)bary.f (ei) goes before this input instruction
  int32_t ei_on = -1;                 // or (ei) is set on this bary.f
  uint32_t eq_at = UINT32_MAX;        // (eq)nop before this instruction
  uint32_t eolm_at = UINT32_MAX;      // (eolm) nop before this instruction
  uint32_t eogm_at = UINT32_MAX;      // (eogm) nop before this instruction
  bool single_alu_dummy = false;      // the QCTDD13523866 mov before end
  bool sy_nop_before_shpe = false;
  int32_t stsc_repeat = -1;           // repeat this stsc after an (ss)nop
  bool end_of_quad = false;
};

StructureInsertions plan_structure(const ChipInfo& chip, const LegalizeOptions& options, ArrayView<const uint64_t> in, const Program& p,
                                   const Structure& s) {
  StructureInsertions plan;
  const uint32_t n = static_cast<uint32_t>(in.size());
  const bool fragment = options.stage == ShaderStage::Fragment;
  const bool compute = options.stage == ShaderStage::Compute;
  if (fragment) {
    int32_t last = -1;
    for (uint32_t i = 0; i < n; ++i)
      if (is_varying_fetch(p.encodings[i])) last = static_cast<int32_t>(i);
    if (last < 0) {
      if (options.texture_prefetch) plan.ei_at = s.main_start;   // rule 3: the dummy at the start
    } else {
      const Encoding e = p.encodings[static_cast<uint32_t>(last)];
      const bool plain = e == Encoding::BaryF || (e == Encoding::FlatB && !chip.quirk(kQuirkFlatLastNeedsDummy));
      if (plain && !s.divergent[static_cast<uint32_t>(last)]) {
        plan.ei_on = last;
      } else {
        plan.ei_at = uniform_point(s, static_cast<uint32_t>(last) + 1, n);
      }
    }
    if (chip.has(kFeatureA6xxBase)) {
      int32_t helper = -1;
      for (uint32_t i = s.main_start; i < n; ++i)
        if (needs_helpers(p.encodings[i])) helper = static_cast<int32_t>(i);
      if (helper >= 0) {
        plan.eq_at = uniform_point(s, static_cast<uint32_t>(helper) + 1, n);
      } else {
        plan.end_of_quad = options.texture_prefetch && !chip.quirk(kQuirkPrefetchSamHelpers);
      }
    }
  }
  if ((fragment || compute) && chip.has(kFeatureA7xx)) {
    int32_t last6 = -1, last56 = -1;
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t c = category_of(in[i]);
      if (c == 6) last6 = static_cast<int32_t>(i);
      if (c == 5 || c == 6) last56 = static_cast<int32_t>(i);
    }
    if (last6 >= 0) plan.eolm_at = uniform_point(s, static_cast<uint32_t>(last6) + 1, n);
    if (last56 >= 0) plan.eogm_at = uniform_point(s, static_cast<uint32_t>(last56) + 1, n);
  }
  if (chip.quirk(kQuirkSingleAluConst)) {
    uint32_t alu = 0;
    bool reads_const = false;
    for (uint32_t i = s.main_start; i < n; ++i) {
      const uint32_t c = category_of(in[i]);
      if (c != 2 && c != 3) continue;
      ++alu;
      InstrEffects fx;
      reads_const = instruction_effects(chip, in[i], &fx) && fx.reads_const;
    }
    plan.single_alu_dummy = alu == 1 && reads_const;
  }
  if (s.shpe >= 0) {
    for (uint32_t i = 0; i < static_cast<uint32_t>(s.shpe); ++i) {
      const Encoding e = p.encodings[i];
      if (chip.quirk(kQuirkLdckHighConst) && e == Encoding::LdcK) plan.sy_nop_before_shpe = true;
      if (chip.generation == Generation::A8xx) {
        // A shared-register (uniform) result still outstanding at shpe.
        InstrEffects fx;
        if (instruction_effects(chip, in[i], &fx) && fx.result == Sync::Long) {
          for (uint8_t k = 0; k < fx.write_count; ++k) plan.sy_nop_before_shpe |= reg_class(fx.writes[k].reg) == RegClass::Shared;
        }
      }
      if (chip.quirk(kQuirkStscRepeat) && e == Encoding::Stsc) plan.stsc_repeat = static_cast<int32_t>(i);
    }
  }
  return plan;
}

LegalizeResult stage_structure(allocators::IAllocator& allocator, const ChipInfo& chip, const LegalizeOptions& options,
                               ArrayView<const uint64_t> in, List<uint64_t>& out, bool* end_of_quad) {
  Program p(allocator);
  if (const LegalizeResult r = analyse(chip, in, p); r.status != LegalizeStatus::Ok) return r;
  Structure s(allocator);
  if (const LegalizeResult r = find_structure(chip, in, p, s); r.status != LegalizeStatus::Ok) return r;
  if (const LegalizeResult r = check_placement(chip, in, p, s); r.status != LegalizeStatus::Ok) return r;
  const StructureInsertions plan = plan_structure(chip, options, in, p, s);
  *end_of_quad = plan.end_of_quad;
  const uint32_t n = static_cast<uint32_t>(in.size());
  const bool split_samgq = chip.quirk(kQuirkSplitSamgq) && options.stage != ShaderStage::Fragment && options.stage != ShaderStage::Compute;
  const bool lock_unlock = chip.quirk(kQuirkComputeLockUnlock) && options.stage == ShaderStage::Compute;
  Rewriter rw(allocator, out);
  if (!rw.reset(n)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  for (uint32_t i = 0; i < n; ++i) {
    rw.begin(i);
    const Encoding e = p.encodings[i];
    uint64_t w = in[i];
    bool ok = true;
    if (i == plan.ei_at) {
      Cat2 dummy;
      dummy.op = Encoding::BaryF;
      dummy.dst = kRegNotUsed;
      dummy.src1 = Source::immediate(0);
      dummy.src2 = Source::gpr(0);
      dummy.ei = true;
      dummy.flags.ss = true;
      uint64_t d = 0;
      if (build_cat2(chip, dummy, &d) != BuildStatus::Ok) [[unlikely]] return fail(LegalizeStatus::BadInstruction, i);
      ok &= rw.emit(d, kNoTarget);
    }
    if (i == plan.eq_at) ok &= rw.emit(with_field(Encoding::Nop, plain(Encoding::Nop), Field::Eq, 1), kNoTarget);
    if (i == plan.eolm_at || i == plan.eogm_at) {
      uint64_t nop = plain(Encoding::Nop);
      if (i == plan.eolm_at) nop = with_field(Encoding::Nop, nop, Field::Eolm, 1);
      if (i == plan.eogm_at) nop = with_field(Encoding::Nop, nop, Field::Eogm, 1);
      ok &= rw.emit(nop, kNoTarget);
    }
    if (e == Encoding::End && i == n - 1) {
      if (plan.single_alu_dummy) {
        Cat1Mov mov;
        mov.dst = 0;
        mov.src = Source::gpr(0);
        uint64_t d = 0;
        if (build_mov(chip, mov, &d) != BuildStatus::Ok) [[unlikely]] return fail(LegalizeStatus::BadInstruction, i);
        ok &= rw.emit(d, kNoTarget);
      }
      if (lock_unlock) {
        uint64_t lock = plain(Encoding::Lock);
        lock = with_field(Encoding::Lock, lock, Field::Ss, 1);
        lock = with_field(Encoding::Lock, lock, Field::Sy, 1);
        lock = with_field(Encoding::Lock, lock, Field::Jp, 1);
        ok &= rw.emit(lock, kNoTarget);
        ok &= rw.emit(plain(Encoding::Unlock), kNoTarget);
      }
    }
    if (e == Encoding::Shpe) {
      if (plan.sy_nop_before_shpe) ok &= rw.emit(with_field(Encoding::Nop, plain(Encoding::Nop), Field::Sy, 1), kNoTarget);
      w = with_field(e, with_field(e, w, Field::Ss, 1), Field::Sy, 1);   // shpe always carries (ss)(sy) (11.5)
    }
    if (options.stage == ShaderStage::Fragment && (e == Encoding::BaryF || e == Encoding::FlatB)) {
      w = with_field(e, w, Field::Ei, static_cast<int32_t>(i) == plan.ei_on ? 1 : 0);
    }
    if (e == Encoding::Samgq && split_samgq) {
      for (uint32_t piece = 0; piece < 4; ++piece) {
        uint64_t part = 0;
        if (!samgp_piece(chip, w, piece, &part)) [[unlikely]] return fail(LegalizeStatus::BadInstruction, i);
        ok &= rw.emit(part, kNoTarget);
      }
    } else {
      ok &= rw.emit(w, p.targets[i]);
    }
    if (static_cast<int32_t>(i) == plan.stsc_repeat) {
      ok &= rw.emit(with_field(Encoding::Nop, plain(Encoding::Nop), Field::Ss, 1), kNoTarget);
      ok &= rw.emit(w, kNoTarget);
    }
    if (e == Encoding::Predf && chip.quirk(kQuirkPredtfNop)) ok &= rw.emit(nop_word(4), kNoTarget);
    if (e == Encoding::Prede && chip.quirk(kQuirkPredeNop)) ok &= rw.emit(nop_word(6), kNoTarget);
    if (!ok) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, i);
  }
  if (const LegalizeStatus st = rw.finish(chip, n); st != LegalizeStatus::Ok) [[unlikely]] return fail(st, 0);
  return LegalizeResult{};
}

// --- stage 2: hazards --------------------------------------------------------------------------------------------------------------------

constexpr int32_t kNever = -64;
constexpr uint32_t kSlotCount = 513;       // full regids 0-255, separate half GPRs 256-511, 512: a GPR written through a0.x
constexpr uint32_t kAnySlot = 512;

enum SlotFlag : uint16_t {
  kAlu = 1u << 0,         // written by a fixed-latency (ALU) instruction at `written`
  kHalf = 1u << 1,        // written as a half value
  kFull = 1u << 2,        // written as a full value
  kScalar = 1u << 3,      // written by the scalar ALU
  kPendSs = 1u << 4,      // an (ss) result is outstanding
  kPendSy = 1u << 5,      // an (sy) result is outstanding
  kReadSs = 1u << 6,      // read late by an outstanding (ss)-class instruction
  kReadSy = 1u << 7,      // read late by an outstanding (sy) instruction
  kAluShared = 1u << 8,   // an ALU write to a shared register, tracked by (ss) except for a scalar-ALU consumer of the same size
};

struct Slot {
  int32_t written = kNever;
  uint16_t flags = 0;
};

struct HazardState {
  Slot slots[kSlotCount];
  bool const_ss = false;
  bool const_sy = false;
};

// Merges `from` into `into` (the worst case of both). True when `into` changed.
bool merge(HazardState& into, const HazardState& from) {
  bool changed = false;
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    Slot& a = into.slots[i];
    const Slot& b = from.slots[i];
    const int32_t written = a.written > b.written ? a.written : b.written;
    const uint16_t flags = static_cast<uint16_t>(a.flags | b.flags);
    changed |= written != a.written || flags != a.flags;
    a.written = written;
    a.flags = flags;
  }
  const bool cs = into.const_ss || from.const_ss, cy = into.const_sy || from.const_sy;
  changed |= cs != into.const_ss || cy != into.const_sy;
  into.const_ss = cs;
  into.const_sy = cy;
  return changed;
}

int32_t slot_of(bool merged, uint8_t reg, bool half) {
  switch (reg_class(reg)) {
    case RegClass::Gpr:
    case RegClass::Shared:
      if (!half) return reg;
      return merged ? merged_full_regid(reg) : 256 + reg;
    case RegClass::A0:
    case RegClass::A1:
    case RegClass::Predicate:
      return reg;
    default:
      return -1;
  }
}

bool is_gpr_slot(uint32_t slot) { return slot < kRegSharedFirst || (slot >= 256 && slot < 256u + kRegSharedFirst) || slot == kAnySlot; }

struct Blocks {
  explicit Blocks(allocators::IAllocator& allocator) : start(allocator), succ(allocator), targeted(allocator), block_of(allocator) {}
  List<uint32_t> start;        // first instruction of each block; one extra entry = n
  List<int32_t> succ;          // two successors per block (kNoTarget when none)
  List<bool> targeted;         // the block is a branch target (its first instruction takes (jp))
  List<uint32_t> block_of;     // instruction -> block
};

bool build_blocks(ArrayView<const uint64_t> words, const Program& p, Blocks& b) {
  const uint32_t n = static_cast<uint32_t>(words.size());
  List<bool>& leader = b.targeted;   // (reused as scratch, then rebuilt)
  if (!leader.resize(n + 1)) return false;
  leader[0] = true;
  for (uint32_t i = 0; i < n; ++i) {
    const int32_t t = p.targets[i];
    if (t != kNoTarget) {
      leader[static_cast<uint32_t>(t)] = true;
      leader[i + 1] = true;
    }
    if (ends_flow(p.encodings[i])) leader[i + 1] = true;
  }
  b.start.clear();
  for (uint32_t i = 0; i < n; ++i)
    if (leader[i] && !b.start.push_back(i)) return false;
  if (!b.start.push_back(n)) return false;
  const uint32_t blocks = static_cast<uint32_t>(b.start.count()) - 1;
  if (!b.block_of.resize(n + 1)) return false;
  for (uint32_t k = 0; k < blocks; ++k)
    for (uint32_t i = b.start[k]; i < b.start[k + 1]; ++i) b.block_of[i] = k;
  b.block_of[n] = blocks;
  b.targeted.clear();
  if (!b.targeted.resize(blocks) || !b.succ.resize(uint64_t{blocks} * 2)) return false;
  for (uint32_t k = 0; k < blocks; ++k) {
    const uint32_t last = b.start[k + 1] - 1;
    const Encoding e = p.encodings[last];
    const int32_t t = p.targets[last];
    b.succ[k * 2] = kNoTarget;
    b.succ[k * 2 + 1] = kNoTarget;
    if (t != kNoTarget && static_cast<uint32_t>(t) < n) {
      b.succ[k * 2] = static_cast<int32_t>(b.block_of[static_cast<uint32_t>(t)]);
    }
    if (!ends_flow(e) && last + 1 < n) b.succ[k * 2 + 1] = static_cast<int32_t>(k + 1);
  }
  for (uint32_t i = 0; i < n; ++i) {
    const int32_t t = p.targets[i];
    if (t != kNoTarget && static_cast<uint32_t>(t) < n) b.targeted[b.block_of[static_cast<uint32_t>(t)]] = true;
  }
  return true;
}

// Whether `e` is the piece of a split samgq that follows `prev` (samgp0 -> samgp1 -> samgp2 -> samgp3).
bool is_next_samgp_piece(Encoding prev, Encoding e) {
  return (prev == Encoding::Samgp0 && e == Encoding::Samgp1) || (prev == Encoding::Samgp1 && e == Encoding::Samgp2) ||
         (prev == Encoding::Samgp2 && e == Encoding::Samgp3);
}

class HazardPass {
 public:
  HazardPass(const ChipInfo& chip, ArrayView<const uint64_t> words, const Program& p, int32_t shps)
      : chip_(chip), words_(words), p_(p), shps_(shps), merged_(chip.has(kFeatureMergedRegisters)) {}

  // Runs block `k` from `state` (its entry state, updated to the exit state, made relative to the block's end). With `rw`, emits the
  // legalised words.
  [[nodiscard]] bool run_block(const Blocks& b, uint32_t k, HazardState& state, Rewriter* rw, uint32_t* inserted) {
    int32_t cycle = 0;
    bool first = true;
    int64_t prev_alu = -1;   // output index of the previous instruction of this block, when it can take (nopN)
    Encoding prev_enc = Encoding::Nop;
    for (uint32_t i = b.start[k]; i < b.start[k + 1]; ++i) {
      uint64_t w = words_[i];
      InstrEffects fx;
      if (!instruction_effects(chip_, w, &fx)) [[unlikely]] return false;
      const Encoding e = fx.encoding;
      bool need_ss = false, need_sy = false;
      int32_t stall = 0;
      // The four pieces of a split samgq write the same destination one after another; 6.1 gives them (sy) on samgp2/samgp3 only,
      // so the overwrite of the previous piece's destination is not a write-after-write hazard.
      const bool samgq_piece = !first && is_next_samgp_piece(prev_enc, e);
      check(state, fx, cycle, !samgq_piece, &stall, &need_ss, &need_sy);
      if (e == Encoding::End || e == Encoding::Chsh || e == Encoding::Chmask) {
        // Outputs must be in their registers when the stage ends: wait for every outstanding result.
        for (const Slot& s : state.slots) {
          need_ss |= (s.flags & (kPendSs | kAluShared | kReadSs)) != 0;
          need_sy |= (s.flags & (kPendSy | kReadSy)) != 0;
        }
        need_ss |= state.const_ss;
        need_sy |= state.const_sy;
      }
      const bool has_ss = has_ss_bit(e);
      need_ss &= !(has_ss && flag(e, w, Field::Ss));
      need_sy &= !flag(e, w, Field::Sy);
      const bool ss_nop = need_ss && !has_ss;
      const bool jp_nop = first && b.targeted[k] && e == Encoding::End && chip_.quirk(kQuirkNoJpOnEnd);
      if (rw) rw->begin(i);
      // The inserted slots: (nopN) on the previous ALU instruction when it fits, else nops (the first takes (ss) for cat5/cat6, and
      // (jp) at a branch target).
      bool jp_pending = first && b.targeted[k];
      const uint32_t before = static_cast<uint32_t>(stall);
      if (stall > 0 && stall <= 3 && prev_alu >= 0 && !ss_nop && rw) {
        uint64_t& prev = rw->last();
        if (set_nop_modifier(chip_, prev_enc, static_cast<uint32_t>(stall), &prev)) stall = 0;
      } else if (stall > 0 && stall <= 3 && prev_alu >= 0 && !ss_nop && !rw) {
        stall = 0;   // simulation: the same choice the emission makes (the previous word accepts (nopN) exactly when prev_alu is set)
      }
      uint32_t inserted_here = 0;
      bool ss_done = false;
      while (stall > 0 || (ss_nop && !ss_done) || (jp_nop && jp_pending)) {
        const uint32_t slots = stall > 6 ? 6 : stall > 0 ? static_cast<uint32_t>(stall) : 1;
        uint64_t nop = nop_word(slots);
        if (ss_nop && !ss_done) {
          nop = with_field(Encoding::Nop, nop, Field::Ss, 1);
          ss_done = true;
        }
        if (jp_pending) {
          nop = with_field(Encoding::Nop, nop, Field::Jp, 1);
          jp_pending = false;
        }
        if (rw && !rw->emit(nop, kNoTarget)) [[unlikely]] return false;
        ++inserted_here;
        stall -= static_cast<int32_t>(slots);
        if (stall < 0) stall = 0;
      }
      if (ss_nop) wait(state, true, false);
      const uint32_t nop_cycles = before > 0 ? before : 0;
      cycle += static_cast<int32_t>(nop_cycles) + static_cast<int32_t>(ss_nop && before == 0 ? 1 : 0) +
               static_cast<int32_t>(jp_nop && !ss_nop && before == 0 ? 1 : 0);
      if (need_ss && has_ss) w = with_field(e, w, Field::Ss, 1);
      if (need_sy) w = with_field(e, w, Field::Sy, 1);
      if (jp_pending) w = with_field(e, w, Field::Jp, 1);
      if (has_ss && flag(e, w, Field::Ss)) wait(state, true, false);
      if (flag(e, w, Field::Sy)) wait(state, false, true);
      if (rw) {
        if (!rw->emit(w, p_.targets[i])) [[unlikely]] return false;
        *inserted += inserted_here;
      }
      update(state, fx, cycle, static_cast<int32_t>(i) < shps_);
      cycle += fx.cycles + fx.nops_after;
      first = false;
      const uint32_t c = fx.category;
      // (nopN) shares its bits with (r) and needs REPEAT 0 (11.3): only a word with neither can take it later.
      prev_alu = (c == 2 || c == 3) && chip_.has(kFeatureA6xxBase) && get(e, w, Field::Repeat) == 0 && !flag(e, w, Field::Src1R) &&
                         !flag(e, w, Field::Src2R)
                     ? static_cast<int64_t>(i)
                     : -1;
      prev_enc = e;
    }
    // Relative to the block's end, so that the states of different paths can be merged.
    for (Slot& s : state.slots) {
      const int64_t rel = static_cast<int64_t>(s.written) - cycle;
      s.written = rel < kNever ? kNever : static_cast<int32_t>(rel);
    }
    return true;
  }

 private:
  void check_read(const HazardState& st, uint32_t slot, bool half, int32_t read_cycle, uint8_t source, const InstrEffects& fx, int32_t* stall,
                  bool* need_ss, bool* need_sy) const {
    const Slot& s = st.slots[slot];
    const bool same_size = half ? (s.flags & kFull) == 0 : (s.flags & kHalf) == 0;
    if (s.flags & kAlu) {
      DelayQuery q;
      q.producer = Encoding::AddF;   // any fixed-latency producer: the delay does not depend on which
      q.consumer = fx.encoding;
      q.source = source == 0 ? 1 : source;
      q.half_full_mismatch = merged_ && !same_size;
      q.address_register = slot == kRegA0 || slot == kRegA1;
      q.scalar_alu_same_size = fx.scalar_alu && (s.flags & kScalar) && same_size;
      const int32_t need = s.written + static_cast<int32_t>(required_delay(chip_, q)) + 1 - read_cycle;
      if (need > *stall) *stall = need;
    }
    *need_ss |= (s.flags & kPendSs) != 0;
    *need_sy |= (s.flags & kPendSy) != 0;
    if ((s.flags & kAluShared) && !(fx.scalar_alu && (s.flags & kScalar) && same_size)) *need_ss = true;
  }

  void check_write(const HazardState& st, uint32_t slot, bool* need_ss, bool* need_sy) const {
    const uint16_t f = st.slots[slot].flags;
    *need_ss |= (f & (kReadSs | kPendSs | kAluShared)) != 0;
    *need_sy |= (f & (kReadSy | kPendSy)) != 0;
  }

  void check(const HazardState& st, const InstrEffects& fx, int32_t cycle, bool check_writes, int32_t* stall, bool* need_ss,
             bool* need_sy) const {
    for (uint8_t r = 0; r < fx.read_count; ++r) {
      const RegRun& run = fx.reads[r];
      for (uint32_t k = 0; k < run.count; ++k) {
        const int32_t slot = slot_of(merged_, static_cast<uint8_t>(run.reg + k), run.half);
        if (slot < 0) continue;
        const int32_t rc = cycle + run.cycle + (run.advance ? static_cast<int32_t>(k) : 0);
        check_read(st, static_cast<uint32_t>(slot), run.half, rc, run.source, fx, stall, need_ss, need_sy);
        if (is_gpr_slot(static_cast<uint32_t>(slot))) check_read(st, kAnySlot, run.half, rc, run.source, fx, stall, need_ss, need_sy);
      }
    }
    for (uint32_t slot = 0; slot < kSlotCount; ++slot) {
      if (fx.reads_any_gpr && is_gpr_slot(slot)) check_read(st, slot, false, cycle, 1, fx, stall, need_ss, need_sy);
      if (check_writes && fx.writes_any_gpr && is_gpr_slot(slot)) check_write(st, slot, need_ss, need_sy);
    }
    for (uint8_t r = 0; check_writes && r < fx.write_count; ++r) {
      const RegRun& run = fx.writes[r];
      for (uint32_t k = 0; k < run.count; ++k) {
        const int32_t slot = slot_of(merged_, static_cast<uint8_t>(run.reg + k), run.half);
        if (slot >= 0) check_write(st, static_cast<uint32_t>(slot), need_ss, need_sy);
      }
    }
    if (fx.reads_const) {
      *need_ss |= st.const_ss;
      *need_sy |= st.const_sy;
    }
  }

  static void wait(HazardState& st, bool ss, bool sy) {
    const uint16_t clear = static_cast<uint16_t>((ss ? kPendSs | kReadSs | kAluShared : 0) | (sy ? kPendSy | kReadSy : 0));
    for (Slot& s : st.slots) s.flags = static_cast<uint16_t>(s.flags & ~clear);
    if (ss) st.const_ss = false;
    if (sy) st.const_sy = false;
  }

  void write_slot(HazardState& st, uint32_t slot, bool half, int32_t when, const InstrEffects& fx, bool early_preamble) const {
    Slot& s = st.slots[slot];
    const bool alu = is_alu(fx.encoding);
    uint16_t flags = static_cast<uint16_t>((alu ? kAlu : 0) | (half ? kHalf : kFull) | (fx.scalar_alu ? kScalar : 0));
    Sync sync = fx.result;
    if (early_preamble && slot == kRegA1) sync = Sync::Short;   // a1.x in an early preamble is tracked by (ss) (6.1)
    if (sync == Sync::Short) flags |= (alu && reg_class(static_cast<uint8_t>(slot)) == RegClass::Shared) ? kAluShared : kPendSs;
    if (sync == Sync::Long) flags |= kPendSy;
    if (alu && sync == Sync::Short && slot == kRegA1) flags |= kPendSs;
    const RegClass c = slot < 256 ? reg_class(static_cast<uint8_t>(slot)) : RegClass::Gpr;
    const bool partial = merged_ && half && (c == RegClass::Gpr || c == RegClass::Shared);
    if (partial) {
      // The other half of the full register keeps its own pending state.
      s.written = when > s.written ? when : s.written;
      s.flags = static_cast<uint16_t>((s.flags & ~(kReadSs | kReadSy)) | flags);
    } else {
      s.written = when;
      s.flags = flags;
    }
  }

  void update(HazardState& st, const InstrEffects& fx, int32_t cycle, bool early_preamble) const {
    // Late readers: their source registers stay "read" until the matching flag is waited for.
    if (fx.war != Sync::None) {
      const uint16_t mark = fx.war == Sync::Long ? kReadSy : kReadSs;
      for (uint8_t r = 0; r < fx.read_count; ++r) {
        const RegRun& run = fx.reads[r];
        for (uint32_t k = 0; k < run.count; ++k) {
          const int32_t slot = slot_of(merged_, static_cast<uint8_t>(run.reg + k), run.half);
          if (slot >= 0) st.slots[slot].flags = static_cast<uint16_t>(st.slots[slot].flags | mark);
        }
      }
      if (fx.reads_any_gpr) {
        for (uint32_t slot = 0; slot < kSlotCount; ++slot)
          if (is_gpr_slot(slot)) st.slots[slot].flags = static_cast<uint16_t>(st.slots[slot].flags | mark);
      }
    }
    for (uint8_t r = 0; r < fx.write_count; ++r) {
      const RegRun& run = fx.writes[r];
      for (uint32_t k = 0; k < run.count; ++k) {
        const int32_t slot = slot_of(merged_, static_cast<uint8_t>(run.reg + k), run.half);
        if (slot < 0) continue;
        write_slot(st, static_cast<uint32_t>(slot), run.half, cycle + run.cycle + (run.advance ? static_cast<int32_t>(k) : 0), fx, early_preamble);
      }
    }
    if (fx.writes_any_gpr) write_slot(st, kAnySlot, false, cycle + fx.cycles - 1, fx, early_preamble);
    if (fx.writes_const) {
      if (fx.result == Sync::Short) st.const_ss = true;
      if (fx.result == Sync::Long) st.const_sy = true;
    }
  }

  const ChipInfo& chip_;
  ArrayView<const uint64_t> words_;
  const Program& p_;
  int32_t shps_;
  bool merged_;
};

LegalizeResult stage_hazards(allocators::IAllocator& allocator, const ChipInfo& chip, ArrayView<const uint64_t> in, List<uint64_t>& out,
                             uint32_t* inserted) {
  Program p(allocator);
  if (const LegalizeResult r = analyse(chip, in, p); r.status != LegalizeStatus::Ok) return r;
  Blocks b(allocator);
  if (!build_blocks(in, p, b)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  int32_t shps = -1;
  for (uint32_t i = 0; i < in.size() && shps < 0; ++i)
    if (p.encodings[i] == Encoding::Shps) shps = static_cast<int32_t>(i);
  const uint32_t blocks = static_cast<uint32_t>(b.start.count()) - 1;
  List<HazardState> entry(allocator);
  List<bool> reached(allocator);
  if (!entry.resize(blocks) || !reached.resize(blocks)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  List<HazardState> scratch(allocator);
  if (!scratch.resize(1)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  HazardPass pass(chip, in, p, shps);
  reached[0] = true;
  // Fixed point: every block's entry state is the merge of its predecessors' exit states. The lattice (cycle stamps bounded below by
  // kNever and above by 0, flag bits only added) is finite, so the iteration ends; the bound guards against a modelling error.
  bool changed = true;
  uint32_t dummy = 0;
  const uint64_t bound = uint64_t{blocks} * 80 + 16;
  for (uint64_t round = 0; changed; ++round) {
    if (round > bound) [[unlikely]] return fail(LegalizeStatus::NoFixedPoint, 0);
    changed = false;
    for (uint32_t k = 0; k < blocks; ++k) {
      if (!reached[k]) continue;
      scratch[0] = entry[k];
      if (!pass.run_block(b, k, scratch[0], nullptr, &dummy)) [[unlikely]] return fail(LegalizeStatus::BadInstruction, b.start[k]);
      for (uint32_t s = 0; s < 2; ++s) {
        const int32_t next = b.succ[k * 2 + s];
        if (next == kNoTarget) continue;
        const uint32_t nk = static_cast<uint32_t>(next);
        if (!reached[nk]) {
          reached[nk] = true;
          entry[nk] = scratch[0];
          changed = true;
        } else {
          changed |= merge(entry[nk], scratch[0]);
        }
      }
    }
  }
  Rewriter rw(allocator, out);
  if (!rw.reset(static_cast<uint32_t>(in.size()))) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  for (uint32_t k = 0; k < blocks; ++k) {
    scratch[0] = entry[k];   // unreached blocks (dead code) start from the empty state
    if (!pass.run_block(b, k, scratch[0], &rw, inserted)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, b.start[k]);
  }
  if (const LegalizeStatus st = rw.finish(chip, static_cast<uint32_t>(in.size())); st != LegalizeStatus::Ok) [[unlikely]] return fail(st, 0);
  return LegalizeResult{};
}

// --- stage 3: alias tables within one instruction-cache line -----------------------------------------------------------------------------

constexpr uint32_t kCacheLineInstructions = 16;

LegalizeResult stage_alias_lines(allocators::IAllocator& allocator, const ChipInfo& chip, ArrayView<const uint64_t> in, List<uint64_t>& out,
                                 uint32_t* inserted) {
  Program p(allocator);
  if (const LegalizeResult r = analyse(chip, in, p); r.status != LegalizeStatus::Ok) return r;
  const uint32_t n = static_cast<uint32_t>(in.size());
  Rewriter rw(allocator, out);
  if (!rw.reset(n)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, 0);
  for (uint32_t i = 0; i < n; ++i) {
    const bool table_start = is_tex_alias(p.encodings[i], in[i]) && (i == 0 || !is_tex_alias(p.encodings[i - 1], in[i - 1]));
    rw.begin(i);
    if (table_start) {
      uint32_t j = i;
      while (j < n && category_of(in[j]) != 5) ++j;
      if (j < n) {
        const uint32_t length = j - i + 1;
        if (length > kCacheLineInstructions) [[unlikely]] return fail(LegalizeStatus::AliasTooLong, i);
        const uint64_t at = rw.size();
        if (at / kCacheLineInstructions != (at + length - 1) / kCacheLineInstructions) {
          const uint64_t pad = kCacheLineInstructions - at % kCacheLineInstructions;
          for (uint64_t k = 0; k < pad; ++k) {
            if (!rw.emit(kEncodingValue[static_cast<uint16_t>(Encoding::Nop)], kNoTarget)) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, i);
            ++*inserted;
          }
        }
      }
    }
    if (!rw.emit(in[i], p.targets[i])) [[unlikely]] return fail(LegalizeStatus::OutOfMemory, i);
  }
  if (const LegalizeStatus st = rw.finish(chip, n); st != LegalizeStatus::Ok) [[unlikely]] return fail(st, 0);
  return LegalizeResult{};
}

}  // namespace

LegalizeResult legalize(allocators::IAllocator& allocator, const ChipInfo& chip, const LegalizeOptions& options,
                        ArrayView<const uint64_t> in, List<uint64_t>& out) {
  List<uint64_t> structured(allocator);
  bool end_of_quad = false;
  LegalizeResult r = stage_structure(allocator, chip, options, in, structured, &end_of_quad);
  if (r.status != LegalizeStatus::Ok) return r;
  uint32_t inserted = static_cast<uint32_t>(structured.count() - in.size());
  const ArrayView<const uint64_t> structured_view(structured.count() ? &structured[0] : nullptr, structured.count());
  if (!chip.quirk(kQuirkAliasTexCacheLine)) {
    r = stage_hazards(allocator, chip, structured_view, out, &inserted);
    if (r.status != LegalizeStatus::Ok) return r;
  } else {
    List<uint64_t> hazards(allocator);
    r = stage_hazards(allocator, chip, structured_view, hazards, &inserted);
    if (r.status != LegalizeStatus::Ok) return r;
    const ArrayView<const uint64_t> hazards_view(hazards.count() ? &hazards[0] : nullptr, hazards.count());
    r = stage_alias_lines(allocator, chip, hazards_view, out, &inserted);
    if (r.status != LegalizeStatus::Ok) return r;
  }
  r.end_of_quad = end_of_quad;
  r.inserted = inserted;
  return r;
}

}  // namespace hardware::adreno_ir3
