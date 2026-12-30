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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePds.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"

namespace hardware::pvr_rogue {

namespace {

using namespace pds_isa;

constexpr uint32_t field_mask(uint8_t high, uint8_t low) {
  const uint32_t width = uint32_t(high) - low + 1;
  return width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1;
}

// One instruction word being assembled; the first field that does not fit makes the whole word Invalid.
class Word {
 public:
  Word& fixed(const Fixed& f) {
    word_ |= f.value << f.low;
    return *this;
  }
  Word& bits(const Bits& f, uint64_t value) {
    if (value > field_mask(f.high, f.low)) [[unlikely]] {
      ok_ = false;
      return *this;
    }
    word_ |= static_cast<uint32_t>(value) << f.low;
    return *this;
  }
  Word& flag(const Bits& f, bool value) { return bits(f, value ? 1 : 0); }
  Word& reg(const Operand& f, PdsReg r) {
    uint32_t code = 0;
    if (!pds_operand_code(f, r, &code)) [[unlikely]] {
      ok_ = false;
      return *this;
    }
    word_ |= code << f.low;
    return *this;
  }
  [[nodiscard]] PdsStatus done(uint32_t* out) const {
    if (!ok_) [[unlikely]] return PdsStatus::Invalid;
    *out = word_;
    return PdsStatus::Ok;
  }

