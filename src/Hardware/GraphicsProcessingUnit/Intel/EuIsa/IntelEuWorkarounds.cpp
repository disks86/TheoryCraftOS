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

// Section 16 of docs/Hardware/Intel/ExecutionUnitIsa.md (checklist item J1).
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFlow.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"

namespace hardware::intel_eu {

namespace {

using P = Platform;

constexpr const char* kNames[kWorkaroundCount] = {
    "EOT register range", "Wa_220160235", "WaClearArfDependenciesBeforeEot", "CHV/BXT/GLK 64-bit limits",
    "replicated-data render target write", "Wa_1407528679", "Wa_14015360517", "Wa_22012725308", "Wa_22013689345", "Wa_14012437816",
    "Wa_18035690555", "Wa_14010017096", "Wa_14013672992", "Wa_22016140776", "Wa_1604601757", "Wa_16012383669", "Wa_18019110168",
    "Wa_16020916187", "Wa_1805992985", "Wa_14012688258", "Wa_14014063774", "Wa_14017468336", "Wa_22012766191",
    "Gen12.5 long-pipe SWSB code", "cr0 access", "Gen4/5 scratch write commit", "Gen6 MATH", "dword multiply", "sampler header DW2",
    "sampler state pointer low bits"};

bool tgl_family(Platform p) {
  return p == P::TigerLake || p == P::RocketLake || p == P::Dg1 || p == P::AlderLake || p == P::RaptorLake;
}
bool dg2_family(Platform p) { return p == P::Dg2 || p == P::AtsM; }
bool arrow_lake(Platform p) { return p == P::ArrowLakeS || p == P::ArrowLakeH || p == P::ArrowLakeU; }
bool xe2_xe3_list(Platform p) {
  return p == P::LunarLake || p == P::Battlemage || p == P::PantherLake || p == P::WildcatLake || p == P::NovaLakeU;
}

bool before_b0(const DeviceTraits& d) { return d.stepping < kSteppingB0; }

bool is_integer(Type t) { return !type_is_float(t); }
bool is_dword_int(Type t) { return t == Type::D || t == Type::UD; }
bool is_narrow_int(Type t) { return t == Type::W || t == Type::UW || t == Type::B || t == Type::UB; }

bool is_scalar_region(const Region& r) { return r.vstride == 0 && r.width == 1 && r.hstride == 0; }
bool is_contiguous_region(const Region& r) { return r.hstride == 1 && r.vstride == r.width; }

// A register source the pass may read through a different region (GRF, direct).
bool is_direct_grf(const Operand& o) { return o.file == RegFile::Grf && !o.indirect; }

Instruction plain(Mnemonic op, uint8_t exec_size) {
  Instruction x;
  x.op = op;
  x.exec_size = exec_size;
  return x;
}

// Byte stride of a source along the channels (0 for a scalar).
uint32_t source_byte_stride(const Operand& o) {
  if (o.file == RegFile::Immediate || is_scalar_region(o.region)) return 0;
  const uint32_t size = type_size(o.type) ? type_size(o.type) : 1u;
  if (o.region.width == 1) return uint32_t(o.region.vstride) * size;
  return uint32_t(o.region.hstride) * size;
}

// The packed region of `exec` elements of `type` on `g`: a row no wider than a register and 16 elements.
Region packed_region(Generation g, Type type, uint8_t exec) {
  if (exec <= 1) return kScalarRegion;
  const uint32_t size = type_size(type) ? type_size(type) : 1u;
  uint32_t w = exec;
  const uint32_t per_register = grf_bytes(g) / size;
  if (w > per_register) w = per_register;
  if (w > 16) w = 16;
  return Region{static_cast<uint8_t>(w), static_cast<uint8_t>(w), 1};
}

uint32_t registers_for(Generation g, uint32_t bytes) { return (bytes + grf_bytes(g) - 1) / grf_bytes(g); }

bool touches_cr0(const Instruction& inst) {
  auto cr0 = [](const Operand& o) { return o.file == RegFile::Arf && !o.indirect && (o.nr & 0xF0u) == arf::kControl; };
  return cr0(inst.dst) || cr0(inst.src[0]) || cr0(inst.src[1]) || cr0(inst.src[2]);
}

bool writes_accumulator(const Instruction& inst) {
  const Mnemonic m = inst.op;
  if (m == Mnemonic::Mac || m == Mnemonic::Mach || m == Mnemonic::Macl || m == Mnemonic::Addc || m == Mnemonic::Subb) return true;
  if (inst.acc_wr_control) return true;
  return inst.dst.file == RegFile::Arf && !inst.dst.indirect && (inst.dst.nr & 0xF0u) == arf::kAcc0;
}

bool is_flag_operand(const Operand& o) { return o.file == RegFile::Arf && !o.indirect && (o.nr & 0xF0u) == arf::kFlag0; }

// The flag registers an instruction writes and reads (bit n for fn).
void flag_use(const Instruction& inst, uint32_t& written, uint32_t& read) {
  if (inst.cond_modifier != 0 && !is_send(inst.op)) written |= 1u << (inst.flag_nr & 3u);
  if (inst.pred_control != 0) read |= 1u << (inst.flag_nr & 3u);
  if (is_flag_operand(inst.dst)) written |= 1u << (inst.dst.nr & 3u);
  for (const Operand& s : inst.src)
    if (is_flag_operand(s)) read |= 1u << (s.nr & 3u);
}

bool is_lsc_class(const DeviceTraits& device, const Instruction& inst, uint8_t sfid, LscOpClass cls) {
  if (!is_send(inst.op) || inst.send.sfid != sfid || inst.send.desc_is_reg) return false;
  const LscDescriptorFields f = parse_lsc_descriptor(device.generation, inst.send.desc);
  const Optional<LscOpClass> c = lsc_op_class(device.generation, f.opcode);
  return c.has_value() && c.value() == cls;
}

// Wa_22013689345: a UGM store whose L1 policy is neither streaming (L1S) nor write-through (L1WT), or a UGM atomic whose result is
// discarded. A register descriptor is unknown and counts.
bool needs_ugm_fence(const DeviceTraits& device, const Instruction& inst) {
  if (!is_send(inst.op) || inst.send.sfid != enums::kSfidUgm) return false;
  if (inst.send.desc_is_reg) return true;
  const Generation g = device.generation;
  const LscDescriptorFields f = parse_lsc_descriptor(g, inst.send.desc);
  const Optional<LscOpClass> c = lsc_op_class(g, f.opcode);
  if (!c.has_value()) return false;
  if (c.value() == LscOpClass::Store || c.value() == LscOpClass::StoreCmask || c.value() == LscOpClass::Block2dStore) {
    const uint8_t cache = f.cache;
    const bool streaming_or_wt = cache == enums::kLscCacheStoreL1wtL3uc || cache == enums::kLscCacheStoreL1wtL3wb ||
                                 cache == enums::kLscCacheStoreL1sL3uc || cache == enums::kLscCacheStoreL1sL3wb;
    return !streaming_or_wt;
  }
  if (c.value() == LscOpClass::Atomic) return f.rlen == 0 || inst.dst.file != RegFile::Grf;
  return false;
}

// Wa_18035690555: the pair rule for two consecutive instructions.
bool is_mul_family(Mnemonic m) { return m == Mnemonic::Mul || m == Mnemonic::Mac || m == Mnemonic::Mach || m == Mnemonic::Macl; }
bool is_mul_mac(Mnemonic m) { return m == Mnemonic::Mul || m == Mnemonic::Mac; }
bool is_mach_macl(Mnemonic m) { return m == Mnemonic::Mach || m == Mnemonic::Macl; }

bool needs_dummy_between(const DeviceTraits& device, const Instruction& a, const Instruction& b) {
  const Generation g = device.generation;
  if (source_count(g, a) < 2 || source_count(g, b) < 2) return false;
  const Pipe pa = execution_pipe(device, a), pb = execution_pipe(device, b);
  if (pa == Pipe::None || pa != pb) return false;
  const Operand& s1a = a.src[1];
  const Operand& s1b = b.src[1];
  if (!is_direct_grf(s1a) || !is_direct_grf(s1b) || s1a.nr != s1b.nr) return false;
  if ((is_mul_mac(a.op) && is_mach_macl(b.op)) || (is_mach_macl(a.op) && is_mul_mac(b.op))) return true;
  if (is_mul_family(a.op) || !is_mul_family(b.op)) return false;
  const bool flat = s1b.subnr == b.dst.subnr && is_contiguous_region(s1b.region);
  const bool earlier_scalar_or_strided = !is_contiguous_region(s1a.region);
  return flat && earlier_scalar_or_strided;
}

uint8_t any_predicate(uint8_t width) {
  switch (width) {
    case 8: return static_cast<uint8_t>(enums::kPredicateAny8h);
    case 16: return static_cast<uint8_t>(enums::kPredicateAny16h);
    case 32: return static_cast<uint8_t>(enums::kPredicateAny32h);
    default: return 0;
  }
}

// Moves an operand `elements` channels on (Gen6 MATH halves): `false` for an indirect operand.
[[nodiscard]] bool advance(Generation g, Operand& o, uint32_t elements, bool destination) {
  if (o.file == RegFile::Immediate) return true;
  if (o.file == RegFile::Arf && (o.nr & 0xF0u) == arf::kNull) return true;
  if (o.indirect) return false;
  const uint32_t size = type_size(o.type) ? type_size(o.type) : 1u;
  uint32_t bytes;
  if (destination) {
    bytes = elements * (o.hstride ? o.hstride : 1u) * size;
  } else {
    if (is_scalar_region(o.region)) return true;
    const uint32_t w = o.region.width ? o.region.width : 1u;
    bytes = ((elements / w) * o.region.vstride + (elements % w) * o.region.hstride) * size;
  }
  const uint32_t total = o.subnr + bytes;
  o.nr = static_cast<uint16_t>(o.nr + total / grf_bytes(g));
  o.subnr = static_cast<uint8_t>(total % grf_bytes(g));
  return true;
}

// The GRF range [first, last] of a destination or a register source of `exec` channels.
struct RegRange {
  uint32_t first = 0, last = 0;
  bool valid = false;
};
RegRange range_of(Generation g, const Operand& o, uint32_t exec, bool destination) {
  RegRange r;
  if (!is_direct_grf(o) && !(o.file == RegFile::Mrf && !o.indirect)) return r;
  const uint32_t size = type_size(o.type) ? type_size(o.type) : 1u;
  uint32_t span;
  if (destination) {
    span = ((exec - 1) * (o.hstride ? o.hstride : 1u) + 1) * size;
  } else {
    const uint32_t w = o.region.width ? o.region.width : 1u;
    const uint32_t rows = (exec + w - 1) / w;
    span = ((rows - 1) * o.region.vstride + (w - 1) * o.region.hstride + 1) * size;
  }
  const uint32_t start = uint32_t(o.nr) * grf_bytes(g) + o.subnr;
  r.first = start / grf_bytes(g);
  r.last = (start + span - 1) / grf_bytes(g);
  r.valid = true;
  return r;
}
bool overlaps(const RegRange& a, const RegRange& b) { return a.valid && b.valid && a.first <= b.last && b.first <= a.last; }

struct Pass {
  const DeviceTraits& device;
  Generation g;
  const WorkaroundOptions& options;
  List<Instruction>& out;
  WorkaroundReport& report;
  uint32_t index = 0;            // the input instruction being rewritten
  uint32_t scratch_used = 0;     // temporaries taken for this instruction

