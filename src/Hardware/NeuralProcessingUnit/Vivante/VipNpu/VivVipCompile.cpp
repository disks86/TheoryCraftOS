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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCompile.hpp"

namespace hardware::viv_vip {

namespace {

constexpr uint64_t kPartAlignment = kDescriptorAlignment;   // 64
constexpr uint64_t kMaxBufferBytes = 0xFFFFFFFFull;

constexpr uint64_t align_up(uint64_t value) { return (value + kPartAlignment - 1) & ~(kPartAlignment - 1); }

// Places a part of `bytes` at the end of the layout so far.
uint64_t place(uint64_t* end, uint64_t bytes) {
  const uint64_t at = *end;
  *end = align_up(at + bytes);
  return at;
}

// Little-endian words into the device buffer's bytes.
void store_words(ArrayView<const uint32_t> words, ByteView out) {
  uint64_t at = 0;
  for (const uint32_t word : words) {
    out[at] = static_cast<uint8_t>(word);
    out[at + 1] = static_cast<uint8_t>(word >> 8);
    out[at + 2] = static_cast<uint8_t>(word >> 16);
    out[at + 3] = static_cast<uint8_t>(word >> 24);
    at += 4;
  }
}

uint32_t nn_descriptor_slot(const VivVipChip& chip) { return static_cast<uint32_t>(align_up(chip.nn_descriptor_bytes)); }

}  // namespace

const char* compile_error_name(CompileError error) {
  switch (error) {
    case CompileError::None: return "none";
    case CompileError::Lowering: return "lowering refused";
    case CompileError::Tiling: return "tiling";
    case CompileError::Coefficients: return "coefficients";
    case CompileError::Sram: return "VIP SRAM plan";
    case CompileError::Tp: return "TP plan";
    case CompileError::NoTpCores: return "no TP cores";
    case CompileError::HeaderCores: return "too many NN cores for the v8 header";
    case CompileError::TooLarge: return "too large";
    case CompileError::NotCompiled: return "not compiled";
    case CompileError::BufferTooSmall: return "buffer too small";
    case CompileError::Stream: return "stream";
    case CompileError::Misaligned: return "misaligned buffer";
    case CompileError::OutOfMemory: return "out of memory";
  }
  return "?";
}

void VivVipOperation::reset() {
  compiled_ = false;
  addition_ = false;
  coefficients_.clear();
  info_ = VivVipCoefficientInfo{};
  tiling_ = VivVipTiling{};
  sram_ = VivVipSramPlan{};
  layout_ = VivVipLayout{};
  in_h_ = in_w_ = in_c_ = out_h_ = out_w_ = out_c_ = 0;
  tp_cores_ = 0;
  lowering_error_ = LoweringError::None;
  tiling_error_ = TilingError::None;
  coefficient_error_ = CoefficientError::None;
  sram_error_ = SramError::None;
  tp_error_ = TpError::None;
}

CompileError VivVipOperation::finish_nn(const VivVipChip& chip) {
  if (!chip.coefficient_header_fits) [[unlikely]] return CompileError::HeaderCores;
  tiling_error_ = compute_tiling(tiling_input(job_, chip), &tiling_);
  if (tiling_error_ != TilingError::None) [[unlikely]] return CompileError::Tiling;
  coefficient_error_ = chip.nn_version == 8
                           ? encode_coefficients_v8(job_.kernel_set(), chip.nn_cores, tiling_.superblocks, coefficients_, &info_)
                           : encode_coefficients_v7(job_.kernel_set(), chip.nn_cores, chip.zrl_bits, tiling_.superblocks, coefficients_, &info_);
  if (coefficient_error_ == CoefficientError::OutOfMemory) [[unlikely]] return CompileError::OutOfMemory;
  if (coefficient_error_ != CoefficientError::None) [[unlikely]] return CompileError::Coefficients;
  VivVipSramInput si;
  si.nn_version = chip.nn_version;
  si.sram_bytes = chip.vip_sram_bytes;
  si.coefficient_cache = info_.cache_bytes;
  si.tile_x = tiling_.tile_x;
  si.tile_y = tiling_.tile_y;
  si.superblocks = tiling_.superblocks;
  si.kernel_xy = job_.kernel_xy;
  si.input_channels = job_.in_z;
  si.output_channels = job_.out_z;
  sram_error_ = plan_sram(si, &sram_);
  if (sram_error_ != SramError::None) [[unlikely]] return CompileError::Sram;
  return CompileError::None;
}

CompileError VivVipOperation::plan_tp(uint32_t base, VivVipTpPlan* transpose, VivVipTpPlan* reshuffle, VivVipTpPlan* detranspose) {
  const VivVipLayout& l = layout_;
  // The offsets fit 32 bits (checked when the layout was made); base + offset is checked by each plan.
  const uint32_t input = static_cast<uint32_t>(l.input), planar = static_cast<uint32_t>(l.planar_input);
  const uint32_t reshuffled = static_cast<uint32_t>(l.reshuffled), planar_out = static_cast<uint32_t>(l.planar_output);
  const uint32_t output = static_cast<uint32_t>(l.output);
  auto at = [base](uint32_t offset, uint32_t* address) {
    if (offset > 0xFFFFFFFFu - base) [[unlikely]] return false;
    *address = base + offset;
    return true;
  };
  uint32_t a_in = 0, a_planar = 0, a_reshuffled = 0, a_planar_out = 0, a_out = 0;
  if (!at(input, &a_in) || !at(planar, &a_planar) || !at(reshuffled, &a_reshuffled) || !at(planar_out, &a_planar_out) || !at(output, &a_out))
    [[unlikely]] {
    tp_error_ = TpError::Address;
    return CompileError::Tp;
  }
  tp_error_ = plan_transpose(in_h_, in_w_, in_c_, job_.input_zero_point, a_in, a_planar, transpose);
  if (tp_error_ == TpError::None && job_.reshuffle) {
    VivVipReshuffle s;
    s.x = job_.source_x;
    s.y = job_.source_y;
    s.channels = job_.source_z;
    s.pad_x = job_.reshuffle_pad_x;
    s.pad_y = job_.reshuffle_pad_y;
    s.out_x = job_.in_x;
    s.out_y = job_.in_y;
    tp_error_ = plan_reshuffle(s, job_.input_zero_point, tp_cores_, a_planar, a_reshuffled, reshuffle);
  }
  if (tp_error_ == TpError::None) tp_error_ = plan_detranspose(out_h_, out_w_, out_c_, job_.output_zero_point, a_planar_out, a_out, detranspose);
  return tp_error_ == TpError::None ? CompileError::None : CompileError::Tp;
}

CompileError VivVipOperation::compile_convolution(const NpuConvolution& c, const VivVipChip& chip, const VivVipLoweringOptions& options) {
  reset();
  chip_ = chip;
  if (chip.tp_cores == 0 || chip.tp_cores > kMaxTpCores) [[unlikely]] return CompileError::NoTpCores;
  tp_cores_ = chip.tp_cores;
  lowering_error_ = lower_convolution(c, chip, options, &job_);
  if (lowering_error_ == LoweringError::OutOfMemory) [[unlikely]] return CompileError::OutOfMemory;
  if (lowering_error_ != LoweringError::None) [[unlikely]] return CompileError::Lowering;
  if (const CompileError e = finish_nn(chip); e != CompileError::None) [[unlikely]] return e;
  in_h_ = c.input_height, in_w_ = c.input_width, in_c_ = c.input_channels;
  out_h_ = c.output_height, out_w_ = c.output_width, out_c_ = c.output_channels;

  const uint64_t in_bytes = static_cast<uint64_t>(in_h_) * in_w_ * in_c_;
  const uint64_t out_bytes = static_cast<uint64_t>(out_h_) * out_w_ * out_c_;
  const uint64_t planes = chip.nn_version == 8 ? job_.out_z : info_.padded_channels;
  const uint64_t plane = static_cast<uint64_t>(job_.result_x) * job_.result_y;
  const uint64_t tp_descriptors = 2 + (job_.reshuffle ? kMaxTpCores : 0);
  uint64_t end = 0;
  layout_.input = place(&end, layout_.input_bytes = in_bytes);
  layout_.planar_input = place(&end, layout_.planar_input_bytes = in_bytes);
  if (job_.reshuffle) layout_.reshuffled = place(&end, layout_.reshuffled_bytes = static_cast<uint64_t>(job_.in_x) * job_.in_y * job_.in_z);
  layout_.planar_output = place(&end, layout_.planar_output_bytes = planes * plane);
  layout_.output = place(&end, layout_.output_bytes = out_bytes);
  layout_.coefficients = place(&end, layout_.coefficient_bytes = coefficients_.size());
  layout_.descriptors = place(&end, layout_.descriptor_bytes = nn_descriptor_slot(chip) + tp_descriptors * kTpDescriptorBytes);
  layout_.total = end;
  if (end > kMaxBufferBytes) [[unlikely]] return CompileError::TooLarge;
  // The TP plans at GPU address 0: every size check, before any memory exists.
  if (const CompileError e = plan_tp(0, &transpose_, &reshuffle_, &detranspose_); e != CompileError::None) [[unlikely]] return e;
  compiled_ = true;
  return CompileError::None;
}

CompileError VivVipOperation::compile_addition(uint32_t height, uint32_t width, uint32_t channels, NpuQuantization a, NpuQuantization b,
                                               NpuQuantization output, bool subtract, const VivVipChip& chip) {
  reset();
  chip_ = chip;
  addition_ = true;
  lowering_error_ = lower_addition(height, width, channels, a, b, output, subtract, chip, &job_);
  if (lowering_error_ == LoweringError::OutOfMemory) [[unlikely]] return CompileError::OutOfMemory;
  if (lowering_error_ != LoweringError::None) [[unlikely]] return CompileError::Lowering;
  if (const CompileError e = finish_nn(chip); e != CompileError::None) [[unlikely]] return e;
  const uint64_t elements = static_cast<uint64_t>(height) * width * channels;
  const uint64_t planes = chip.nn_version == 8 ? job_.out_z : info_.padded_channels;
  const uint64_t plane = static_cast<uint64_t>(job_.result_x) * job_.result_y;
  uint64_t end = 0;
  layout_.input = place(&end, layout_.input_bytes = 2 * elements);
  layout_.planar_input = layout_.input;
  layout_.planar_input_bytes = layout_.input_bytes;
  layout_.planar_output = place(&end, layout_.planar_output_bytes = planes * plane);
  layout_.output = layout_.planar_output;
  layout_.output_bytes = elements;
  layout_.coefficients = place(&end, layout_.coefficient_bytes = coefficients_.size());
  layout_.descriptors = place(&end, layout_.descriptor_bytes = nn_descriptor_slot(chip));
  layout_.total = end;
  if (end > kMaxBufferBytes) [[unlikely]] return CompileError::TooLarge;
  compiled_ = true;
  return CompileError::None;
}

CompileError VivVipOperation::emit(ByteView buffer, uint32_t base, const JobOptions& options, viv_gc::VivGcCommandWriter& stream) {
  if (!compiled_) [[unlikely]] return CompileError::NotCompiled;
  if (buffer.size() < layout_.total) [[unlikely]] return CompileError::BufferTooSmall;
  if ((base & (kPartAlignment - 1)) != 0) [[unlikely]] return CompileError::Misaligned;
  if (layout_.total > kMaxBufferBytes - base) [[unlikely]] return CompileError::TooLarge;
  const VivVipChip& chip = chip_;

  // Coefficients.
  if (!buffer.subview(layout_.coefficients, layout_.coefficient_bytes).copy_from(coefficients_.view())) [[unlikely]]
    return CompileError::BufferTooSmall;

  // The NN descriptor.
  const uint32_t descriptors = base + static_cast<uint32_t>(layout_.descriptors);
  const uint32_t nn_input = base + static_cast<uint32_t>(job_.reshuffle ? layout_.reshuffled : layout_.planar_input);
  VivVipNnDescriptor nn;
  fill_nn_descriptor(job_, chip, tiling_, sram_, nn_input, base + static_cast<uint32_t>(layout_.planar_output),
                     base + static_cast<uint32_t>(layout_.coefficients), &nn);
  uint32_t words[kNnDescriptorMaxWords];
  const uint32_t nn_words = chip.nn_descriptor_bytes / 4;
  // Every field was range-checked when the job was lowered and tiled; a refusal here is a size the checks above missed.
  if (!pack_nn_descriptor(nn, ArrayView<uint32_t>(words).first(nn_words)).ok) [[unlikely]] return CompileError::TooLarge;
  store_words(ArrayView<const uint32_t>(words).first(nn_words), buffer.subview(layout_.descriptors, nn_words * 4ull));

  if (addition_) {
    append_nn_job(stream, descriptors, options);
    append_epilogue(stream);
    return stream.ok() ? CompileError::None : CompileError::Stream;
  }

  // The TP descriptors after it, each plan's descriptors 128 bytes apart.
  if (const CompileError e = plan_tp(base, &transpose_, &reshuffle_, &detranspose_); e != CompileError::None) [[unlikely]] return e;
  const VivVipTpPlan& transpose = transpose_;
  const VivVipTpPlan& reshuffle = reshuffle_;
  const VivVipTpPlan& detranspose = detranspose_;
  uint64_t offset = layout_.descriptors + nn_descriptor_slot(chip);
  uint32_t tp_words[kMaxTpCores * kTpDescriptorWords];
  auto put = [&](const VivVipTpPlan& plan, uint32_t* address) {
    const uint32_t count = plan.cores * kTpDescriptorWords;
    if (!pack_tp_plan(plan, ArrayView<uint32_t>(tp_words).first(count)).ok) [[unlikely]] return false;
    store_words(ArrayView<const uint32_t>(tp_words).first(count), buffer.subview(offset, count * 4ull));
    *address = base + static_cast<uint32_t>(offset);
    offset += count * 4ull;
    return true;
  };
  uint32_t transpose_at = 0, reshuffle_at = 0, detranspose_at = 0;
  if (!put(transpose, &transpose_at) || (job_.reshuffle && !put(reshuffle, &reshuffle_at)) || !put(detranspose, &detranspose_at)) [[unlikely]] {
    tp_error_ = TpError::ImageSize;
    return CompileError::Tp;
  }

  // The stream (10.3): the jobs in order, then the epilogue.
  append_tp_plan(stream, transpose, transpose_at, options);
  if (job_.reshuffle) append_tp_plan(stream, reshuffle, reshuffle_at, options);
  append_nn_job(stream, descriptors, options);
  append_tp_plan(stream, detranspose, detranspose_at, options);
  append_epilogue(stream);
  return stream.ok() ? CompileError::None : CompileError::Stream;
}

}  // namespace hardware::viv_vip