 private:
  uint32_t word_ = 0;
  bool ok_ = true;
};

constexpr bool fits40(uint64_t address) { return (address >> csb::kGpuAddressBits) == 0; }

}  // namespace

bool pds_operand_code(const Operand& operand, PdsReg reg, uint32_t* code) {
  uint32_t index = reg.index;
  if (operand.wide) {
    if (index & 1) [[unlikely]] return false;
    index >>= 1;
  }
  const OperandClass& cls = *operand.cls;
  for (uint32_t i = 0; i < cls.count; ++i) {
    const ClassRange& range = cls.ranges[i];
    if (range.bank != reg.bank) continue;
    if (index > uint32_t(range.upper) - range.lower) [[unlikely]] return false;
    const uint32_t value = range.lower + index;
    if (value > field_mask(operand.high, operand.low)) [[unlikely]] return false;
    *code = value;
    return true;
  }
  return false;
}

PdsStatus pds_encode_add32(PdsReg dst, PdsReg src0, PdsReg src1, bool subtract, bool is_signed, bool cc, uint32_t* word) {
  return Word()
      .fixed(Add32::opcode)
      .flag(Add32::cc, cc)
      .flag(Add32::alum, is_signed)
      .flag(Add32::sna, subtract)
      .reg(Add32::src0, src0)
      .reg(Add32::src1, src1)
      .reg(Add32::dst, dst)
      .done(word);
}

PdsStatus pds_encode_add64(PdsReg dst, PdsReg src0, PdsReg src1, bool subtract, bool is_signed, bool cc, uint32_t* word) {
  return Word()
      .fixed(Add64::opcode)
      .flag(Add64::cc, cc)
      .flag(Add64::alum, is_signed)
      .flag(Add64::sna, subtract)
      .reg(Add64::src0, src0)
      .reg(Add64::src1, src1)
      .reg(Add64::dst, dst)
      .done(word);
}

PdsStatus pds_encode_mad(PdsReg dst, PdsReg src0, PdsReg src1, PdsReg src2, bool subtract, bool is_signed, bool cc, uint32_t* word) {
  return Word()
      .fixed(Mad::opcode)
      .flag(Mad::sna, subtract)
      .flag(Mad::alum, is_signed)
      .flag(Mad::cc, cc)
      .reg(Mad::src0, src0)
      .reg(Mad::src1, src1)
      .reg(Mad::src2, src2)
      .reg(Mad::dst, dst)
      .done(word);
}

PdsStatus pds_encode_sftlp32(PdsReg dst, PdsReg src0, PdsReg src1, Lop lop, uint32_t shift, bool im, bool cc, uint32_t* word) {
  return Word()
      .fixed(Sftlp32::opcode)
      .flag(Sftlp32::im, im)
      .flag(Sftlp32::cc, cc)
      .bits(Sftlp32::lop, static_cast<uint32_t>(lop))
      .reg(Sftlp32::src0, src0)
      .reg(Sftlp32::src1, src1)
      .bits(Sftlp32::src2, shift)
      .reg(Sftlp32::dst, dst)
      .done(word);
}

PdsStatus pds_encode_sftlp64(PdsReg dst, PdsReg src0, PdsReg src1, Lop lop, uint32_t shift, bool im, bool cc, uint32_t* word) {
  return Word()
      .fixed(Sftlp64::opcode)
      .flag(Sftlp64::cc, cc)
      .bits(Sftlp64::lop, static_cast<uint32_t>(lop))
      .flag(Sftlp64::im, im)
      .reg(Sftlp64::src0, src0)
      .reg(Sftlp64::src1, src1)
      .bits(Sftlp64::src2, shift)
      .reg(Sftlp64::dst, dst)
      .done(word);
}

PdsStatus pds_encode_cmp(PdsReg src0, PdsReg src1, Cop cop, bool cc, uint32_t* word) {
  return Word()
      .fixed(Cmp::opcode)
      .flag(Cmp::cc, cc)
      .bits(Cmp::cop, static_cast<uint32_t>(cop))
      .flag(Cmp::setcp, true)
      .flag(Cmp::im, false)
      .reg(Cmp::src0, src0)
      .reg(Cmp::src1, src1)
      .done(word);
}

PdsStatus pds_encode_cmpi(PdsReg src0, uint32_t imm16, Cop cop, bool cc, uint32_t* word) {
  return Word()
      .fixed(Cmpi::opcode)
      .flag(Cmpi::cc, cc)
      .bits(Cmpi::cop, static_cast<uint32_t>(cop))
      .flag(Cmpi::setcp, true)
      .flag(Cmpi::im, true)
      .reg(Cmpi::src0, src0)
      .bits(Cmpi::src1, imm16)
      .done(word);
}

PdsStatus pds_encode_bra(Pred srcc, bool negate, Pred setc, uint32_t address, uint32_t* word) {
  return Word()
      .fixed(Bra::opcode)
      .bits(Bra::srcc, static_cast<uint32_t>(srcc))
      .flag(Bra::neg, negate)
      .bits(Bra::setc, static_cast<uint32_t>(setc))
      .bits(Bra::addr, address)
      .done(word);
}

PdsStatus pds_encode_limm(PdsReg dst, uint32_t imm16, bool global, bool cc, uint32_t* word) {
  return Word().fixed(Limm::opcode).flag(Limm::cc, cc).fixed(Limm::op).reg(Limm::dst, dst).bits(Limm::src0, imm16).flag(Limm::gr, global).done(word);
}

PdsStatus pds_encode_idiv(PdsReg dst, PdsReg src0, PdsReg src1, bool cc, uint32_t* word) {
  return Word()
      .fixed(Idiv::opcode)
      .flag(Idiv::cc, cc)
      .fixed(Idiv::op)
      .reg(Idiv::src0, src0)
      .reg(Idiv::src1, src1)
      .reg(Idiv::dst, dst)
      .done(word);
}

PdsStatus pds_encode_ld(PdsReg src0, bool cc, uint32_t* word) {
  return Word().fixed(Ld64::opcode).flag(Ld64::cc, cc).fixed(Ld64::op).reg(Ld64::src0, src0).done(word);
}

PdsStatus pds_encode_st(PdsReg src0, bool cc, uint32_t* word) {
  return Word().fixed(St32::opcode).flag(St32::cc, cc).fixed(St32::op).reg(St32::src0, src0).done(word);
}

PdsStatus pds_encode_idf(PdsReg src0, bool cc, uint32_t* word) {
  return Word().fixed(Idf::opcode).flag(Idf::cc, cc).fixed(Idf::op).reg(Idf::src0, src0).done(word);
}

PdsStatus pds_encode_aa(PdsReg src0, PdsReg src1, bool cc, uint32_t* word) {
  return Word().fixed(Aa::opcode).flag(Aa::cc, cc).fixed(Aa::op).reg(Aa::src1, src1).reg(Aa::src0, src0).done(word);
}

PdsStatus pds_encode_pol(PdsReg src0, PdsReg src1, bool cc, uint32_t* word) {
  return Word().fixed(Pol::opcode).flag(Pol::cc, cc).fixed(Pol::op).reg(Pol::src1, src1).reg(Pol::src0, src0).done(word);
}

PdsStatus pds_encode_stmc(uint32_t somask, bool cc, uint32_t* word) {
  return Word().fixed(Stmc::opcode).flag(Stmc::cc, cc).fixed(Stmc::op).bits(Stmc::somask, somask).done(word);
}

PdsStatus pds_encode_stm(const PdsStmFlags& flags, PdsReg src0, PdsReg src1, PdsReg src2, PdsReg src3, uint32_t* word) {
  return Word()
      .fixed(Stm::opcode)
      .flag(Stm::cc_global_ovf, flags.cc_global_ovf)
      .flag(Stm::cc_so_ovf, flags.cc_so_ovf)
      .flag(Stm::cc, flags.cc)
      .flag(Stm::tst, flags.test)
      .bits(Stm::so, flags.so)
      .reg(Stm::src0, src0)
      .reg(Stm::src1, src1)
      .reg(Stm::src2, src2)
      .reg(Stm::src3, src3)
      .done(word);
}

PdsStatus pds_encode_stmp(const PdsStmFlags& flags, PdsReg src0, PdsReg src1, PdsReg src2, uint32_t* word) {
  return Word()
      .fixed(Stmp::opcode)
      .flag(Stmp::tst, flags.test)
      .fixed(Stmp::op)
      .flag(Stmp::cc_global_ovf, flags.cc_global_ovf)
      .flag(Stmp::cc_so_ovf, flags.cc_so_ovf)
      .flag(Stmp::cc, flags.cc)
      .bits(Stmp::so, flags.so)
      .reg(Stmp::src0, src0)
      .reg(Stmp::src1, src1)
      .reg(Stmp::src2, src2)
      .done(word);
}

PdsStatus pds_encode_simple(PdsSimpleOp op, bool cc, uint32_t* word) {
  switch (op) {
    case PdsSimpleOp::Wdf: return Word().fixed(Wdf::opcode).flag(Wdf::cc, cc).fixed(Wdf::op).done(word);
    case PdsSimpleOp::Lock: return Word().fixed(Lock::opcode).flag(Lock::cc, cc).fixed(Lock::op).done(word);
    case PdsSimpleOp::Release: return Word().fixed(Release::opcode).flag(Release::cc, cc).fixed(Release::op).done(word);
    case PdsSimpleOp::Halt: return Word().fixed(Halt::opcode).flag(Halt::cc, cc).fixed(Halt::op).done(word);
    case PdsSimpleOp::Nop: return Word().fixed(Nop::opcode).flag(Nop::cc, cc).fixed(Nop::op).done(word);
  }
  return PdsStatus::Invalid;
}

PdsStatus pds_encode_ddmad(PdsReg src0, PdsReg src1, PdsReg src2, PdsReg src3, bool end, bool cc, uint32_t* word) {
  return Word()
      .fixed(Ddmad::opcode)
      .flag(Ddmad::cc, cc)
      .flag(Ddmad::end, end)
      .reg(Ddmad::src0, src0)
      .reg(Ddmad::src1, src1)
      .reg(Ddmad::src2, src2)
      .reg(Ddmad::src3, src3)
      .done(word);
}

PdsStatus pds_encode_dout(const PdsTarget& target, const PdsDout& dout, uint32_t* word) {
  if (target.dout_ext) {
    return Word()
        .fixed(DoutExt::opcode)
        .flag(DoutExt::cc, dout.cc)
        .flag(DoutExt::end, dout.end)
        .reg(DoutExt::src2, dout.src2)
        .reg(DoutExt::src1, dout.src1)
        .reg(DoutExt::src0, dout.src0)
        .bits(DoutExt::dstdout, static_cast<uint32_t>(dout.dst))
        .done(word);
  }
  return Word()
      .fixed(Dout::opcode)
      .flag(Dout::cc, dout.cc)
      .flag(Dout::end, dout.end)
      .reg(Dout::src1, dout.src1)
      .reg(Dout::src0, dout.src0)
      .bits(Dout::dstdout, static_cast<uint32_t>(dout.dst))
      .done(word);
}

// ---- DOUT source words -------------------------------------------------------------------------------------------------------------------------

PdsStatus pds_doutu_word(const PdsUscTask& task, uint64_t* out) {
  using F = csb::pdsinst::DoutuSrc0;
  uint32_t words[2] = {};
  ArrayView<uint32_t> view(words, 2);
  // Temporaries are allocated in blocks of four (DOUT_FIELDS_DOUTU_TEMPS_ALIGNSIZE); the field holds the block count.
  const uint32_t blocks = task.temps / kPdsUscTempsAlign + (task.temps % kPdsUscTempsAlign != 0);
  if (!csb::set_address(view, F::exe_off, task.usc_offset)) [[unlikely]] return PdsStatus::Invalid;
  if (!csb::set_raw(view, F::temps, blocks)) [[unlikely]] return PdsStatus::Invalid;
  if (!csb::set_raw(view, F::sample_rate, static_cast<uint32_t>(task.sample_rate))) [[unlikely]] return PdsStatus::Invalid;
  if (task.sample_rate != DoutuSampleRate::kInstance && task.sample_rate != DoutuSampleRate::kSelective &&
      task.sample_rate != DoutuSampleRate::kFull) [[unlikely]] {
    return PdsStatus::Invalid;
  }
  if (!csb::set_raw(view, F::dual_phase, task.dual_phase ? 1 : 0)) [[unlikely]] return PdsStatus::Invalid;
  *out = uint64_t{words[0]} | (uint64_t{words[1]} << 32);
  return PdsStatus::Ok;
}

PdsStatus pds_doutw_control(PdsStore store, uint32_t offset, PdsWordPart part, bool last, uint32_t* out) {
  // An All64 write fills `offset` and `offset + 1`: both must be addressable.
  const uint32_t limit = field_mask(DoutwSrc1::ao.high, DoutwSrc1::ao.low) - (part == PdsWordPart::All64 ? 1u : 0u);
  if (offset > limit) [[unlikely]] return PdsStatus::Invalid;
  return Word()
      .flag(DoutwSrc1::last_issue, last)
      .bits(DoutwSrc1::store_dest, static_cast<uint32_t>(store))
      .bits(DoutwSrc1::cmode, static_cast<uint32_t>(CmodeLd::kCached))
      .bits(DoutwSrc1::ao, offset)
      .bits(DoutwSrc1::bsize, static_cast<uint32_t>(part))
      .done(out);
}

PdsStatus pds_doutd_words(uint64_t address, PdsStore store, uint32_t offset, uint32_t dwords, bool last, uint64_t* src0, uint32_t* src1) {
  using S0 = csb::pdsinst::DoutFieldsDoutdSrc0;
  using S1 = csb::pdsinst::DoutFieldsDoutdSrc1;
  if ((address & 3) != 0 || !fits40(address)) [[unlikely]] return PdsStatus::Invalid;
  if (dwords == 0) [[unlikely]] return PdsStatus::Invalid;
  const uint64_t field_limit = csb::field_mask(S1::a0) + 1;
  if (offset >= field_limit || dwords > field_limit - offset) [[unlikely]] return PdsStatus::Invalid;
  uint32_t w0[2] = {};
  uint32_t w1[1] = {};
  ArrayView<uint32_t> v0(w0, 2), v1(w1, 1);
  if (!csb::set_address(v0, S0::sbase, address)) [[unlikely]] return PdsStatus::Invalid;
  if (!csb::set_raw(v1, S1::last, last ? 1 : 0) || !csb::set(v1, S1::wordsize, csb::pdsinst::Wordsize::kOne) ||
      !csb::set_raw(v1, S1::dest, static_cast<uint32_t>(store)) || !csb::set(v1, S1::cmode, csb::pdsinst::CmodeLd::kCached) ||
      !csb::set_raw(v1, S1::a0, offset) || !csb::set_raw(v1, S1::bsize, dwords)) [[unlikely]] {
    return PdsStatus::Invalid;
  }
  *src0 = uint64_t{w0[0]} | (uint64_t{w0[1]} << 32);
  *src1 = w1[0];
  return PdsStatus::Ok;
}

PdsStatus pds_ddmad_control(PdsStore store, uint32_t offset, uint32_t dwords, bool last, uint64_t* out) {
  using F = csb::pdsinst::DdmadFieldsSrc3;
  if (dwords == 0) [[unlikely]] return PdsStatus::Invalid;
  const uint64_t field_limit = csb::field_mask(F::a0) + 1;
  if (offset >= field_limit || dwords > field_limit - offset) [[unlikely]] return PdsStatus::Invalid;
  uint32_t w[2] = {};
  ArrayView<uint32_t> v(w, 2);
  if (!csb::set_raw(v, F::last, last ? 1 : 0) || !csb::set(v, F::wordsize, csb::pdsinst::Wordsize::kOne) ||
      !csb::set(v, F::dest, static_cast<csb::pdsinst::Dest>(store)) || !csb::set(v, F::cmode, csb::pdsinst::CmodeLd::kCached) ||
      !csb::set_raw(v, F::a0, offset) || !csb::set_raw(v, F::bsize, dwords)) [[unlikely]] {
    return PdsStatus::Invalid;
  }
  *out = uint64_t{w[0]} | (uint64_t{w[1]} << 32);
  return PdsStatus::Ok;
}

PdsStatus pds_douti_word(const PdsIterator& it, bool last, uint64_t* out) {
  using F = csb::pdsinst::DoutFieldsDoutiSrc;
  // DOUT_FIELDS_DOUTI_SRC0 (PowerVrRogue.PdsIsa.md): ISSUE 63, DEST 61:54, ISSUE0 28:0 (the DOUT_FIELDS_DOUTI_SRC word).
  constexpr uint32_t kIssueBit = 63, kDestShift = 54, kDestLimit = 256;
  const uint32_t size = static_cast<uint32_t>(it.size), model = static_cast<uint32_t>(it.shademodel);
  if (it.dest >= kDestLimit || size > static_cast<uint32_t>(DoutiSize::k4d) || model > static_cast<uint32_t>(DoutiShademodel::kGouraud)) [[unlikely]]
    return PdsStatus::Invalid;
  // The sets the iteration writes must stay inside the DEST range.
  if (it.dest + size >= kDestLimit) [[unlikely]] return PdsStatus::Invalid;
  uint32_t w[1] = {};
  ArrayView<uint32_t> v(w, 1);
  // F32 values only: f16 0, and the f16 offset the same as the f32 one (the field is unused then; Mesa writes it so).
  if (!csb::set_raw(v, F::f32_offset, it.f32_offset) || !csb::set_raw(v, F::f16_offset, it.f32_offset) || !csb::set_raw(v, F::size_, size) ||
      !csb::set_raw(v, F::shademodel, model) || !csb::set_raw(v, F::perspective, it.perspective ? 1 : 0) ||
      !csb::set_raw(v, F::pointsprite, it.point_sprite ? 1 : 0) || !csb::set_raw(v, F::depthbias, it.depth_bias ? 1 : 0)) [[unlikely]] {
    return PdsStatus::Invalid;
  }
  *out = uint64_t{w[0]} | uint64_t{it.dest} << kDestShift | uint64_t{last ? 1u : 0u} << kIssueBit;
  return PdsStatus::Ok;
}

// ---- Program and builder -----------------------------------------------------------------------------------------------------------------------

const PdsSlot* PdsProgram::find_slot(PdsSlotKind kind, uint32_t item) const {
  for (uint32_t i = 0; i < slot_count; ++i) {
    if (slots[i].kind == kind && slots[i].item == item) return &slots[i];
  }
  return nullptr;
}

PdsStatus pds_patch(const PdsProgram& program, PdsSlotKind kind, uint32_t item, uint64_t value, ArrayView<uint32_t> data) {
  const PdsSlot* slot = program.find_slot(kind, item);
  if (slot == nullptr) [[unlikely]] return PdsStatus::Invalid;
  if (data.size() < program.data_words) [[unlikely]] return PdsStatus::Invalid;
  if (!slot->wide && (value >> 32) != 0) [[unlikely]] return PdsStatus::Invalid;
  data[slot->reg] = static_cast<uint32_t>(value);
  if (slot->wide) data[slot->reg + 1u] = static_cast<uint32_t>(value >> 32);
  return PdsStatus::Ok;
}

PvrRoguePdsBuilder::PvrRoguePdsBuilder(const PdsTarget& target, PdsProgram* out) : target_(target), out_(out) { *out_ = PdsProgram{}; }

void PvrRoguePdsBuilder::fail(PdsStatus status) {
  if (status_ == PdsStatus::Ok) status_ = status;
}

bool PvrRoguePdsBuilder::add_slot(PdsSlotKind kind, uint32_t item, uint32_t reg, bool wide) {
  if (kind == PdsSlotKind::Value) return true;
  if (out_->slot_count >= kPdsMaxSlots || item > 0xFF) [[unlikely]] {
    fail(PdsStatus::NoSpace);
    return false;
  }
  out_->slots[out_->slot_count++] = PdsSlot{kind, static_cast<uint8_t>(item), static_cast<uint8_t>(reg), wide};
  return true;
}

bool PvrRoguePdsBuilder::const32(uint32_t value, PdsReg* reg, PdsSlotKind kind, uint32_t item) {
  if (status_ != PdsStatus::Ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < kPdsConstRegisters; ++i) {
    const uint64_t bit = uint64_t{1} << (i % 64);
    if (const_used_[i / 64] & bit) continue;
    const_used_[i / 64] |= bit;
    out_->data[i] = value;
    out_->data_words = out_->data_words > i + 1 ? out_->data_words : i + 1;
    *reg = pds_const(static_cast<uint16_t>(i));
    return add_slot(kind, item, i, false);
  }
  fail(PdsStatus::NoSpace);
  return false;
}

bool PvrRoguePdsBuilder::const64(uint64_t value, PdsReg* reg, PdsSlotKind kind, uint32_t item) {
  if (status_ != PdsStatus::Ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < kPdsConstRegisters; i += 2) {
    const uint64_t bits = uint64_t{3} << (i % 64);
    if (const_used_[i / 64] & bits) continue;
    const_used_[i / 64] |= bits;
    out_->data[i] = static_cast<uint32_t>(value);
    out_->data[i + 1] = static_cast<uint32_t>(value >> 32);
    out_->data_words = out_->data_words > i + 2 ? out_->data_words : i + 2;
    *reg = pds_const(static_cast<uint16_t>(i));
    return add_slot(kind, item, i, true);
  }
  fail(PdsStatus::NoSpace);
  return false;
}

bool PvrRoguePdsBuilder::temp32(PdsReg* reg) {
  if (status_ != PdsStatus::Ok) [[unlikely]] return false;
  if (out_->temps >= kPdsTempRegisters) [[unlikely]] {
    fail(PdsStatus::NoSpace);
    return false;
  }
  *reg = pds_temp(static_cast<uint16_t>(out_->temps++));
  return true;
}

bool PvrRoguePdsBuilder::temp64(PdsReg* reg) {
  if (status_ != PdsStatus::Ok) [[unlikely]] return false;
  const uint32_t first = (out_->temps + 1) & ~1u;
  if (first + 2 > kPdsTempRegisters) [[unlikely]] {
    fail(PdsStatus::NoSpace);
    return false;
  }
  out_->temps = first + 2;
  *reg = pds_temp(static_cast<uint16_t>(first));
  return true;
}

void PvrRoguePdsBuilder::emit(PdsStatus encoded, const uint32_t& word) {
  if (status_ != PdsStatus::Ok) return;
  if (encoded != PdsStatus::Ok) [[unlikely]] {
    fail(encoded);
    return;
  }
  if (out_->code_words >= kPdsMaxCodeWords) [[unlikely]] {
    fail(PdsStatus::NoSpace);
    return;
  }
  out_->code[out_->code_words++] = word;
}

PdsStatus PvrRoguePdsBuilder::finish() {
  if (status_ != PdsStatus::Ok) [[unlikely]] {
    *out_ = PdsProgram{};
    return status_;
  }
  return PdsStatus::Ok;
}

// ---- Programs ----------------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kNoWord = 0;   // the word passed with a failure status, never written

void emit_halt(PvrRoguePdsBuilder& b) {
  uint32_t word = 0;
  b.emit(pds_encode_simple(PdsSimpleOp::Halt, false, &word), word);
}

// DOUTU of `task` (its source word a patchable constant), with the end flag when asked.
void emit_doutu(PvrRoguePdsBuilder& b, const PdsUscTask& task, bool end) {
  uint64_t source = 0;
  const PdsStatus status = pds_doutu_word(task, &source);
  if (status != PdsStatus::Ok) [[unlikely]] {
    b.emit(status, kNoWord);
    return;
  }
  PdsReg reg;
  if (!b.const64(source, &reg, PdsSlotKind::DoutuSource, 0)) [[unlikely]] return;
  PdsDout dout;
  dout.dst = Dstdout::kU;
  dout.src0 = reg;
  dout.src1 = pds_const(0);
  dout.src2 = pds_const(0);
  dout.end = end;
  uint32_t word = 0;
  b.emit(pds_encode_dout(b.target(), dout, &word), word);
}

// DOUTW of the 64-bit register `source` (or the part asked) to `store`[offset], the control word a patchable constant of `item`.
void emit_doutw(PvrRoguePdsBuilder& b, PdsReg source, PdsStore store, uint32_t offset, PdsWordPart part, bool last, PdsSlotKind control_kind,
                uint32_t item) {
  uint32_t control = 0;
  const PdsStatus status = pds_doutw_control(store, offset, part, last, &control);
  if (status != PdsStatus::Ok) [[unlikely]] {
    b.emit(status, kNoWord);
    return;
  }
  PdsReg control_reg;
  if (!b.const32(control, &control_reg, control_kind, item)) [[unlikely]] return;
  PdsDout dout;
  dout.dst = Dstdout::kW;
  dout.src0 = source;
  dout.src1 = control_reg;
  dout.src2 = pds_const(0);
  uint32_t word = 0;
  b.emit(pds_encode_dout(b.target(), dout, &word), word);
}

constexpr uint16_t kPtempVertexId = static_cast<uint16_t>(PreTempVs::kVertexId);
constexpr uint16_t kPtempInstanceId = static_cast<uint16_t>(PreTempVs::kInstanceId);
constexpr uint16_t kPtempWgidX = static_cast<uint16_t>(PreTempCcs::kWgidX);
constexpr uint16_t kPtempWgidY = static_cast<uint16_t>(PreTempCcs::kWgidY);
constexpr uint16_t kPtempLidXyz = static_cast<uint16_t>(PreTempCcs::kLidXyz);
constexpr uint16_t kPtempWgidZ = static_cast<uint16_t>(PreTempCcs::kWgidZ);
// The DOUTW pairs below read the preloaded values as 64-bit pairs: (VERTEX_ID, INSTANCE_ID), (WGID_X, WGID_Y), (LID_XYZ, WGID_Z).
static_assert(kPtempVertexId == 0 && kPtempInstanceId == 1);
static_assert(kPtempWgidX == 0 && kPtempWgidY == 1 && kPtempLidXyz == 2 && kPtempWgidZ == 3);

}  // namespace