  bool applies(Workaround w) const { return workaround_applies(device, w); }
  void note(Workaround w) { report.applied |= 1u << static_cast<uint8_t>(w); }

  [[nodiscard]] Optional<uint16_t> take(uint32_t registers) {
    if (registers > options.scratch_count || scratch_used > options.scratch_count - registers) [[unlikely]]
      return {};
    const uint16_t nr = static_cast<uint16_t>(options.scratch_first + scratch_used);
    scratch_used += registers;
    return nr;
  }

  [[nodiscard]] WorkaroundStatus push(const Instruction& inst) {
    if (applies(Workaround::Wa16012383669) && has_subdword_integer_region_restriction(inst)) [[unlikely]]
      return WorkaroundStatus::RegionRestricted;
    if (applies(Workaround::Wa18035690555) && out.count() != 0 && needs_dummy_between(device, out[out.count() - 1], inst)) {
      Instruction dummy = plain(Mnemonic::Mov, 1);
      dummy.no_mask = true;
      dummy.dst = null_operand(Type::UD);
      dummy.src[0] = immediate(Type::UD, 0);
      if (!out.push_back(dummy)) [[unlikely]]
        return WorkaroundStatus::OutOfMemory;
      note(Workaround::Wa18035690555);
    }
    if (!out.push_back(inst)) [[unlikely]]
      return WorkaroundStatus::OutOfMemory;
    return WorkaroundStatus::Ok;
  }

