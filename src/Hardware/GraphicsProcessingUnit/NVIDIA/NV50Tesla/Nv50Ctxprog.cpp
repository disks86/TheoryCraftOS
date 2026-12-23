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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ctxprog.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50CtxprogBlocks.hpp"

namespace hardware::nv_nv50 {

namespace {

constexpr uint32_t kPgraphBase = 0x400000;
constexpr uint32_t kCtxRegisterMax = 0xffff;   // CTX bits 15:0: the register's word offset from 0x400000
constexpr uint32_t kBraIpMax = 0x1ff;          // BRA bits 16:8

}  // namespace

const char* nv50_ctx_error_name(Nv50CtxError error) {
  switch (error) {
    case Nv50CtxError::None: return "ok";
    case Nv50CtxError::ProgramTooLong: return "context program longer than 512 words";
    case Nv50CtxError::UnresolvedBranch: return "context program branch without a target";
    case Nv50CtxError::BadOperand: return "context program operand out of range";
    case Nv50CtxError::BadDefine: return "initial value outside its register run";
    case Nv50CtxError::ImageTooSmall: return "context image too small";
    case Nv50CtxError::Unsupported: return "not an NV50-family chip";
  }
  return "?";
}

Nv50CtxBuilder::Nv50CtxBuilder(Mode mode, uint16_t chipset, uint32_t unit_mask, bool memory_gddr5, ArrayView<uint32_t> out)
    : chip(chipset),
      units(unit_mask),
      nva3f(chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8 || chipset == 0xaf),
      nvaaf(chipset == 0xaa || chipset == 0xac),
      gddr5(memory_gddr5),
      mode_(mode),
      out_(out) {
  for (int16_t& label : labels_) label = -1;
}

void Nv50CtxBuilder::emit(uint32_t word) {
  if (mode_ != Mode::Program) return;
  if (count_ >= kCpMaxWords || count_ >= out_.size()) [[unlikely]] {
    fail(Nv50CtxError::ProgramTooLong);
    return;
  }
  out_[count_++] = word;
}

void Nv50CtxBuilder::store(uint32_t index, uint32_t value) {
  if (mode_ != Mode::Values || value == 0) return;   // the image starts zeroed
  if (index >= out_.size()) [[unlikely]] {
    fail(Nv50CtxError::ImageTooSmall);
    return;
  }
  out_[index] = value;
}

void Nv50CtxBuilder::mmio(uint32_t reg, uint32_t count) {
  if (reg < kPgraphBase || (reg & 3) != 0 || ((reg - kPgraphBase) >> 2) > kCtxRegisterMax || count == 0 || count > kCpLoadSrMax)
      [[unlikely]] {
    fail(Nv50CtxError::BadOperand);
    return;
  }
  const uint32_t word_offset = (reg - kPgraphBase) >> 2;
  if (count > kCpCtxMaxCount) {
    emit(kCpLoadSr | count);
    emit(kCpCtx | word_offset);
  } else {
    emit(kCpCtx | (count << 16) | word_offset);
  }
  mmio_reg_ = reg;
  mmio_base_ = pos;
  mmio_count_ = count;
  pos += count;
}

void Nv50CtxBuilder::def(uint32_t reg, uint32_t value) {
  if (reg < mmio_reg_ || (reg & 3) != 0 || ((reg - mmio_reg_) >> 2) >= mmio_count_) [[unlikely]] {
    fail(Nv50CtxError::BadDefine);
    return;
  }
  store(mmio_base_ + ((reg - mmio_reg_) >> 2), value);
}

void Nv50CtxBuilder::ddata(uint32_t count, uint32_t value) {
  for (uint32_t k = 0; k < count; ++k) store(pos + k, value);
  pos += count;
}

void Nv50CtxBuilder::xfer(uint32_t count, uint32_t value) {
  for (uint32_t k = 0; k < count; ++k) store(pos + 8 * k, value);
  pos += 8 * count;
  if (pos >= area_offset) {
    const uint32_t rows = (pos - area_offset) / 8;
    area_size = rows > area_size ? rows : area_size;
  }
}

void Nv50CtxBuilder::begin_area(uint32_t offset) {
  area_offset = offset;
  area_size = 0;
}

void Nv50CtxBuilder::strand(uint32_t index) { pos = area_offset + index; }

void Nv50CtxBuilder::prog_set(uint8_t flag, uint8_t state) { emit(kCpSet | (state ? kCpFlagOne : 0) | flag); }

void Nv50CtxBuilder::prog_wait(uint8_t flag, uint8_t state) { emit(kCpWait | (state ? kCpFlagOne : 0) | flag); }

void Nv50CtxBuilder::prog_bra(uint8_t flag, uint8_t state, uint8_t label) {
  if (mode_ != Mode::Program) return;
  if (label >= kMaxLabels) [[unlikely]] {
    fail(Nv50CtxError::BadOperand);
    return;
  }
  const uint32_t word = kCpBra | (state ? 0 : kCpBraClear) | flag;
  if (labels_[label] >= 0) {
    emit(word | (static_cast<uint32_t>(labels_[label]) << 8));
    return;
  }
  if (fixup_count_ >= kMaxFixups) [[unlikely]] {
    fail(Nv50CtxError::BadOperand);
    return;
  }
  fixups_[fixup_count_++] = Fixup{static_cast<uint16_t>(count_), label};
  emit(kCpPlaceholder | word);
}

void Nv50CtxBuilder::prog_label(uint8_t label) {
  if (mode_ != Mode::Program) return;
  if (label >= kMaxLabels || count_ > kBraIpMax) [[unlikely]] {
    fail(Nv50CtxError::BadOperand);
    return;
  }
  labels_[label] = static_cast<int16_t>(count_);
  for (uint8_t f = 0; f < fixup_count_; ++f) {
    Fixup& fixup = fixups_[f];
    if (fixup.label != label) continue;
    if (fixup.word < count_) out_[fixup.word] = (out_[fixup.word] & ~kCpPlaceholder) | (count_ << 8);
    fixup.label = 0xff;   // patched
  }
}

void Nv50CtxBuilder::prog_out(uint32_t word) { emit(word); }

void Nv50CtxBuilder::prog_lsr(uint32_t value) {
  if (mode_ != Mode::Program) return;
  if (value > kCpLoadSrMax) [[unlikely]] {
    fail(Nv50CtxError::BadOperand);
    return;
  }
  emit(kCpLoadSr | value);
}

void Nv50CtxBuilder::prog_pos(uint32_t position) {
  prog_lsr(position);
  emit(kCpSetContextPointer);
  pos = position;
}

Nv50CtxError Nv50CtxBuilder::finish() {
  if (error_ != Nv50CtxError::None) [[unlikely]] return error_;
  if (mode_ == Mode::Program) {
    for (uint8_t f = 0; f < fixup_count_; ++f)
      if (fixups_[f].label != 0xff) [[unlikely]] return Nv50CtxError::UnresolvedBranch;
  }
  return Nv50CtxError::None;
}

Nv50CtxError nv50_ctxprog_generate(const Nv50Chip& chip, uint32_t unit_mask, bool gddr5, Nv50Ctxprog* out) {
  if (chip.row == nullptr) [[unlikely]] return Nv50CtxError::Unsupported;
  *out = Nv50Ctxprog{};
  Nv50CtxBuilder builder(Nv50CtxBuilder::Mode::Program, chip.chipset, unit_mask, gddr5, ArrayView<uint32_t>(out->words));
  ctxgen::block_generate(builder);
  const Nv50CtxError error = builder.finish();
  if (error != Nv50CtxError::None) [[unlikely]] {
    *out = Nv50Ctxprog{};
    return error;
  }
  out->count = builder.words();
  out->image_words = builder.pos;
  return Nv50CtxError::None;
}

Nv50CtxError nv50_ctxvals_fill(const Nv50Chip& chip, uint32_t unit_mask, bool gddr5, ArrayView<uint32_t> image, uint32_t* image_words) {
  if (chip.row == nullptr) [[unlikely]] return Nv50CtxError::Unsupported;
  for (uint32_t& word : image) word = 0;
  Nv50CtxBuilder builder(Nv50CtxBuilder::Mode::Values, chip.chipset, unit_mask, gddr5, image);
  ctxgen::block_generate(builder);
  const Nv50CtxError error = builder.finish();
  if (error != Nv50CtxError::None) [[unlikely]] return error;
  if (builder.pos > image.size()) [[unlikely]] return Nv50CtxError::ImageTooSmall;
  if (image_words) *image_words = builder.pos;
  return Nv50CtxError::None;
}

}  // namespace hardware::nv_nv50