PdsStatus pds_build_kick_usc(const PdsTarget& target, const PdsUscTask& task, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  emit_doutu(b, task, false);
  emit_halt(b);
  return b.finish();
}

PdsStatus pds_build_pixel_event(const PdsTarget& target, const PdsPixelEvent& event, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  if (event.emit_count == 0 || event.emit_count > kPdsMaxEmitWords) [[unlikely]] {
    b.emit(PdsStatus::Invalid, kNoWord);
    return b.finish();
  }
  for (uint32_t i = 0; i < event.emit_count; ++i) {
    PdsReg data;
    if (!b.const64(event.emit_words[i], &data, PdsSlotKind::DoutwData, i)) [[unlikely]] break;
    if (event.common_offset > 0xFFFFu) [[unlikely]] {
      b.emit(PdsStatus::Invalid, kNoWord);
      break;
    }
    emit_doutw(b, data, PdsStore::Common, event.common_offset + 2 * i, PdsWordPart::All64, i + 1 == event.emit_count, PdsSlotKind::DoutwControl,
               i);
  }
  emit_doutu(b, event.task, true);
  emit_halt(b);
  return b.finish();
}

PdsStatus pds_build_pixel_event_eor(const PdsTarget& target, const PdsUscTask& task, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  emit_doutu(b, task, true);
  emit_halt(b);
  return b.finish();
}