  // MOV tmp, src with the masking of `like`; returns the source that reads tmp back.
  [[nodiscard]] WorkaroundStatus copy_source(const Instruction& like, Operand& src) {
    const bool scalar = src.file == RegFile::Immediate || is_scalar_region(src.region) || like.exec_size == 1;
    const uint8_t exec = scalar ? 1 : like.exec_size;
    const uint32_t size = type_size(src.type) ? type_size(src.type) : 1u;
    const Optional<uint16_t> t = take(registers_for(g, uint32_t(exec) * size));
    if (!t.has_value()) [[unlikely]]
      return WorkaroundStatus::NeedsScratch;
    Instruction mov = plain(Mnemonic::Mov, exec);
    mov.no_mask = scalar ? true : like.no_mask;
    mov.compression = scalar ? 0 : like.compression;
    mov.channel_offset = scalar ? 0 : like.channel_offset;
    mov.dst = grf_dst(t.value(), 0, src.type, 1);
    mov.src[0] = src;
    const WorkaroundStatus s = push(mov);
    if (s != WorkaroundStatus::Ok) [[unlikely]]
      return s;
    src = grf(t.value(), 0, src.type, scalar ? kScalarRegion : packed_region(g, src.type, exec));
    return WorkaroundStatus::Ok;
  }

  // Gen6 MATH: no immediate, scalar or strided sources, no source modifiers, no SIMD16 (section 16).
  [[nodiscard]] WorkaroundStatus gen6_math(const Instruction& inst, bool& done) {
    done = false;
    if (g != Generation::Gen6 || inst.op != Mnemonic::Math) return WorkaroundStatus::Ok;
    const uint32_t sources = source_count(g, inst);
    auto needs_copy = [&](const Instruction& x, const Operand& s) {
      if (s.file == RegFile::Arf && (s.nr & 0xF0u) == arf::kNull) return false;   // the unused source of a one-operand function
      if (s.file == RegFile::Immediate || s.negate || s.abs) return true;
      if (x.exec_size == 1) return false;
      return !is_contiguous_region(s.region);
    };
    const uint32_t halves = inst.exec_size == 16 ? 2u : 1u;
    Instruction part[2] = {inst, inst};
    bool changed = halves == 2;
    for (uint32_t h = 0; h < halves; ++h) {
      if (halves == 2) {
        part[h].exec_size = 8;
        part[h].compression = static_cast<uint8_t>(h);   // first half, then "second half"
        if (!advance(g, part[h].dst, 8 * h, true)) [[unlikely]]
          return WorkaroundStatus::Unsupported;
        for (uint32_t s = 0; s < sources; ++s)
          if (!advance(g, part[h].src[s], 8 * h, false)) [[unlikely]]
            return WorkaroundStatus::Unsupported;
      }
      for (uint32_t s = 0; s < sources; ++s) changed |= needs_copy(part[h], part[h].src[s]);
    }
    if (!changed) return WorkaroundStatus::Ok;
    // The first half must not overwrite what the second half still reads.
    if (halves == 2) {
      const RegRange d0 = range_of(g, part[0].dst, 8, true);
      for (uint32_t s = 0; s < sources; ++s)
        if (!needs_copy(part[1], part[1].src[s]) && overlaps(d0, range_of(g, part[1].src[s], 8, false))) [[unlikely]]
          return WorkaroundStatus::Unsupported;
    }
    // Copies of both halves first (the first half's result may overwrite a source of the second).
    for (uint32_t h = 0; h < halves; ++h)
      for (uint32_t s = 0; s < sources; ++s)
        if (needs_copy(part[h], part[h].src[s])) {
          const WorkaroundStatus st = copy_source(part[h], part[h].src[s]);
          if (st != WorkaroundStatus::Ok) [[unlikely]]
            return st;
        }
    for (uint32_t h = 0; h < halves; ++h) {
      const WorkaroundStatus st = push(part[h]);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return st;
    }
    note(Workaround::Gen6Math);
    done = true;
    return WorkaroundStatus::Ok;
  }

