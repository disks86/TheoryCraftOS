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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"

namespace hardware::viv_vip {

namespace {

// Puts values into fields of a word view; the first value that does not fit its field (or a field beyond the view) marks the writer failed
// and is remembered by name. Nothing is written after a failure.
class FieldWriter {
 public:
  explicit FieldWriter(ArrayView<uint32_t> words) : words_(words) {
    for (uint32_t& word : words_) word = 0;
  }
  void set(const char* name, VivVipField field, uint32_t value) {
    if (!ok_) [[unlikely]] return;
    if (field.word >= words_.size() || value > field.max()) [[unlikely]] {
      ok_ = false;
      failed_ = name;
      return;
    }
    uint32_t& word = words_[field.word];
    word = (word & ~field.mask()) | field.place(value);
  }
  void set_bool(const char* name, VivVipField field, bool value) { set(name, field, value ? 1u : 0u); }
  void fail(const char* name) {
    if (!ok_) return;
    ok_ = false;
    failed_ = name;
  }
  DescriptorResult result() const {
    DescriptorResult r;
    r.ok = ok_;
    r.field = failed_;
    return r;
  }

 private:
  ArrayView<uint32_t> words_;
  bool ok_ = true;
  const char* failed_ = nullptr;
};

bool fits_signed(int32_t value, uint32_t bits) {
  const int32_t low = -(int32_t{1} << (bits - 1)), high = (int32_t{1} << (bits - 1)) - 1;
  return value >= low && value <= high;
}

}  // namespace

uint32_t data_type_bytes(DataType type) {
  switch (type) {
    case DataType::Uint8:
    case DataType::Int8: return 1;
    case DataType::Fp16:
    case DataType::Uint16:
    case DataType::Int16:
    case DataType::Bf16: return 2;
    case DataType::Uint4:
    case DataType::Int4: return 0;
  }
  return 0;
}

DescriptorResult pack_nn_descriptor(const VivVipNnDescriptor& d, ArrayView<uint32_t> out) {
  if (out.size() < kNnDescriptorMinWords) [[unlikely]] {
    DescriptorResult r;
    r.field = "view";
    return r;
  }
  FieldWriter w(out);
  // word 0
  w.set_bool("layer_type", kNnLayerType, d.fully_connected);
  w.set_bool("no_z_offset", kNnNoZOffset, d.no_z_offset);
  w.set("kernel_xy_size", kNnKernelXySize, d.kernel_xy_size);
  if (d.kernel_z_size > 0xFFFFF) [[unlikely]] w.fail("kernel_z_size");
  w.set("kernel_z_size", kNnKernelZSize, d.kernel_z_size & 0x3FFF);
  w.set("kernel_z_size2", kNnKernelZSize2, (d.kernel_z_size >> 14) & 0x3F);
  w.set("kernels_per_core", kNnKernelsPerCore, d.kernels_per_core);
  w.set("pooling", kNnPooling, static_cast<uint32_t>(d.pooling));
  w.set("pooling_xy_size", kNnPoolingXySize, d.pooling_xy_size);
  w.set_bool("prelu", kNnPrelu, d.prelu);
  w.set_bool("nn_layer_flush", kNnNnLayerFlush, d.layer_flush);
  // data types: bits 1:0, bit 2, bit 3
  const uint32_t kernel_type = static_cast<uint32_t>(d.kernel_type), input_type = static_cast<uint32_t>(d.input_type),
                 output_type = static_cast<uint32_t>(d.output_type);
  if ((kernel_type | input_type | output_type) > 0xF) [[unlikely]] w.fail("data_type");
  w.set("kernel_data_type", kNnKernelDataType, kernel_type & 3);
  w.set("in_image_data_type", kNnInImageDataType, input_type & 3);
  w.set("out_image_data_type", kNnOutImageDataType, output_type & 3);
  w.set("kernel_data_type_bit_2", kNnKernelDataTypeBit2, (kernel_type >> 2) & 1);
  w.set("in_image_data_type_bit_2", kNnInImageDataTypeBit2, (input_type >> 2) & 1);
  w.set("out_image_data_type_bit_2", kNnOutImageDataTypeBit2, (output_type >> 2) & 1);
  w.set("kernel_data_type_bit_3", kNnUnused73High, (kernel_type >> 3) & 1);
  w.set("in_image_data_type_bit_3", kNnUnused8High, (input_type >> 3) & 1);
  w.set("out_image_data_type_bit_3", kNnUnused9Low, (output_type >> 3) & 1);
  // input image
  w.set("in_image_x_size", kNnInImageXSize, d.in_x_size);
  w.set("in_image_y_size", kNnInImageYSize, d.in_y_size);
  w.set("in_image_x_stride", kNnInImageXStride, d.in_x_stride);
  w.set("in_image_y_stride", kNnInImageYStride, d.in_y_stride);
  // offsets: two's complement in offset_bits bits, bits 2:0 / 3 / 4
  if (d.offset_bits < 3 || d.offset_bits > 5) [[unlikely]] w.fail("offset_bits");
  else if (!fits_signed(d.in_x_offset, d.offset_bits)) [[unlikely]] w.fail("in_image_x_offset");
  else if (!fits_signed(d.in_y_offset, d.offset_bits)) [[unlikely]] w.fail("in_image_y_offset");
  else {
    const uint32_t x = twos_complement(d.in_x_offset, d.offset_bits), y = twos_complement(d.in_y_offset, d.offset_bits);
    w.set("in_image_x_offset", kNnInImageXOffset, x & 7);
    w.set("in_image_y_offset", kNnInImageYOffset, y & 7);
    if (d.offset_bits >= 4) {
      w.set("in_image_x_offset_bit_3", kNnInImageXOffsetBit3, (x >> 3) & 1);
      w.set("in_image_y_offset_bit_3", kNnInImageYOffsetBit3, (y >> 3) & 1);
    }
    if (d.offset_bits >= 5) {
      w.set("in_image_x_offset_bit_4", kNnUnused72, (x >> 4) & 1);
      w.set("in_image_y_offset_bit_4", kNnUnused73Low, (y >> 4) & 1);
    }
  }
  w.set("in_image_address", kNnInImageAddress, d.in_address);
  w.set("in_image_border_mode", kNnInImageBorderMode, d.border_mode);
  w.set("in_image_border_const", kNnInImageBorderConst, d.border_const);
  // requantisation
  w.set_bool("relu", kNnRelu, d.relu);
  if (d.post_multiplier > 0x7FFFFF) [[unlikely]] w.fail("post_multiplier");
  w.set("post_multiplier", kNnPostMultiplier, d.post_multiplier & 1);
  w.set("post_multiplier_1_to_6", kNnPostMultiplier1To6, (d.post_multiplier >> 1) & 0x3F);
  w.set("post_multiplier_7_to_14", kNnPostMultiplier7To14, (d.post_multiplier >> 7) & 0xFF);
  w.set("post_multiplier_15_to_22", kNnPostMultiplier15To22, (d.post_multiplier >> 15) & 0xFF);
  if (d.post_shift > 0x7F) [[unlikely]] w.fail("post_shift");
  w.set("post_shift", kNnPostShift, d.post_shift & 0x1F);
  w.set("post_shift_bit_5_6", kNnPostShiftBit56, (d.post_shift >> 5) & 3);
  w.set_bool("per_channel_post_mul", kNnPerChannelPostMul, d.per_channel_post_mul);
  w.set("rounding_mode", kNnRoundingMode, d.rounding_mode);
  w.set("coef_zero_point", kNnCoefZeroPoint, d.coef_zero_point);
  w.set("out_zero_point", kNnOutZeroPoint, d.out_zero_point);
  // output image
  w.set_bool("no_flush", kNnNoFlush, d.no_flush);
  w.set("out_image_x_size", kNnOutImageXSize, d.out_x_size);
  w.set("out_image_y_size", kNnOutImageYSize, d.out_y_size);
  w.set("out_image_z_size", kNnOutImageZSize, d.out_z_size);
  w.set("out_image_x_stride", kNnOutImageXStride, d.out_x_stride);
  w.set("out_image_y_stride", kNnOutImageYStride, d.out_y_stride);
  w.set("out_image_tile_x_size", kNnOutImageTileXSize, d.tile_x);
  w.set("out_image_tile_y_size", kNnOutImageTileYSize, d.tile_y);
  w.set("out_image_address", kNnOutImageAddress, d.out_address);
  // kernel
  w.set("kernel_y_size", kNnKernelYSize, d.kernel_y_size);
  if ((d.kernel_address & (kDescriptorAlignment - 1)) != 0) [[unlikely]] w.fail("kernel_address");
  w.set("kernel_address", kNnKernelAddress, d.kernel_address >> 6);
  w.set_bool("depthwise", kNnDepthwise, d.depthwise);
  w.set_bool("kernel_direct_stream_from_VIP_sram", kNnKernelDirectStreamFromVipSram, d.kernel_from_sram);
  // caching
  w.set("image_caching_mode", kNnImageCachingMode, static_cast<uint32_t>(d.image_caching));
  w.set("kernel_caching_mode", kNnKernelCachingMode, static_cast<uint32_t>(d.kernel_caching));
  w.set("partial_cache_data_unit", kNnPartialCacheDataUnit, d.partial_cache_data_unit);
  w.set("kernel_pattern_msb", kNnKernelPatternMsb, d.kernel_pattern_msb);
  w.set("kernel_pattern_low", kNnKernelPatternLow, d.kernel_pattern_low);
  w.set("kernel_pattern_high", kNnKernelPatternHigh, d.kernel_pattern_high);
  w.set("kernel_cache_start_address", kNnKernelCacheStartAddress, d.kernel_cache_start);
  w.set("kernel_cache_end_address", kNnKernelCacheEndAddress, d.kernel_cache_end);
  w.set("image_cache_start_address", kNnImageCacheStartAddress, d.image_cache_start);
  w.set("image_cache_end_address", kNnImageCacheEndAddress, d.image_cache_end);
  // circular buffers
  w.set("out_image_circular_buf_size", kNnOutImageCircularBufSize, d.out_circular_size);
  w.set("out_image_circular_buf_end_addr_plus_1", kNnOutImageCircularBufEndAddrPlus1, d.out_circular_end);
  w.set("in_image_circular_buf_size", kNnInImageCircularBufSize, d.in_circular_size);
  w.set("in_image_circular_buf_end_addr_plus_1", kNnInImageCircularBufEndAddrPlus1, d.in_circular_end);
  // the rest
  w.set_bool("brick_mode", kNnBrickMode, d.brick_mode);
  w.set("brick_distance", kNnBrickDistance, d.brick_distance);
  w.set_bool("unused7_1", kNnUnused71, d.vendor_word18_bit28);
  if (d.mesa_words_28_30) {
    w.set("further3", kNnFurther3, kMesaWord28);
    w.set("further4", kNnFurther4, kMesaWord29);
    w.set("further5", kNnFurther5, kMesaWord30);
  }
  return w.result();
}

DescriptorResult pack_tp_descriptor(const VivVipTpDescriptor& d, ArrayView<uint32_t> out) {
  if (out.size() < kTpDescriptorWords) [[unlikely]] {
    DescriptorResult r;
    r.field = "view";
    return r;
  }
  FieldWriter w(out);
  auto set_signed16 = [&w](const char* name, VivVipField field, int32_t value) {
    if (value < -32768 || value > 32767) [[unlikely]] {
      w.fail(name);
      return;
    }
    w.set(name, field, static_cast<uint32_t>(value) & 0xFFFF);
  };
  w.set("in_image_x_size", kTpInImageXSize, d.in_x_size);
  w.set("in_image_y_size", kTpInImageYSize, d.in_y_size);
  w.set("in_image_z_size", kTpInImageZSize, d.in_z_size);
  w.set("in_image_stride", kTpInImageStride, d.in_stride);
  w.set("in_image_slice", kTpInImageSlice, d.in_slice);
  set_signed16("in_window_x_start", kTpInWindowXStart, d.in_window_x_start);
  set_signed16("in_window_y_start", kTpInWindowYStart, d.in_window_y_start);
  set_signed16("in_window_x_end", kTpInWindowXEnd, d.in_window_x_end);
  set_signed16("in_window_y_end", kTpInWindowYEnd, d.in_window_y_end);
  // word 6
  w.set("in_tile_sequence", kTpInTileSequence, d.in_tile_sequence);
  w.set_bool("in_tile_global_mem", kTpInTileGlobalMem, d.in_tile_global_mem);
  w.set_bool("in_image_global_mem", kTpInImageGlobalMem, d.in_image_global_mem);
  w.set_bool("alu_i2f_enable", kTpAluI2fEnable, d.alu_i2f);
  w.set_bool("alu_square_enable", kTpAluSquareEnable, d.alu_square);
  w.set("alu_horz_processing", kTpAluHorzProcessing, d.alu_horz_processing);
  w.set("alu_horz_proc_count", kTpAluHorzProcCount, d.alu_horz_proc_count);
  w.set_bool("alu_horz_proc_stride", kTpAluHorzProcStride, d.alu_horz_proc_stride);
  w.set("alu_vert_processing", kTpAluVertProcessing, d.alu_vert_processing);
  w.set("alu_vert_proc_count", kTpAluVertProcCount, d.alu_vert_proc_count);
  w.set_bool("alu_vert_proc_stride", kTpAluVertProcStride, d.alu_vert_proc_stride);
  w.set_bool("alu_nms_enable", kTpAluNmsEnable, d.alu_nms);
  w.set_bool("alu_pwl_enable", kTpAluPwlEnable, d.alu_pwl);
  w.set_bool("alu_mult_enable", kTpAluMultEnable, d.alu_mult);
  w.set_bool("alu_f2i_enable", kTpAluF2iEnable, d.alu_f2i);
  w.set_bool("alu_load_pwl_lut", kTpAluLoadPwlLut, d.alu_load_pwl_lut);
  w.set_bool("alu_load_pwl_lut_global_mem", kTpAluLoadPwlLutGlobalMem, d.alu_load_pwl_lut_global_mem);
  w.set("in_tile_list_address", kTpInTileListAddress, d.in_tile_list_address);
  w.set("in_tile_x_size", kTpInTileXSize, d.in_tile_x_size);
  w.set("in_tile_y_size", kTpInTileYSize, d.in_tile_y_size);
  w.set("in_tile_x_inc", kTpInTileXInc, d.in_tile_x_inc);
  w.set("in_tile_y_inc", kTpInTileYInc, d.in_tile_y_inc);
  w.set("in_image_base_address", kTpInImageBaseAddress, d.in_address);
  w.set("alu_load_pwl_lut_address", kTpAluLoadPwlLutAddress, d.alu_load_pwl_lut_address);
  // word 12
  w.set_bool("out_tile_skip_at_border", kTpOutTileSkipAtBorder, d.out_tile_skip_at_border);
  w.set_bool("out_image_global_mem", kTpOutImageGlobalMem, d.out_image_global_mem);
  w.set_bool("out_loop_1_reset", kTpOutLoop1Reset, d.out_loop_1_reset);
  w.set_bool("out_loop_2_reset", kTpOutLoop2Reset, d.out_loop_2_reset);
  w.set_bool("out_loop_3_reset", kTpOutLoop3Reset, d.out_loop_3_reset);
  w.set_bool("out_brick_mode", kTpOutBrickMode, d.out_brick_mode);
  w.set_bool("alu_z_filter_mode", kTpAluZFilterMode, d.alu_z_filter);
  w.set("in_window_z_start_overfetch", kTpInWindowZStartOverfetch, d.in_window_z_start_overfetch);
  w.set("in_window_z_end_overfetch", kTpInWindowZEndOverfetch, d.in_window_z_end_overfetch);
  w.set("alu_square_preshift", kTpAluSquarePreshift, d.alu_square_preshift);
  w.set("in_image_data_type", kTpInImageDataType, static_cast<uint32_t>(d.in_type));
  w.set("out_image_data_type", kTpOutImageDataType, static_cast<uint32_t>(d.out_type));
  w.set_bool("alu_pwl_sign_support", kTpAluPwlSignSupport, d.alu_pwl_sign_support);
  w.set_bool("alu_relu_enable", kTpAluReluEnable, d.alu_relu);
  w.set_bool("no_flush", kTpNoFlush, d.no_flush);
  w.set_bool("last", kTpLast, d.last);
  w.set("out_image_base_address", kTpOutImageBaseAddress, d.out_address);
  // output loops
  static constexpr VivVipField kIncs[7] = {kTpOutLoop0Inc, kTpOutLoop1Inc, kTpOutLoop2Inc, kTpOutLoop3Inc,
                                           kTpOutLoop4Inc, kTpOutLoop5Inc, kTpOutLoop6Inc};
  static constexpr VivVipField kCounts[6] = {kTpOutLoop0Count, kTpOutLoop1Count, kTpOutLoop2Count,
                                             kTpOutLoop3Count, kTpOutLoop4Count, kTpOutLoop5Count};
  for (uint32_t i = 0; i < 7; ++i) w.set("out_loop_inc", kIncs[i], d.out_loop_inc[i]);
  for (uint32_t i = 0; i < 6; ++i) w.set("out_loop_count", kCounts[i], d.out_loop_count[i]);
  // word 24
  w.set_bool("alu_filter_pwl_swap", kTpAluFilterPwlSwap, d.alu_filter_pwl_swap);
  w.set("flat_rounding_mode", kTpFlatRoundingMode, d.flat_rounding_mode);
  w.set("integer_rounding_mode", kTpIntegerRoundingMode, d.integer_rounding_mode);
  w.set("alu_input_preshift", kTpAluInputPreshift, d.alu_input_preshift);
  if (d.alu_output_postshift > 0x7F) [[unlikely]] w.fail("alu_output_postshift");
  w.set("alu_output_postshift", kTpAluOutputPostshift, d.alu_output_postshift & 0x1F);
  w.set("alu_output_postshift_5_6", kTpAluOutputPostshift56, (d.alu_output_postshift >> 5) & 3);
  w.set("alu_reorder_bits_used", kTpAluReorderBitsUsed, d.alu_reorder_bits_used);
  w.set_bool("alu_reorder_loop_2_mode", kTpAluReorderLoop2Mode, d.alu_reorder_loop_2_mode);
  w.set("in_image_border_mode", kTpInImageBorderMode, d.border_mode);
  // circular buffers, zero points, scale
  w.set("in_image_circular_buf_size", kTpInImageCircularBufSize, d.in_circular_size);
  w.set("in_image_circular_buf_end_address_plus_1", kTpInImageCircularBufEndAddressPlus1, d.in_circular_end);
  w.set("out_image_circular_buf_size", kTpOutImageCircularBufSize, d.out_circular_size);
  w.set("out_image_circular_buf_end_address_plus_1", kTpOutImageCircularBufEndAddressPlus1, d.out_circular_end);
  w.set("in_image_border_const", kTpInImageBorderConst, d.border_const);
  w.set("coef_zp", kTpCoefZp, d.coef_zp);
  w.set("in_zp", kTpInZp, d.in_zp);
  w.set("out_zp", kTpOutZp, d.out_zp);
  w.set("alu_output_post_multiplier", kTpAluOutputPostMultiplier, d.alu_output_post_multiplier);
  return w.result();
}

bool unpack_nn_descriptor(ArrayView<const uint32_t> words, uint32_t offset_bits, VivVipNnDescriptor* out) {
  if (words.size() < kNnDescriptorMinWords || offset_bits < 3 || offset_bits > 5 || !out) [[unlikely]] return false;
  auto get = [&words](VivVipField field) { return field.take(words[field.word]); };
  VivVipNnDescriptor d;
  d.fully_connected = get(kNnLayerType) != 0;
  d.no_z_offset = get(kNnNoZOffset) != 0;
  d.kernel_xy_size = get(kNnKernelXySize);
  d.kernel_z_size = get(kNnKernelZSize) | (get(kNnKernelZSize2) << 14);
  d.kernels_per_core = get(kNnKernelsPerCore);
  d.pooling = static_cast<Pooling>(get(kNnPooling));
  d.pooling_xy_size = get(kNnPoolingXySize);
  d.prelu = get(kNnPrelu) != 0;
  d.layer_flush = get(kNnNnLayerFlush) != 0;
  d.kernel_type = static_cast<DataType>(get(kNnKernelDataType) | (get(kNnKernelDataTypeBit2) << 2) | (get(kNnUnused73High) << 3));
  d.input_type = static_cast<DataType>(get(kNnInImageDataType) | (get(kNnInImageDataTypeBit2) << 2) | (get(kNnUnused8High) << 3));
  d.output_type = static_cast<DataType>(get(kNnOutImageDataType) | (get(kNnOutImageDataTypeBit2) << 2) | (get(kNnUnused9Low) << 3));
  d.in_x_size = get(kNnInImageXSize);
  d.in_y_size = get(kNnInImageYSize);
  d.in_x_stride = get(kNnInImageXStride);
  d.in_y_stride = get(kNnInImageYStride);
  uint32_t x = get(kNnInImageXOffset), y = get(kNnInImageYOffset);
  if (offset_bits >= 4) x |= get(kNnInImageXOffsetBit3) << 3, y |= get(kNnInImageYOffsetBit3) << 3;
  if (offset_bits >= 5) x |= get(kNnUnused72) << 4, y |= get(kNnUnused73Low) << 4;
  d.offset_bits = offset_bits;
  d.in_x_offset = sign_extend(x, offset_bits);
  d.in_y_offset = sign_extend(y, offset_bits);
  d.in_address = get(kNnInImageAddress);
  d.border_mode = get(kNnInImageBorderMode);
  d.border_const = get(kNnInImageBorderConst);
  d.relu = get(kNnRelu) != 0;
  d.post_multiplier = get(kNnPostMultiplier) | (get(kNnPostMultiplier1To6) << 1) | (get(kNnPostMultiplier7To14) << 7) |
                      (get(kNnPostMultiplier15To22) << 15);
  d.post_shift = get(kNnPostShift) | (get(kNnPostShiftBit56) << 5);
  d.per_channel_post_mul = get(kNnPerChannelPostMul) != 0;
  d.rounding_mode = get(kNnRoundingMode);
  d.coef_zero_point = static_cast<uint8_t>(get(kNnCoefZeroPoint));
  d.out_zero_point = static_cast<uint8_t>(get(kNnOutZeroPoint));
  d.no_flush = get(kNnNoFlush) != 0;
  d.out_x_size = get(kNnOutImageXSize);
  d.out_y_size = get(kNnOutImageYSize);
  d.out_z_size = get(kNnOutImageZSize);
  d.out_x_stride = get(kNnOutImageXStride);
  d.out_y_stride = get(kNnOutImageYStride);
  d.tile_x = get(kNnOutImageTileXSize);
  d.tile_y = get(kNnOutImageTileYSize);
  d.out_address = get(kNnOutImageAddress);
  d.kernel_y_size = get(kNnKernelYSize);
  d.kernel_address = get(kNnKernelAddress) << 6;
  d.depthwise = get(kNnDepthwise) != 0;
  d.kernel_from_sram = get(kNnKernelDirectStreamFromVipSram) != 0;
  d.image_caching = static_cast<CacheMode>(get(kNnImageCachingMode));
  d.kernel_caching = static_cast<CacheMode>(get(kNnKernelCachingMode));
  d.partial_cache_data_unit = get(kNnPartialCacheDataUnit);
  d.kernel_pattern_msb = get(kNnKernelPatternMsb);
  d.kernel_pattern_low = get(kNnKernelPatternLow);
  d.kernel_pattern_high = get(kNnKernelPatternHigh);
  d.kernel_cache_start = get(kNnKernelCacheStartAddress);
  d.kernel_cache_end = get(kNnKernelCacheEndAddress);
  d.image_cache_start = get(kNnImageCacheStartAddress);
  d.image_cache_end = get(kNnImageCacheEndAddress);
  d.out_circular_size = get(kNnOutImageCircularBufSize);
  d.out_circular_end = get(kNnOutImageCircularBufEndAddrPlus1);
  d.in_circular_size = get(kNnInImageCircularBufSize);
  d.in_circular_end = get(kNnInImageCircularBufEndAddrPlus1);
  d.brick_mode = get(kNnBrickMode) != 0;
  d.brick_distance = get(kNnBrickDistance);
  d.vendor_word18_bit28 = get(kNnUnused71) != 0;
  d.mesa_words_28_30 = words[28] == kMesaWord28 && words[29] == kMesaWord29 && words[30] == kMesaWord30;
  *out = d;
  return true;
}

bool unpack_tp_descriptor(ArrayView<const uint32_t> words, VivVipTpDescriptor* out) {
  if (words.size() < kTpDescriptorWords || !out) [[unlikely]] return false;
  auto get = [&words](VivVipField field) { return field.take(words[field.word]); };
  auto get_signed16 = [&get](VivVipField field) { return sign_extend(get(field), 16); };
  VivVipTpDescriptor d;
  d.in_x_size = get(kTpInImageXSize);
  d.in_y_size = get(kTpInImageYSize);
  d.in_z_size = get(kTpInImageZSize);
  d.in_stride = get(kTpInImageStride);
  d.in_slice = get(kTpInImageSlice);
  d.in_window_x_start = get_signed16(kTpInWindowXStart);
  d.in_window_y_start = get_signed16(kTpInWindowYStart);
  d.in_window_x_end = get_signed16(kTpInWindowXEnd);
  d.in_window_y_end = get_signed16(kTpInWindowYEnd);
  d.in_tile_sequence = get(kTpInTileSequence);
  d.in_tile_global_mem = get(kTpInTileGlobalMem) != 0;
  d.in_image_global_mem = get(kTpInImageGlobalMem) != 0;
  d.alu_i2f = get(kTpAluI2fEnable) != 0;
  d.alu_square = get(kTpAluSquareEnable) != 0;
  d.alu_horz_processing = get(kTpAluHorzProcessing);
  d.alu_horz_proc_count = get(kTpAluHorzProcCount);
  d.alu_horz_proc_stride = get(kTpAluHorzProcStride) != 0;
  d.alu_vert_processing = get(kTpAluVertProcessing);
  d.alu_vert_proc_count = get(kTpAluVertProcCount);
  d.alu_vert_proc_stride = get(kTpAluVertProcStride) != 0;
  d.alu_nms = get(kTpAluNmsEnable) != 0;
  d.alu_pwl = get(kTpAluPwlEnable) != 0;
  d.alu_mult = get(kTpAluMultEnable) != 0;
  d.alu_f2i = get(kTpAluF2iEnable) != 0;
  d.alu_load_pwl_lut = get(kTpAluLoadPwlLut) != 0;
  d.alu_load_pwl_lut_global_mem = get(kTpAluLoadPwlLutGlobalMem) != 0;
  d.in_tile_list_address = get(kTpInTileListAddress);
  d.in_tile_x_size = get(kTpInTileXSize);
  d.in_tile_y_size = get(kTpInTileYSize);
  d.in_tile_x_inc = get(kTpInTileXInc);
  d.in_tile_y_inc = get(kTpInTileYInc);
  d.in_address = get(kTpInImageBaseAddress);
  d.alu_load_pwl_lut_address = get(kTpAluLoadPwlLutAddress);
  d.out_tile_skip_at_border = get(kTpOutTileSkipAtBorder) != 0;
  d.out_image_global_mem = get(kTpOutImageGlobalMem) != 0;
  d.out_loop_1_reset = get(kTpOutLoop1Reset) != 0;
  d.out_loop_2_reset = get(kTpOutLoop2Reset) != 0;
  d.out_loop_3_reset = get(kTpOutLoop3Reset) != 0;
  d.out_brick_mode = get(kTpOutBrickMode) != 0;
  d.alu_z_filter = get(kTpAluZFilterMode) != 0;
  d.in_window_z_start_overfetch = get(kTpInWindowZStartOverfetch);
  d.in_window_z_end_overfetch = get(kTpInWindowZEndOverfetch);
  d.alu_square_preshift = get(kTpAluSquarePreshift);
  d.in_type = static_cast<DataType>(get(kTpInImageDataType));
  d.out_type = static_cast<DataType>(get(kTpOutImageDataType));
  d.alu_pwl_sign_support = get(kTpAluPwlSignSupport) != 0;
  d.alu_relu = get(kTpAluReluEnable) != 0;
  d.no_flush = get(kTpNoFlush) != 0;
  d.last = get(kTpLast) != 0;
  d.out_address = get(kTpOutImageBaseAddress);
  static constexpr VivVipField kIncs[7] = {kTpOutLoop0Inc, kTpOutLoop1Inc, kTpOutLoop2Inc, kTpOutLoop3Inc,
                                           kTpOutLoop4Inc, kTpOutLoop5Inc, kTpOutLoop6Inc};
  static constexpr VivVipField kCounts[6] = {kTpOutLoop0Count, kTpOutLoop1Count, kTpOutLoop2Count,
                                             kTpOutLoop3Count, kTpOutLoop4Count, kTpOutLoop5Count};
  for (uint32_t i = 0; i < 7; ++i) d.out_loop_inc[i] = get(kIncs[i]);
  for (uint32_t i = 0; i < 6; ++i) d.out_loop_count[i] = get(kCounts[i]);
  d.alu_filter_pwl_swap = get(kTpAluFilterPwlSwap) != 0;
  d.flat_rounding_mode = get(kTpFlatRoundingMode);
  d.integer_rounding_mode = get(kTpIntegerRoundingMode);
  d.alu_input_preshift = get(kTpAluInputPreshift);
  d.alu_output_postshift = get(kTpAluOutputPostshift) | (get(kTpAluOutputPostshift56) << 5);
  d.alu_reorder_bits_used = get(kTpAluReorderBitsUsed);
  d.alu_reorder_loop_2_mode = get(kTpAluReorderLoop2Mode) != 0;
  d.border_mode = get(kTpInImageBorderMode);
  d.in_circular_size = get(kTpInImageCircularBufSize);
  d.in_circular_end = get(kTpInImageCircularBufEndAddressPlus1);
  d.out_circular_size = get(kTpOutImageCircularBufSize);
  d.out_circular_end = get(kTpOutImageCircularBufEndAddressPlus1);
  d.border_const = get(kTpInImageBorderConst);
  d.coef_zp = static_cast<uint8_t>(get(kTpCoefZp));
  d.in_zp = static_cast<uint8_t>(get(kTpInZp));
  d.out_zp = static_cast<uint8_t>(get(kTpOutZp));
  d.alu_output_post_multiplier = get(kTpAluOutputPostMultiplier);
  *out = d;
  return true;
}

}  // namespace hardware::viv_vip