PdsStatus pds_build_compute(const PdsTarget& target, const PdsCompute& compute, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  const bool ids = compute.workgroup_id_reg != kPdsNoRegister;
  const bool locals = compute.local_id_reg != kPdsNoRegister;
  const bool counts = compute.workgroup_count_reg != kPdsNoRegister;
  for (uint32_t c : compute.workgroup_count) {
    if (counts && c == 0) [[unlikely]] b.emit(PdsStatus::Invalid, kNoWord);
  }
  // The data writes in program order; the last one carries the last-issue flag.
  const uint32_t writes = (ids ? 2u : 0u) + (locals ? 1u : 0u) + (counts ? 2u : 0u);
  uint32_t written = 0;
  auto last = [&]() { return ++written == writes; };

  if (ids) {
    PdsReg xy = pds_ptemp(kPtempWgidX);   // (WGID_X, WGID_Y)
    PdsReg z_pair = pds_ptemp(kPtempLidXyz);   // (LID_XYZ, WGID_Z)
    PdsWordPart z_part = PdsWordPart::Upper;
    if (compute.base_workgroup) {
      // temp pair (x + base x, y + base y), temp z + base z.
      PdsReg sum_xy, sum_z, base;
      if (b.temp64(&sum_xy) && b.temp64(&sum_z)) {
        const uint16_t sources[3] = {kPtempWgidX, kPtempWgidY, kPtempWgidZ};
        const PdsReg dests[3] = {sum_xy, pds_temp(static_cast<uint16_t>(sum_xy.index + 1)), sum_z};
        for (uint32_t axis = 0; axis < 3; ++axis) {
          if (!b.const32(compute.base_workgroup_id[axis], &base)) [[unlikely]] break;
          uint32_t word = 0;
          b.emit(pds_encode_add32(dests[axis], pds_ptemp(sources[axis]), base, false, false, false, &word), word);
        }
      }
      xy = sum_xy;
      z_pair = sum_z;
      z_part = PdsWordPart::Lower;
    }
    if (compute.workgroup_id_reg > 0xFFFFu) [[unlikely]] b.emit(PdsStatus::Invalid, kNoWord);
    emit_doutw(b, xy, PdsStore::Unified, compute.workgroup_id_reg, PdsWordPart::All64, last(), PdsSlotKind::Value, 0);
    emit_doutw(b, z_pair, PdsStore::Unified, compute.workgroup_id_reg + 2, z_part, last(), PdsSlotKind::Value, 0);
  }
  if (locals) {
    emit_doutw(b, pds_ptemp(kPtempLidXyz), PdsStore::Unified, compute.local_id_reg, PdsWordPart::Lower, last(), PdsSlotKind::Value, 0);
  }
  if (counts) {
    if (compute.workgroup_count_reg > 0xFFFFu) [[unlikely]] b.emit(PdsStatus::Invalid, kNoWord);
    PdsReg xy, z;
    const uint64_t xy_value = uint64_t{compute.workgroup_count[0]} | (uint64_t{compute.workgroup_count[1]} << 32);
    if (b.const64(xy_value, &xy) && b.const64(compute.workgroup_count[2], &z)) {
      emit_doutw(b, xy, PdsStore::Common, compute.workgroup_count_reg, PdsWordPart::All64, last(), PdsSlotKind::Value, 0);
      emit_doutw(b, z, PdsStore::Common, compute.workgroup_count_reg + 2, PdsWordPart::Lower, last(), PdsSlotKind::Value, 0);
    }
  }
  emit_doutu(b, compute.task, false);
  emit_halt(b);
  return b.finish();
}