  // A word half of a dword operand (lo: bits 15:0, hi: bits 31:16).
  [[nodiscard]] bool word_half(const Operand& x, bool high, Operand& out_word) const {
    out_word = x;
    out_word.type = Type::UW;
    if (x.file == RegFile::Immediate) {
      const uint32_t v = static_cast<uint32_t>(x.imm);
      out_word.imm = high ? (v >> 16) : (v & 0xFFFFu);
      return true;
    }
    out_word.subnr = static_cast<uint8_t>(x.subnr + (high ? 2 : 0));
    if (!is_scalar_region(x.region)) {
      if (x.region.vstride > 16 || x.region.hstride > 4) return false;   // doubled strides beyond the encodable ones
      out_word.region = Region{static_cast<uint8_t>(x.region.vstride * 2), x.region.width, static_cast<uint8_t>(x.region.hstride * 2)};
    }
    return true;
  }

  // Dword multiply on parts that read only 16 bits of one MUL source (section 16): two 32x16 MULs and a word ADD, no accumulator.
  [[nodiscard]] WorkaroundStatus dword_multiply(Instruction& inst, bool& done) {
    done = false;
    if (inst.op != Mnemonic::Mul || !applies(Workaround::DwordMultiply)) return WorkaroundStatus::Ok;
    if (!is_dword_int(inst.dst.type) || !is_dword_int(inst.src[0].type) || !is_dword_int(inst.src[1].type)) return WorkaroundStatus::Ok;
    const uint32_t pos16 = g >= Generation::Gen7 ? 1u : 0u;   // the source MUL reads 16 bits of
    Operand x = inst.src[pos16], y = inst.src[1 - pos16];
    // A 16-bit immediate needs a single MUL.
    if (x.file == RegFile::Immediate && !x.negate && !x.abs) {
      const uint32_t v = static_cast<uint32_t>(x.imm);
      const int32_t sv = static_cast<int32_t>(v);
      if ((x.type == Type::UD && v <= 0xFFFFu) || (x.type == Type::D && sv >= -32768 && sv <= 32767)) {
        inst.src[pos16] = immediate(x.type == Type::UD ? Type::UW : Type::W, v & 0xFFFFu);
        note(Workaround::DwordMultiply);
        return WorkaroundStatus::Ok;
      }
    }
    if (inst.saturate || inst.acc_wr_control || inst.align16 || x.abs || x.indirect || y.indirect ||
        (x.file == RegFile::Immediate && x.negate)) [[unlikely]]
      return WorkaroundStatus::Unsupported;
    if (x.negate) {
      // -(x) * y == x * -(y) modulo 2^32: move the negation to the source that is not split.
      x.negate = false;
      if (y.file == RegFile::Immediate) y.imm = static_cast<uint32_t>(0u - static_cast<uint32_t>(y.imm));
      else y.negate = !y.negate;
    }
    Operand lo_word, hi_word;
    if (!word_half(x, false, lo_word) || !word_half(x, true, hi_word)) [[unlikely]]
      return WorkaroundStatus::Unsupported;
    const uint32_t regs = registers_for(g, uint32_t(inst.exec_size) * 4u);
    const Optional<uint16_t> lo = take(regs);
    const Optional<uint16_t> hi = take(regs);
    if (!lo.has_value() || !hi.has_value()) [[unlikely]]
      return WorkaroundStatus::NeedsScratch;
    Instruction base = inst;
    base.cond_modifier = 0;
    base.saturate = false;
    Instruction m1 = base, m2 = base;
    m1.dst = grf_dst(lo.value(), 0, Type::UD);
    m1.src[pos16] = lo_word;
    m1.src[1 - pos16] = y;
    m2.dst = grf_dst(hi.value(), 0, Type::UD);
    m2.src[pos16] = hi_word;
    m2.src[1 - pos16] = y;
    // lo.hi_word += hi.lo_word: the high half of the product's low 32 bits.
    Instruction add = base;
    add.op = Mnemonic::Add;
    const uint8_t w = inst.exec_size == 1 ? 1 : (inst.exec_size < 8 ? inst.exec_size : 8);
    const Region words = inst.exec_size == 1 ? kScalarRegion : Region{static_cast<uint8_t>(w * 2), w, 2};
    add.dst = grf_dst(lo.value(), 2, Type::UW, 2);
    add.src[0] = grf(lo.value(), 2, Type::UW, words);
    add.src[1] = grf(hi.value(), 0, Type::UW, words);
    add.src[2] = Operand{};
    Instruction mov = inst;
    mov.op = Mnemonic::Mov;
    mov.src[0] = grf(lo.value(), 0, Type::UD, packed_region(g, Type::UD, inst.exec_size));
    mov.src[1] = Operand{};
    mov.src[2] = Operand{};
    const Instruction seq[4] = {m1, m2, add, mov};
    for (const Instruction& s : seq) {
      const WorkaroundStatus st = push(s);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return st;
    }
    note(Workaround::DwordMultiply);
    done = true;
    return WorkaroundStatus::Ok;
  }