PdsStatus pds_build_data_upload(const PdsTarget& target, ArrayView<const PdsUploadEntry> entries, const PdsUscTask* kick, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  if (entries.size() > kPdsMaxUploadEntries || (entries.size() == 0 && kick == nullptr)) [[unlikely]] {
    b.emit(PdsStatus::Invalid, kNoWord);
    return b.finish();
  }
  for (uint32_t i = 0; i < entries.size(); ++i) {
    const PdsUploadEntry& entry = entries[i];
    const bool last = i + 1 == entries.size();
    if (entry.store != PdsStore::Common && entry.store != PdsStore::Unified) [[unlikely]] {
      b.emit(PdsStatus::Invalid, kNoWord);
      break;
    }
    switch (entry.kind) {
      case PdsUploadKind::Dma: {
        uint64_t src0 = 0;
        uint32_t src1 = 0;
        const PdsStatus status = pds_doutd_words(entry.value, entry.store, entry.offset, entry.dwords, last, &src0, &src1);
        if (status != PdsStatus::Ok) [[unlikely]] {
          b.emit(status, kNoWord);
          break;
        }
        PdsReg r0, r1;
        if (!b.const64(src0, &r0, PdsSlotKind::DoutdSource, i) || !b.const32(src1, &r1, PdsSlotKind::DoutdControl, i)) [[unlikely]] break;
        PdsDout dout;
        dout.dst = Dstdout::kD;
        dout.src0 = r0;
        dout.src1 = r1;
        dout.src2 = pds_const(0);
        uint32_t word = 0;
        b.emit(pds_encode_dout(target, dout, &word), word);
        break;
      }
      case PdsUploadKind::Word32:
      case PdsUploadKind::Word64: {
        const bool wide = entry.kind == PdsUploadKind::Word64;
        if (!wide && (entry.value >> 32) != 0) [[unlikely]] {
          b.emit(PdsStatus::Invalid, kNoWord);
          break;
        }
        PdsReg data;
        if (!b.const64(entry.value, &data, PdsSlotKind::DoutwData, i)) [[unlikely]] break;
        emit_doutw(b, data, entry.store, entry.offset, wide ? PdsWordPart::All64 : PdsWordPart::Lower, last, PdsSlotKind::DoutwControl, i);
        break;
      }
      default:
        b.emit(PdsStatus::Invalid, kNoWord);
        break;
    }
  }
  if (kick != nullptr) emit_doutu(b, *kick, false);
  emit_halt(b);
  return b.finish();
}