  // Wa_1604601757: a multiply of a dword by a narrower integer takes no source modifiers.
  [[nodiscard]] WorkaroundStatus mul_modifiers(Instruction& inst) {
    if (inst.op != Mnemonic::Mul || !applies(Workaround::Wa1604601757)) return WorkaroundStatus::Ok;
    const Type t0 = inst.src[0].type, t1 = inst.src[1].type;
    if (!((is_dword_int(t0) && is_narrow_int(t1)) || (is_narrow_int(t0) && is_dword_int(t1)))) return WorkaroundStatus::Ok;
    for (uint32_t s = 0; s < 2; ++s) {
      Operand& src = inst.src[s];
      if (!src.negate && !src.abs) continue;
      if (src.file == RegFile::Immediate) [[unlikely]]
        return WorkaroundStatus::Unsupported;   // immediates carry no modifiers
      const WorkaroundStatus st = copy_source(inst, src);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return st;
      note(Workaround::Wa1604601757);
    }
    return WorkaroundStatus::Ok;
  }

  // Wa_22016140776: no scalar region on a half-float MATH source.
  [[nodiscard]] WorkaroundStatus math_half_scalar(Instruction& inst) {
    if (inst.op != Mnemonic::Math || !applies(Workaround::Wa22016140776) || inst.exec_size == 1) return WorkaroundStatus::Ok;
    const uint32_t sources = source_count(g, inst);
    for (uint32_t s = 0; s < sources; ++s) {
      Operand& src = inst.src[s];
      if (src.type != Type::HF || src.file != RegFile::Grf || !is_scalar_region(src.region)) continue;
      const Optional<uint16_t> t = take(registers_for(g, uint32_t(inst.exec_size) * 2u));
      if (!t.has_value()) [[unlikely]]
        return WorkaroundStatus::NeedsScratch;
      Instruction mov = plain(Mnemonic::Mov, inst.exec_size);
      mov.no_mask = inst.no_mask;
      mov.channel_offset = inst.channel_offset;
      mov.dst = grf_dst(t.value(), 0, Type::HF, 1);
      mov.src[0] = src;
      const WorkaroundStatus st = push(mov);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return st;
      src = grf(t.value(), 0, Type::HF, packed_region(g, Type::HF, inst.exec_size));
      note(Workaround::Wa22016140776);
    }
    return WorkaroundStatus::Ok;
  }