PdsStatus pds_build_set_view_index(const PdsTarget& target, PdsStore store, uint32_t offset, uint32_t view_index, PdsProgram* out) {
  PdsUploadEntry entry;
  entry.kind = PdsUploadKind::Word32;
  entry.store = store;
  entry.offset = offset;
  entry.value = view_index;
  return pds_build_data_upload(target, ArrayView<const PdsUploadEntry>(&entry, 1), nullptr, out);
}

PdsStatus pds_build_coefficient_loading(const PdsTarget& target, ArrayView<const PdsIterator> iterators, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  if (iterators.size() == 0 || iterators.size() > kPdsMaxIterators) [[unlikely]] {
    b.emit(PdsStatus::Invalid, kNoWord);
    return b.finish();
  }
  for (uint32_t i = 0; i < iterators.size(); ++i) {
    uint64_t source = 0;
    const PdsStatus status = pds_douti_word(iterators[i], i + 1 == iterators.size(), &source);
    if (status != PdsStatus::Ok) [[unlikely]] {
      b.emit(status, kNoWord);
      break;
    }
    PdsReg reg;
    if (!b.const64(source, &reg, PdsSlotKind::DoutiSource, i)) [[unlikely]] break;
    PdsDout dout;
    dout.dst = Dstdout::kI;
    dout.src0 = reg;
    dout.src1 = pds_const(0);   // (DOUTI reads src0 only, as DOUTU)
    dout.src2 = pds_const(0);
    uint32_t word = 0;
    b.emit(pds_encode_dout(target, dout, &word), word);
  }
  emit_halt(b);
  return b.finish();
}