  // The code before an EOT SEND.
  [[nodiscard]] WorkaroundStatus before_eot(uint32_t flags_unread, bool acc_written, bool ugm_fence) {
    if (ugm_fence && applies(Workaround::Wa22013689345)) {
      LscFence f;
      f.sfid = enums::kSfidUgm;
      f.scope = enums::kLscFenceTile;
      f.flush = enums::kLscFlushTypeNone6;
      const Optional<Descriptor> d = lsc_fence_descriptor(g, lsc_fence_for_device(device, f));
      const Optional<uint16_t> t = take(1);
      if (!t.has_value()) [[unlikely]]
        return WorkaroundStatus::NeedsScratch;
      if (!d.has_value()) [[unlikely]]
        return WorkaroundStatus::Unsupported;
      SendRequest r;
      r.sfid = enums::kSfidUgm;
      r.desc = d.value();
      r.payload.src0 = grf(0, 0, Type::UD);
      r.response = grf_dst(t.value(), 0, Type::UD);
      r.exec_size = 1;
      r.no_mask = true;
      const Optional<Instruction> fence = build_send(device, r);
      if (!fence.has_value()) [[unlikely]]
        return WorkaroundStatus::Unsupported;
      Instruction use = plain(Mnemonic::Mov, 1);
      use.no_mask = true;
      use.dst = null_operand(Type::UD);
      use.src[0] = grf(t.value(), 0, Type::UD, kScalarRegion);
      WorkaroundStatus st = push(fence.value());
      if (st == WorkaroundStatus::Ok) st = push(use);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return st;
      note(Workaround::Wa22013689345);
    }
    if (flags_unread != 0 && applies(Workaround::ClearArfDependenciesBeforeEot)) {
      for (uint32_t f = 0; f < flag_register_count(g); ++f) {
        if (!((flags_unread >> f) & 1u)) continue;
        Instruction mov = plain(Mnemonic::Mov, 1);
        mov.no_mask = true;
        mov.dst = null_operand(Type::UD);
        mov.src[0] = arf_reg(static_cast<uint16_t>(arf::kFlag0 | f), 0, Type::UD);
        const WorkaroundStatus st = push(mov);
        if (st != WorkaroundStatus::Ok) [[unlikely]]
          return st;
      }
      note(Workaround::ClearArfDependenciesBeforeEot);
    }
    if (acc_written && applies(Workaround::Wa14010017096)) {
      Instruction mov = plain(Mnemonic::Mov, 16);
      mov.no_mask = true;
      mov.dst = arf_reg(arf::kAcc0, 0, Type::F);
      mov.dst.hstride = 1;
      mov.src[0] = immediate(Type::F, 0);
      const WorkaroundStatus st = push(mov);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return st;
      note(Workaround::Wa14010017096);
    }
    return WorkaroundStatus::Ok;
  }
};

}  // namespace

const char* workaround_name(Workaround w) {
  const uint32_t i = static_cast<uint8_t>(w);
  return i < kWorkaroundCount ? kNames[i] : "?";
}

const char* workaround_status_name(WorkaroundStatus status) {
  switch (status) {
    case WorkaroundStatus::Ok: return "ok";
    case WorkaroundStatus::EotPayloadRange: return "EOT payload outside r112 to r127";
    case WorkaroundStatus::NeedsScratch: return "needs scratch registers";
    case WorkaroundStatus::PredicatedNoMaskSend: return "predicated NoMask send in control flow";
    case WorkaroundStatus::RegionRestricted: return "sub-dword integer region";
    case WorkaroundStatus::Unsupported: return "unsupported";
    case WorkaroundStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

bool workaround_applies(const DeviceTraits& d, Workaround w) {
  const Generation g = d.generation;
  const Platform p = d.platform;
  switch (w) {
    case Workaround::EotRegisterRange: return g >= Generation::Gen6;
    case Workaround::Wa220160235: return needs_else_workaround(g);
    case Workaround::ClearArfDependenciesBeforeEot: return p == P::Cherryview || g == Generation::Gen9;
    case Workaround::Restricted64Bit: return d.restricted_64bit || p == P::Cherryview || p == P::Broxton || p == P::GeminiLake;
    case Workaround::NoReplicatedRenderTargetWrite: return g >= Generation::Gen12;
    case Workaround::Wa1407528679: return tgl_family(p);
    case Workaround::Wa14015360517: return tgl_family(p) || dg2_family(p) || p == P::MeteorLake || arrow_lake(p);
    case Workaround::Wa22012725308: return g == Generation::Gen12_5;
    case Workaround::Wa22013689345: return dg2_family(p) || p == P::ArrowLakeU;
    case Workaround::Wa14012437816: return dg2_family(p) || p == P::ArrowLakeU;
    case Workaround::Wa18035690555: return xe2_xe3_list(p);
    case Workaround::Wa14010017096: return tgl_family(p);
    case Workaround::Wa14013672992: return tgl_family(p) || dg2_family(p);
    case Workaround::Wa22016140776: return xe2_xe3_list(p);
    case Workaround::Wa1604601757: return g >= Generation::Gen12;
    case Workaround::Wa16012383669: return g >= Generation::Xe2;
    case Workaround::Wa18019110168: return dg2_family(p) || (p == P::ArrowLakeU && before_b0(d));
    case Workaround::Wa16020916187: return p == P::Battlemage || (p == P::LunarLake && before_b0(d));
    case Workaround::Wa1805992985: return p == P::IceLake || p == P::ElkhartLake;
    case Workaround::Wa14012688258: return dg2_family(p);
    case Workaround::Wa14014063774: return dg2_family(p) || p == P::MeteorLake || arrow_lake(p);
    case Workaround::Wa14017468336: return g >= Generation::Gen11 && g <= Generation::Gen12_5;
    case Workaround::Wa22012766191: return g < Generation::Xe2;
    case Workaround::LongPipeSwsbCode: return g == Generation::Gen12_5;
    case Workaround::Cr0Access: return true;
    case Workaround::Gen4ScratchWriteCommit: return g <= Generation::Gen5;
    case Workaround::Gen6Math: return g == Generation::Gen6;
    case Workaround::DwordMultiply: return !d.dword_multiply || g < Generation::Gen8;
    case Workaround::SamplerHeaderDw2: return g >= Generation::Gen7;
    case Workaround::SamplerStatePointerMask: return g >= Generation::Gen11;
  }
  return false;
}

bool has_subdword_integer_region_restriction(const Instruction& inst) {
  if (is_send(inst.op) || inst.op == Mnemonic::Dpas || !is_integer(inst.dst.type)) return false;
  if (inst.dst.file == RegFile::Arf && (inst.dst.nr & 0xF0u) == arf::kNull) return false;
  const uint32_t dsize = type_size(inst.dst.type) ? type_size(inst.dst.type) : 1u;
  const uint32_t dstride = uint32_t(inst.dst.hstride ? inst.dst.hstride : 1u) * dsize;
  const uint32_t dst_bytes = dstride > dsize ? dstride : dsize;
  if (dst_bytes >= 4) return false;
  for (const Operand& s : inst.src) {
    if (s.file == RegFile::Immediate || (s.file == RegFile::Arf && (s.nr & 0xF0u) == arf::kNull)) continue;
    if (s.file != RegFile::Grf && s.file != RegFile::Arf) continue;
    if (!is_integer(s.type)) continue;
    const uint32_t ssize = type_size(s.type) ? type_size(s.type) : 1u;
    const uint32_t stride = source_byte_stride(s);
    if ((ssize < 4 && stride >= 4) || (dst_bytes == 1 && ssize == 1 && stride >= 2)) return true;
  }
  return false;
}

ScoreboardOptions scoreboard_workaround_options(const DeviceTraits& device) {
  ScoreboardOptions o;
  o.eot_regdist_one = workaround_applies(device, Workaround::Wa14013672992);
  o.eot_writes_accumulator = workaround_applies(device, Workaround::Wa14010017096);
  o.masked_waits_on_sync = workaround_applies(device, Workaround::Wa1407528679);
  return o;
}

WorkaroundStatus apply_workarounds(const DeviceTraits& device, ArrayView<const Instruction> program, const WorkaroundOptions& options,
                                   allocators::IAllocator& allocator, List<Instruction>& out, List<uint32_t>& new_index,
                                   WorkaroundReport* report) {
  WorkaroundReport local;
  WorkaroundReport& rep = report ? *report : local;
  rep = WorkaroundReport{};
  out.clear();
  new_index.clear();
  const Generation g = device.generation;
  if (program.size() >= UINT32_MAX / 8) [[unlikely]]
    return WorkaroundStatus::OutOfMemory;
  const uint32_t n = static_cast<uint32_t>(program.size());
  if (!new_index.resize(uint64_t(n) + 1) || !out.reserve(n)) [[unlikely]]
    return WorkaroundStatus::OutOfMemory;
  (void)allocator;

  // Whole-program facts: flags written and never read, accumulator writes, the Wa_22013689345 condition.
  uint32_t flags_written = 0, flags_read = 0;
  bool acc_written = false, ugm_fence = false;
  for (const Instruction& inst : program) {
    flag_use(inst, flags_written, flags_read);
    acc_written |= writes_accumulator(inst);
    ugm_fence |= needs_ugm_fence(device, inst);
  }
  const uint32_t flags_unread = flags_written & ~flags_read;

  Pass pass{device, g, options, out, rep};
  int32_t depth = 0;   // structured control-flow nesting
  for (uint32_t i = 0; i < n; ++i) {
    pass.index = i;
    pass.scratch_used = 0;
    new_index[i] = static_cast<uint32_t>(out.count());
    Instruction inst = program[i];
    const Mnemonic op = inst.op;
    const bool closes = op == Mnemonic::Endif || op == Mnemonic::While;
    if (closes && depth > 0) --depth;
    WorkaroundStatus st = WorkaroundStatus::Ok;
    auto fail = [&](WorkaroundStatus s) {
      rep.failed_index = i;
      return s;
    };

    if (is_send(op) && inst.send.eot) {
      if (g >= Generation::Gen6 && !eot_payload_ok(device, inst)) [[unlikely]]
        return fail(WorkaroundStatus::EotPayloadRange);
      st = pass.before_eot(flags_unread, acc_written, ugm_fence);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return fail(st);
    }
    if (workaround_applies(device, Workaround::Wa14014063774) && is_send(op) &&
        (is_lsc_class(device, inst, enums::kSfidSlm, LscOpClass::Fence) || (inst.send.sfid == enums::kSfidSlm && inst.send.desc_is_reg))) {
      Instruction sync = plain(Mnemonic::Sync, 1);
      sync.no_mask = true;
      sync.sync_function = static_cast<uint8_t>(enums::kSyncAllwr);
      sync.dst = null_operand(Type::UD);
      sync.src[0] = null_operand(Type::UD);
      st = pass.push(sync);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return fail(st);
      pass.note(Workaround::Wa14014063774);
    }
    if (workaround_applies(device, Workaround::Wa1407528679) && is_send(op) && inst.no_mask && !inst.send.eot && depth > 0) {
      if (inst.pred_control != 0) [[unlikely]]
        return fail(WorkaroundStatus::PredicatedNoMaskSend);
      const uint8_t pred = any_predicate(options.dispatch_width);
      const Optional<LiveChannelSequence> live =
          options.scratch_flag_available
              ? live_channel_mask(device, options.scratch_flag_nr, options.scratch_flag_subnr, options.dispatch_width)
              : Optional<LiveChannelSequence>{};
      if (!live.has_value() || pred == 0) [[unlikely]]
        return fail(WorkaroundStatus::NeedsScratch);
      st = pass.push(live.value().clear);
      if (st == WorkaroundStatus::Ok) st = pass.push(live.value().compare);
      if (st != WorkaroundStatus::Ok) [[unlikely]]
        return fail(st);
      inst.pred_control = pred;
      inst.pred_inv = false;
      inst.flag_nr = options.scratch_flag_nr;
      inst.flag_subnr = options.scratch_flag_subnr;
      pass.note(Workaround::Wa1407528679);
    }
    if (g < Generation::Gen12 && touches_cr0(inst) && inst.thread_control != 2) {
      inst.thread_control = 2;   // switch
      pass.note(Workaround::Cr0Access);
    }

    bool done = false;
    st = pass.gen6_math(inst, done);
    if (st == WorkaroundStatus::Ok && !done) st = pass.dword_multiply(inst, done);
    if (st == WorkaroundStatus::Ok && !done) st = pass.mul_modifiers(inst);
    if (st == WorkaroundStatus::Ok && !done) st = pass.math_half_scalar(inst);
    if (st == WorkaroundStatus::Ok && !done) st = pass.push(inst);
    if (st != WorkaroundStatus::Ok) [[unlikely]]
      return fail(st);
    if (op == Mnemonic::If || op == Mnemonic::Do) ++depth;
  }
  new_index[n] = static_cast<uint32_t>(out.count());

  // Wa_14015360517: the first instruction must have a non-zero execution mask.
  if (workaround_applies(device, Workaround::Wa14015360517) && out.count() != 0) {
    const bool zero_mask_possible = !out[0].no_mask && out[0].exec_size < options.dispatch_width;
    if (zero_mask_possible) {
      Instruction mov = plain(Mnemonic::Mov, 8);
      mov.no_mask = true;
      mov.dst = null_operand(Type::UD);
      mov.src[0] = immediate(Type::UD, 0);
      if (!out.insert(0, mov)) [[unlikely]]
        return WorkaroundStatus::OutOfMemory;
      for (uint32_t i = 1; i <= n; ++i) ++new_index[i];
      if (n == 0) new_index[0] = 0;
      pass.note(Workaround::Wa14015360517);
    }
  }
  return WorkaroundStatus::Ok;
}

LscFence lsc_fence_for_device(const DeviceTraits& device, LscFence fence) {
  fence.wa_14012437816 = workaround_applies(device, Workaround::Wa14012437816);
  return fence;
}

bool sampler_keeps_cube_coordinates(const DeviceTraits& device, bool cube) {
  return cube && workaround_applies(device, Workaround::Wa14012688258);
}

uint8_t fragment_max_dispatch_width(const DeviceTraits& device, bool dual_source_blend) {
  if (dual_source_blend && workaround_applies(device, Workaround::Wa14017468336)) return 8;
  return 32;
}

bool coarse_pixel_allowed(const DeviceTraits& device, bool multisampled, bool uses_sample_mask) {
  return !(multisampled && uses_sample_mask && workaround_applies(device, Workaround::Wa22012766191));
}

bool mesh_needs_flat_per_primitive_attributes(const DeviceTraits& device, bool writes_per_primitive, bool writes_clip_distance) {
  return writes_per_primitive && writes_clip_distance && workaround_applies(device, Workaround::Wa18019110168);
}

bool mesh_needs_layer_viewport_for_shading_rate(const DeviceTraits& device, bool writes_shading_rate) {
  return writes_shading_rate && workaround_applies(device, Workaround::Wa16020916187);
}

Optional<Wa1805992985Code> tes_end_of_thread_wa_1805992985(const DeviceTraits& device, const Operand& urb_handles, const Operand& temp,
                                                           const Operand& payload) {
  const Generation g = device.generation;
  if (!workaround_applies(device, Workaround::Wa1805992985) || g != Generation::Gen11) [[unlikely]]
    return {};
  constexpr uint32_t kPayloadRegisters = 6;   // handles, channel masks, four data registers
  if (!is_direct_grf(urb_handles) || !is_direct_grf(temp) || !is_direct_grf(payload) || payload.subnr != 0 || temp.subnr != 0 ||
      urb_handles.subnr != 0) [[unlikely]]
    return {};
  if (payload.nr < 112 || payload.nr + kPayloadRegisters > 128) [[unlikely]]
    return {};
  const auto inside = [&](uint16_t r) { return r >= payload.nr && r < payload.nr + kPayloadRegisters; };
  if (inside(urb_handles.nr) || inside(temp.nr) || temp.nr == urb_handles.nr) [[unlikely]]
    return {};
  const Optional<uint32_t> mask = urb_channel_mask_dword(0x1);
  UrbSimd8Message m;
  m.op = UrbSimd8Op::Write;
  m.global_offset = 0;   // the must-be-zero area at the start of the URB
  m.channel_mask = true;
  m.slots = 1;
  const Optional<Descriptor> desc = urb_simd8_descriptor(g, m);
  if (!mask.has_value() || !desc.has_value()) [[unlikely]]
    return {};
  Wa1805992985Code c;
  auto add = [&](const Instruction& x) {
    if (c.count >= Wa1805992985Code::kCapacity) return false;
    c.items[c.count++] = x;
    return true;
  };
  // The first live channel and its handle in every channel.
  Instruction fbl = plain(Mnemonic::Fbl, 1);
  fbl.no_mask = true;
  fbl.dst = grf_dst(temp.nr, 0, Type::UD);
  fbl.src[0] = arf_reg(arf::kMask, 0, Type::UD);
  Instruction shl = plain(Mnemonic::Shl, 1);
  shl.no_mask = true;
  shl.dst = arf_reg(arf::kAddress, 0, Type::UW);
  shl.dst.hstride = 1;
  shl.src[0] = grf(temp.nr, 0, Type::UW, kScalarRegion);
  shl.src[1] = immediate(Type::UW, 2);
  Instruction addr = plain(Mnemonic::Add, 1);
  addr.no_mask = true;
  addr.dst = shl.dst;
  addr.src[0] = arf_reg(arf::kAddress, 0, Type::UW);
  addr.src[1] = immediate(Type::UW, uint32_t(urb_handles.nr) * grf_bytes(g));
  Instruction broadcast = plain(Mnemonic::Mov, 8);
  broadcast.no_mask = true;
  broadcast.dst = grf_dst(payload.nr, 0, Type::UD);
  broadcast.src[0] = grf(0, 0, Type::UD, kScalarRegion);
  broadcast.src[0].indirect = true;
  broadcast.src[0].subnr = 0;    // a0.0
  broadcast.src[0].addr_imm = 0;
  Instruction cmask = plain(Mnemonic::Mov, 8);
  cmask.no_mask = true;
  cmask.dst = grf_dst(static_cast<uint16_t>(payload.nr + 1), 0, Type::UD);
  cmask.src[0] = immediate(Type::UD, mask.value());
  bool ok = add(fbl) && add(shl) && add(addr) && add(broadcast) && add(cmask);
  for (uint32_t r = 0; r < 4 && ok; ++r) {
    Instruction zero = plain(Mnemonic::Mov, 8);
    zero.no_mask = true;
    zero.dst = grf_dst(static_cast<uint16_t>(payload.nr + 2 + r), 0, Type::UD);
    zero.src[0] = immediate(Type::UD, 0);
    ok = add(zero);
  }
  SendRequest r;
  r.sfid = enums::kSfidUrb;
  r.desc = desc.value();
  r.payload.src0 = grf(payload.nr, 0, Type::UD);
  r.exec_size = 8;
  r.no_mask = true;
  r.eot = true;
  const Optional<Instruction> send = build_send(device, r);
  if (!ok || !send.has_value() || !add(send.value())) [[unlikely]]
    return {};
  for (uint32_t i = 0; i < c.count; ++i) {
    Word128 w;
    if (encode(device, c.items[i], w) != EncodeStatus::Ok) [[unlikely]]
      return {};
  }
  return c;
}

}  // namespace hardware::intel_eu