PdsStatus pds_build_vertex(const PdsTarget& target, const PdsVertex& vertex, PdsProgram* out) {
  PvrRoguePdsBuilder b(target, out);
  if (vertex.attribute_count > kPdsMaxAttributes) [[unlikely]] {
    b.emit(PdsStatus::Invalid, kNoWord);
    return b.finish();
  }
  const bool vid = vertex.vertex_id_reg != kPdsNoRegister;
  const bool iid = vertex.instance_id_reg != kPdsNoRegister;
  // Both indices land in one All64 write when the instance index register follows the vertex index register.
  const bool together = vid && iid && vertex.vertex_id_reg <= 0xFFFFu && vertex.instance_id_reg == vertex.vertex_id_reg + 1;
  const uint32_t writes = vertex.attribute_count + (together ? 1u : (vid ? 1u : 0u) + (iid ? 1u : 0u));
  uint32_t written = 0;

  // Strides already loaded into temporaries (LIMM), reused by attributes with the same stride.
  uint32_t stride_values[kPdsMaxAttributes] = {};
  PdsReg stride_regs[kPdsMaxAttributes] = {};
  uint32_t strides = 0;
  PdsReg zero{};
  bool have_zero = false;

  for (uint32_t i = 0; i < vertex.attribute_count; ++i) {
    const PdsVertexAttribute& a = vertex.attributes[i];
    const bool last = ++written == writes;
    if (!fits40(a.address) || a.stride > 0xFFFFu) [[unlikely]] {   // (any byte address: DDMAD's ADDRESS has no alignment shift)
      b.emit(PdsStatus::Invalid, kNoWord);
      break;
    }
    // The element index.
    PdsReg index{};
    if (!a.per_instance) {
      index = pds_ptemp(kPtempVertexId);
    } else if (a.divisor == 1) {
      index = pds_ptemp(kPtempInstanceId);
    } else if (a.divisor == 0) {
      if (!have_zero) {
        if (!b.const32(0, &zero)) [[unlikely]] break;
        have_zero = true;
      }
      index = zero;
    } else {
      PdsReg divisor;
      if (!b.const32(a.divisor, &divisor) || !b.temp32(&index)) [[unlikely]] break;
      uint32_t word = 0;
      b.emit(pds_encode_idiv(index, pds_ptemp(kPtempInstanceId), divisor, false, &word), word);
    }
    // The stride, in a temporary (DDMAD's src1 is a temporary).
    PdsReg stride{};
    bool found = false;
    for (uint32_t s = 0; s < strides; ++s) {
      if (stride_values[s] == a.stride) {
        stride = stride_regs[s];
        found = true;
        break;
      }
    }
    if (!found) {
      if (!b.temp32(&stride)) [[unlikely]] break;
      uint32_t word = 0;
      b.emit(pds_encode_limm(stride, a.stride, false, false, &word), word);
      stride_values[strides] = a.stride;
      stride_regs[strides] = stride;
      ++strides;
    }
    uint64_t control = 0;
    const PdsStatus status = pds_ddmad_control(PdsStore::Unified, a.reg, a.dwords, last, &control);
    if (status != PdsStatus::Ok) [[unlikely]] {
      b.emit(status, kNoWord);
      break;
    }
    PdsReg base, control_reg;
    if (!b.const64(a.address, &base, PdsSlotKind::DdmadBase, i) || !b.const64(control, &control_reg, PdsSlotKind::DdmadControl, i)) [[unlikely]] {
      break;
    }
    uint32_t word = 0;
    b.emit(pds_encode_ddmad(index, stride, base, control_reg, false, false, &word), word);
  }

  const PdsReg ids = pds_ptemp(kPtempVertexId);   // (VERTEX_ID, INSTANCE_ID)
  if (together) {
    emit_doutw(b, ids, PdsStore::Unified, vertex.vertex_id_reg, PdsWordPart::All64, ++written == writes, PdsSlotKind::Value, 0);
  } else {
    if (vid) emit_doutw(b, ids, PdsStore::Unified, vertex.vertex_id_reg, PdsWordPart::Lower, ++written == writes, PdsSlotKind::Value, 0);
    if (iid) emit_doutw(b, ids, PdsStore::Unified, vertex.instance_id_reg, PdsWordPart::Upper, ++written == writes, PdsSlotKind::Value, 0);
  }
  emit_doutu(b, vertex.task, false);
  emit_halt(b);
  return b.finish();
}

}  // namespace hardware::pvr_rogue
