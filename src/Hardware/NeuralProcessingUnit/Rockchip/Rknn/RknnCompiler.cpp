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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnCompiler.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace hardware::rknn {

namespace {
constexpr uint32_t kMostTasks = 4096;

constexpr uint32_t align_up(uint32_t value, uint32_t to) { return (value + to - 1) / to * to; }
constexpr uint32_t ceil_div(uint64_t value, uint64_t by) { return static_cast<uint32_t>((value + by - 1) / by); }
constexpr uint32_t max_of(uint32_t a, uint32_t b) { return a > b ? a : b; }
// Whether `value` fits a register field of `bits` bits.
constexpr bool fits(uint64_t value, uint32_t bits) { return (value >> bits) == 0; }

CompileError from_quant(QuantError error) {
  static constexpr CompileError kMap[] = {CompileError::None, CompileError::BadScale, CompileError::ScaleOutOfRange};
  return kMap[static_cast<uint8_t>(error) < 3 ? static_cast<uint8_t>(error) : 1];
}

bool same_shape(const TensorInfo& a, const TensorInfo& b) { return a.height == b.height && a.width == b.width && a.channels == b.channels; }

// Entries of the convolution buffer one input row takes (11.5 step 1).
uint32_t entries_per_row(uint32_t width, uint32_t channels) {
  const uint32_t atoms = ceil_div(channels, 16), last = atoms % 8;
  return (atoms / 8) * width + (last == 3 ? width : ceil_div(uint64_t{last} * width, 8));
}
}  // namespace

const char* compile_error_name(CompileError error) {
  static constexpr const char* kNames[] = {"none",          "zero dimension", "unequal strides", "stride too large", "kernel too large",  "pad too large", "dimension too large",
                                           "too many channels", "shape mismatch", "bad weights",     "bad bias",         "bad scale",         "scale out of range", "addend shape",
                                           "buffer too small",  "too many tasks", "pool shape",      "address range",    "bad task",          "out of memory"};
  return kNames[static_cast<uint8_t>(error) < 20 ? static_cast<uint8_t>(error) : 0];
}

CompileError plan_convolution(const ConvolutionSpec& spec, ConvolutionPlan* plan) {
  plan->tasks.clear();
  const TensorInfo& in = spec.input;
  const TensorInfo& out = spec.output;
  const uint32_t kh = spec.kernel_height, kw = spec.kernel_width;
  // --- what the hardware path takes at all
  if (in.height == 0 || in.width == 0 || in.channels == 0 || out.height == 0 || out.width == 0 || out.channels == 0 || kh == 0 || kw == 0 || spec.stride_x == 0 ||
      spec.stride_y == 0) [[unlikely]] {
    return CompileError::ZeroDimension;
  }
  if (spec.stride_x != spec.stride_y) [[unlikely]] return CompileError::UnequalStrides;
  if (spec.stride_x > 7) [[unlikely]] return CompileError::StrideTooLarge;                    // CONV_X_STRIDE: 3 bits
  if (kh > 31 || kw > 31) [[unlikely]] return CompileError::KernelTooLarge;                    // WEIGHT_WIDTH / WEIGHT_HEIGHT: 5 bits
  if (spec.pad_top > 15 || spec.pad_left > 15 || spec.pad_bottom > 15 || spec.pad_right > 15 || spec.pad_top >= kh || spec.pad_bottom >= kh || spec.pad_left >= kw ||
      spec.pad_right >= kw) [[unlikely]] {
    return CompileError::PadTooLarge;                                                          // PAD_LEFT / PAD_TOP: 4 bits
  }
  // DATAIN_WIDTH / DATAIN_HEIGHT / DATAOUT_WIDTH have 11 bits (the width may be doubled below, hence 1023), the DPU cube fields 13.
  if (in.height > 2047 || in.width > 1023 || out.width > 2047 || out.height > 2047) [[unlikely]] return CompileError::DimensionTooLarge;
  if (in.channels > 8192 || out.channels > 4096) [[unlikely]] return CompileError::ChannelsTooLarge;
  const uint32_t stride = spec.stride_x;
  if (in.height + spec.pad_top + spec.pad_bottom < kh || in.width + spec.pad_left + spec.pad_right < kw ||
      (in.height + spec.pad_top + spec.pad_bottom - kh) / stride + 1 != out.height || (in.width + spec.pad_left + spec.pad_right - kw) / stride + 1 != out.width) [[unlikely]] {
    return CompileError::ShapeMismatch;
  }
  if (spec.depthwise && (in.channels != out.channels || in.channels < 2)) [[unlikely]] return CompileError::ShapeMismatch;
  if (spec.has_addend && !same_shape(spec.addend, out)) [[unlikely]] return CompileError::AddendShape;
  const WeightShape shape{out.channels, kh, kw, in.channels, spec.depthwise};
  const uint64_t weight_source = uint64_t{kh} * kw * in.channels * (spec.depthwise ? 1 : out.channels);
  if (spec.weights.size() < weight_source) [[unlikely]] return CompileError::BadWeights;
  if (!spec.bias.empty() && spec.bias.size() < out.channels) [[unlikely]] return CompileError::BadBias;

  plan->spec = spec;
  const bool raw = in.channels == 1;
  const bool add = spec.has_addend || spec.feeds_addition;
  const bool widened = raw && (out.channels > 1 || add);
  plan->raw_input = raw;
  plan->raw_widened = widened;
  plan->addition = add;

  // --- 11.3.1
  uint32_t input_width = in.width;
  if (in.width == 8 && add) input_width *= 2;                 // (empirical)
  if (widened) input_width = max_of(input_width, 16);
  plan->input_width = input_width;
  plan->input_channels = align_up(max_of(in.channels, 16), 16);
  plan->input_channels_real = in.channels;
  uint32_t output_channels = align_up(max_of(out.channels, 32), 32);
  if (spec.depthwise) output_channels = align_up(out.channels <= 32 ? output_channels * 2 : output_channels, 64);
  plan->output_channels = output_channels;
  plan->weights_kernels = spec.depthwise ? 1 : align_up(out.channels, 2);
  // The line stride of the channel-blocked layout is counted in 4-byte units; the raw layout's in bytes.
  plan->input_line_stride = widened ? max_of(in.width, 16) : in.width * 4;
  // "input_line_stride * (height / 4 - 1), in floating point, truncated": width * (height - 4) exactly, which is negative below four rows; the field
  // then holds the two's complement the reference driver's conversion gives.
  const int64_t surface_stride = widened ? int64_t{plan->input_line_stride} * (in.height - 1) : int64_t{in.width} * (int64_t{in.height} - 4);
  plan->input_surface_stride = static_cast<uint32_t>(surface_stride) & reg::kCnaDmaCon2_SurfStride.mask();
  plan->output_surface_stride = out.width * out.height;
  if (raw) plan->input_data_entries = input_width * in.height;
  else if (input_width == 40 && in.channels == 40) plan->input_data_entries = 40;   // (empirical)
  else plan->input_data_entries = ceil_div(uint64_t{input_width} * 2 * ceil_div(in.channels, 16), 8);
  plan->surfaces_per_row = out.width * out.height * (spec.depthwise ? 4 : 2);
  const uint64_t weight_bytes_per_kernel = uint64_t{kh} * kw * plan->input_channels;
  if (!fits(plan->input_data_entries, 14) || !fits(uint64_t{out.width} * out.height, 22) || !fits(weight_bytes_per_kernel, 19) || !fits(plan->surfaces_per_row, 28) ||
      !fits(weight_bytes_per_kernel * plan->weights_kernels, 32) || !fits(plan->input_line_stride, 28) || !fits(plan->input_channels, 16) || !fits(output_channels - 1, 13)) [[unlikely]] {
    return CompileError::DimensionTooLarge;
  }

  // --- 11.3.2: the input converter
  if (raw) {
    const uint32_t truncate = add ? 15 : 14, scale = add ? 32388 : 16384;
    plan->cvt_con0 = reg::kCnaCvtCon0_CvtTruncate0.place(truncate) | reg::kCnaCvtCon0_CvtTruncate1.place(truncate) | reg::kCnaCvtCon0_CvtTruncate2.place(truncate) |
                     reg::kCnaCvtCon0_CvtTruncate3.place(truncate);
    plan->cvt_con1 = reg::kCnaCvtCon1_CvtScale0.place(scale) | reg::kCnaCvtCon1_CvtOffset0.place(65408);   // offset -128
    plan->cvt_con5 = 0xFFFF;
  } else {
    plan->cvt_con0 = reg::kCnaCvtCon0_DataSign.place(1) | reg::kCnaCvtCon0_CvtType.place(1) | reg::kCnaCvtCon0_CvtBypass.place(1);
    plan->cvt_con1 = reg::kCnaCvtCon1_CvtScale0.place(1);
    plan->cvt_con5 = 0;
  }
  // --- 11.3.3: the padding value (the last rule that matches wins)
  uint32_t pad_value = kw >= 3 && in.zero_point == 0 ? 0xFFFF8080u : static_cast<uint32_t>(int32_t{in.zero_point} - 0x80);
  if (add) pad_value = 0xFFFFFF80u;
  if (spec.depthwise && in.zero_point == 0x8B) pad_value = 0x0B0B;
  plan->pad_value = pad_value;

  // --- 11.4: truncation and requantization
  uint32_t truncate_bits = truncate_bits_for_weight_scale(spec.weights_quantization.scale_bits);
  int64_t smallest = INT64_MAX, largest = INT64_MIN;
  for (uint32_t channel = 0; channel < out.channels; ++channel) {
    const int64_t value = (spec.bias.empty() ? 0 : int64_t{spec.bias[channel]}) - bias_correction(spec.weights, shape, spec.weights_quantization.zero_point, in.zero_point, channel);
    smallest = value < smallest ? value : smallest;
    largest = value > largest ? value : largest;
  }
  truncate_bits = raise_truncate_bits(truncate_bits, smallest, largest, kw, kh);
  plan->truncate_bits = truncate_bits;
  const int64_t divisor = int64_t{1} << truncate_bits;
  if (largest / divisor > INT32_MAX || smallest / divisor < INT32_MIN) [[unlikely]] return CompileError::BadBias;
  CompileError error = from_quant(convolution_output_scale(in.scale_bits, spec.weights_quantization.scale_bits, out.quantization(), truncate_bits, &plan->output_scale));
  if (error != CompileError::None) [[unlikely]] return error;
  plan->addend_scale = AddendScale();
  if (spec.has_addend) {
    error = from_quant(fused_addend_scale(in.scale_bits, spec.weights_quantization.scale_bits, spec.addend.quantization(), &plan->addend_scale));
    if (error != CompileError::None) [[unlikely]] return error;
  }

  // --- buffers
  plan->input_buffer_bytes = raw ? raw_input_bytes(in.height, in.width, widened) : feature_buffer_bytes(in.height, in.width, in.channels);
  // The DPU is programmed with the padded channel count: room for every surface it may write, and at least what the reference driver allocates.
  const uint64_t written_surfaces = uint64_t{out.width} * out.height * output_channels;
  const uint64_t doubled = feature_buffer_bytes(out.height, out.width, out.channels);
  plan->output_buffer_bytes = written_surfaces > doubled ? written_surfaces : doubled;
  plan->weight_buffer_bytes = weight_buffer_bytes(shape);
  const uint64_t bias_bytes = uint64_t{output_channels} * 4;
  plan->bias_buffer_bytes = bias_bytes > 4096 ? bias_bytes : 4096;
  if (plan->input_buffer_bytes == 0 || doubled == 0 || plan->weight_buffer_bytes == 0 || !fits(plan->output_buffer_bytes, 32) || !fits(plan->input_buffer_bytes, 32)) [[unlikely]] {
    return CompileError::DimensionTooLarge;
  }

  // --- 11.5: the split
  const uint32_t entries = entries_per_row(in.width, in.channels);
  const uint32_t input_banks_needed = ceil_div(uint64_t{entries} * in.height, kCbufEntriesPerBank);
  const uint64_t weight_bytes = uint64_t{kw} * kh * in.channels * (spec.depthwise ? 1 : out.channels);
  const uint32_t weight_banks_needed = ceil_div(ceil_div(weight_bytes, kCbufEntryBytes), kCbufEntriesPerBank) + 1;   // (the extra bank is empirical)
  const bool reuse = weight_banks_needed + 1 < kCbufBanks;
  const uint32_t available_input_banks = reuse ? kCbufBanks - weight_banks_needed : 7;
  const uint32_t weight_banks = reuse ? weight_banks_needed : 5;
  plan->reuse_weights = reuse;
  const uint32_t line_bytes_in = in.width * 16, line_bytes_out = out.width * 16;

  if (input_banks_needed <= available_input_banks) {
    ConvolutionTask task;
    task.top_row = 0;
    task.bottom_row = in.height - 1;
    task.input_height = in.height;
    task.output_width = out.width;
    task.output_height = out.height;
    task.pad_top = spec.pad_top;
    task.pad_bottom = spec.pad_bottom;
    task.pad_left = spec.pad_left;
    task.pad_right = spec.pad_right;
    task.input_banks = input_banks_needed;
    task.weight_banks = kCbufBanks - input_banks_needed;
    if (!plan->tasks.push_back(task)) [[unlikely]] return CompileError::OutOfMemory;
    return CompileError::None;
  }

  const uint32_t slices = kCbufEntriesPerBank * available_input_banks / entries;   // input rows per task
  // A task must hold a whole kernel's rows and one stride more, or the walk below cannot advance.
  if (slices < kh || slices < stride) [[unlikely]] return CompileError::BufferTooSmall;
  ConvolutionTask task;
  task.top_row = 0;
  task.bottom_row = slices - 1;
  task.pad_top = spec.pad_top;
  if (!plan->tasks.push_back(task)) [[unlikely]] return CompileError::OutOfMemory;
  // `row` is the bottom row of a kernel position; positions are a stride apart, the first one ends at kh - pad_top - 1.
  for (uint32_t row = kh - spec.pad_top - 1; row < in.height;) {
    const ConvolutionTask previous = plan->tasks[plan->tasks.count() - 1];
    while (row <= previous.bottom_row) row += stride;
    row -= stride;                                   // the last position that lies in the previous task
    ConvolutionTask next;
    next.top_row = (row < previous.bottom_row ? row : previous.bottom_row) - (kh - 1) + stride;   // where the position after it begins
    next.bottom_row = next.top_row + slices - 1;
    const bool last = next.bottom_row >= in.height - 1;
    if (last) {
      next.bottom_row = in.height - 1;
      next.pad_bottom = spec.pad_bottom;
    }
    if (next.top_row <= previous.top_row || plan->tasks.count() >= kMostTasks) [[unlikely]] return CompileError::TooManyTasks;
    if (!plan->tasks.push_back(next)) [[unlikely]] return CompileError::OutOfMemory;
    if (last) break;
    row = next.top_row + kh - 1;
  }
  // (step 8) A last task that begins beyond the input has nothing to do.
  {
    const ConvolutionTask last = plan->tasks[plan->tasks.count() - 1];
    if (last.top_row >= in.height || last.bottom_row >= in.height + spec.pad_bottom) (void)plan->tasks.remove_at(plan->tasks.count() - 1);
  }
  uint32_t output_rows = 0, previous_bottom = 0;
  bool first = true;
  for (ConvolutionTask& t : plan->tasks.view()) {
    if (!first && previous_bottom >= t.top_row) t.retained_rows = previous_bottom - t.top_row + 1;
    t.bottom_row = t.bottom_row < in.height - 1 ? t.bottom_row : in.height - 1;
    previous_bottom = t.bottom_row;
    t.input_height = t.bottom_row - t.top_row + 1;
    t.pad_left = spec.pad_left;
    t.pad_right = spec.pad_right;
    t.output_width = out.width;
    if (t.input_height + t.pad_top + t.pad_bottom < kh) [[unlikely]] return CompileError::BufferTooSmall;
    t.output_height = (t.input_height + t.pad_top + t.pad_bottom - kh) / stride + 1;
    t.output_row = output_rows;
    t.input_offset = line_bytes_in * t.top_row;
    t.output_offset = line_bytes_out * output_rows;
    t.input_banks = available_input_banks;
    t.weight_banks = weight_banks;
    t.weight_reuse = reuse && !first;
    output_rows += t.output_height;
    first = false;
  }
  // The tasks together must write every output row once: anything else would be a wrong result, not a slow one.
  if (output_rows != out.height) [[unlikely]] return CompileError::ShapeMismatch;
  return CompileError::None;
}

CompileError emit_convolution_task(const ConvolutionPlan& plan, uint32_t task_index, const ConvolutionAddresses& addresses, List<uint64_t>& list) {
  if (task_index >= plan.tasks.count()) [[unlikely]] return CompileError::BadTask;
  const ConvolutionTask& t = plan.tasks[task_index];
  const ConvolutionSpec& spec = plan.spec;
  const TensorInfo& in = spec.input;
  const TensorInfo& out = spec.output;
  const bool dw = spec.depthwise, addend = spec.has_addend;
  const uint32_t plane = out.width * out.height;
  // Every address the task makes must stay inside 32 bits.
  const uint64_t addend_surface = uint64_t{t.output_offset} + uint64_t{plane} * 16;
  if (uint64_t{addresses.input} + t.input_offset > UINT32_MAX || uint64_t{addresses.output} + t.output_offset > UINT32_MAX ||
      (addend && uint64_t{addresses.addend} + addend_surface > UINT32_MAX)) [[unlikely]] {
    return CompileError::AddressRange;
  }
  using namespace reg;
  RegcmdWriter w(list);
  const uint32_t cbuf_con0 = kCnaCbufCon0_DataBank.place(t.input_banks) | kCnaCbufCon0_WeightBank.place(t.weight_banks) | kCnaCbufCon0_WeightReuse.place(t.weight_reuse);
  const uint32_t conv_con1 = (plan.raw_input ? kCnaConvCon1_NonalignDma.place(1) | kCnaConvCon1_GroupLineOff.place(1) | kCnaConvCon1_ArgbIn.place(8) : 0u) | (dw ? kCnaConvCon1_ConvMode.place(3) : 0u);
  w.emit(kTargetCna, kCnaCbufCon0, cbuf_con0);                                                                                        // 1
  w.emit(kTargetCna, kCnaDcompRegnum, 0);
  w.emit(kTargetCna, kCnaDcompCtrl, 0);
  w.emit(kTargetCna, kCnaConvCon1, conv_con1);
  w.emit(kTargetDpu, kDpuSPointer, kPointerPingPong);                                                                                 // 5
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSPointer, kPointerPingPong);
  w.emit(kTargetCna, kCnaConvCon1, conv_con1);                                                                                        // (written twice, as the vendor stream does)
  w.emit(kTargetCna, kCnaConvCon2, kCnaConvCon2_FeatureGrains.place(50 + spec.stride_y + 1));                                         // (empirical)
  w.emit(kTargetCna, kCnaConvCon3, kCnaConvCon3_ConvXStride.place(spec.stride_x) | kCnaConvCon3_ConvYStride.place(spec.stride_y));
  w.emit(kTargetCna, kCnaDataSize0, kCnaDataSize0_DatainWidth.place(plan.input_width) | kCnaDataSize0_DatainHeight.place(t.input_height));   // 10
  w.emit(kTargetCna, kCnaDataSize1, kCnaDataSize1_DatainChannelReal.place(plan.input_channels_real - 1) | kCnaDataSize1_DatainChannel.place(plan.input_channels));
  w.emit(kTargetCna, kCnaDataSize2, kCnaDataSize2_DataoutWidth.place(t.output_width));
  w.emit(kTargetCna, kCnaDataSize3, kCnaDataSize3_DataoutAtomics.place(t.output_width * t.output_height));
  w.emit(kTargetCna, kCnaWeightSize0, spec.kernel_width * spec.kernel_height * plan.input_channels * plan.weights_kernels);
  w.emit(kTargetCna, kCnaWeightSize1, kCnaWeightSize1_WeightBytesPerKernel.place(spec.kernel_width * spec.kernel_height * plan.input_channels));   // 15
  w.emit(kTargetCna, kCnaWeightSize2,
         kCnaWeightSize2_WeightWidth.place(spec.kernel_width) | kCnaWeightSize2_WeightHeight.place(spec.kernel_height) | kCnaWeightSize2_WeightKernels.place(plan.weights_kernels));
  w.emit(kTargetCna, kCnaCbufCon0, cbuf_con0);
  w.emit(kTargetCna, kCnaCbufCon1, kCnaCbufCon1_DataEntries.place(plan.input_data_entries));
  w.emit(kTargetCna, kCnaCvtCon0, plan.cvt_con0);
  w.emit(kTargetCna, kCnaCvtCon1, plan.cvt_con1);                                                                                     // 20
  w.emit(kTargetCna, kCnaCvtCon2, plan.cvt_con1);
  w.emit(kTargetCna, kCnaCvtCon3, plan.cvt_con1);
  w.emit(kTargetCna, kCnaCvtCon4, plan.cvt_con1);
  w.emit(kTargetCna, kCnaFcCon0, 0);
  w.emit(kTargetCna, kCnaFcCon1, 0);                                                                                                  // 25
  w.emit(kTargetCna, kCnaPadCon0, kCnaPadCon0_PadLeft.place(t.pad_left) | kCnaPadCon0_PadTop.place(t.pad_top));
  w.emit(kTargetCna, kCnaFeatureDataAddr, addresses.input + t.input_offset);
  w.emit(kTargetCna, kCnaFcCon2, 0);
  w.emit(kTargetCna, kCnaDmaCon0, kCnaDmaCon0_WeightBurstLen.place(15) | kCnaDmaCon0_DataBurstLen.place(15));
  w.emit(kTargetCna, kCnaDmaCon1, kCnaDmaCon1_LineStride.place(plan.input_line_stride));                                              // 30
  w.emit(kTargetCna, kCnaDmaCon2, kCnaDmaCon2_SurfStride.place(plan.input_surface_stride));
  w.emit(kTargetCna, kCnaFcDataSize0, kCnaFcDataSize0_DmaWidth.place(in.width) | kCnaFcDataSize0_DmaHeight.place(t.input_height));
  w.emit(kTargetCna, kCnaFcDataSize1, kCnaFcDataSize1_DmaChannel.place(plan.input_channels));
  w.emit(kTargetCna, kCnaDcompCtrl, 0);
  w.emit(kTargetCna, kCnaDcompRegnum, 0);                                                                                             // 35
  w.emit(kTargetCna, kCnaDcompAddr0, addresses.weights);
  for (uint16_t i = 0; i < 16; ++i) w.emit(kTargetCna, static_cast<uint16_t>(kCnaDcompAmount0 + 4 * i), 0);                           // 37-52
  w.emit(kTargetCna, kCnaCvtCon5, plan.cvt_con5);
  w.emit(kTargetCna, kCnaPadCon1, plan.pad_value);
  w.emit(kTargetCore, kCoreMiscCfg, kCoreMiscCfg_QdEn.place(1) | kCoreMiscCfg_DwEn.place(dw));                                        // 55
  w.emit(kTargetCore, kCoreDataoutSize0, kCoreDataoutSize0_DataoutHeight.place(t.output_height - 1) | kCoreDataoutSize0_DataoutWidth.place(t.output_width - 1));
  w.emit(kTargetCore, kCoreDataoutSize1, kCoreDataoutSize1_DataoutChannel.place(plan.output_channels - 1));
  w.emit(kTargetCore, kCoreClipTruncate, kCoreClipTruncate_ClipTruncate.place(plan.truncate_bits));
  w.emit(kTargetCore, kCoreUnnamed3030, 0);
  w.emit(kTargetDpu, kDpuFeatureModeCfg, kDpuFeatureModeCfg_BurstLen.place(15) | kDpuFeatureModeCfg_OutputMode.place(2) | (dw ? kDpuFeatureModeCfg_ConvMode.place(3) : 0u));   // 60
  w.emit(kTargetDpu, kDpuDataFormat, 0);
  w.emit(kTargetDpu, kDpuOffsetPend, 0);
  w.emit(kTargetDpu, kDpuDstBaseAddr, addresses.output + t.output_offset);
  w.emit(kTargetDpu, kDpuDstSurfStride, kDpuDstSurfStride_DstSurfStride.place(plan.output_surface_stride));
  w.emit(kTargetDpu, kDpuDataCubeWidth, kDpuDataCubeWidth_Width.place(t.output_width - 1));                                           // 65
  w.emit(kTargetDpu, kDpuDataCubeHeight, kDpuDataCubeHeight_Height.place(t.output_height - 1));
  w.emit(kTargetDpu, kDpuDataCubeNotchAddr, 0);
  w.emit(kTargetDpu, kDpuDataCubeChannel, kDpuDataCubeChannel_OrigChannel.place(out.channels - 1) | kDpuDataCubeChannel_Channel.place(plan.output_channels - 1));
  w.emit(kTargetDpu, kDpuBsCfg, kDpuBsCfg_BsAluAlgo.place(2) | kDpuBsCfg_BsAluSrc.place(1) | kDpuBsCfg_BsReluBypass.place(1) | kDpuBsCfg_BsMulBypass.place(1));
  w.emit(kTargetDpu, kDpuBsAluCfg, 0);                                                                                                // 70
  w.emit(kTargetDpu, kDpuBsMulCfg, 0);
  w.emit(kTargetDpu, kDpuBsReluxCmpValue, 0);
  const uint32_t size_e = dw ? 3 : 1;
  w.emit(kTargetDpu, kDpuBsOwCfg, kDpuBsOwCfg_SizeE0.place(size_e) | kDpuBsOwCfg_SizeE1.place(size_e) | kDpuBsOwCfg_SizeE2.place(size_e));
  w.emit(kTargetDpu, kDpuBsOwOp, kDpuBsOwOp_OwOp.place(static_cast<uint32_t>(0x80 - int32_t{spec.weights_quantization.zero_point})));
  w.emit(kTargetDpu, kDpuWdmaSize0, kDpuWdmaSize0_ChannelWdma.place(plan.output_channels - 1));                                       // 75
  w.emit(kTargetDpu, kDpuWdmaSize1, kDpuWdmaSize1_HeightWdma.place(t.output_height - 1) | kDpuWdmaSize1_WidthWdma.place(t.output_width - 1));
  w.emit(kTargetDpu, kDpuBnCfg, kDpuBnCfg_BnReluBypass.place(1) | kDpuBnCfg_BnMulBypass.place(1) | kDpuBnCfg_BnAluBypass.place(1) | kDpuBnCfg_BnBypass.place(1));
  w.emit(kTargetDpu, kDpuBnAluCfg, 0);
  w.emit(kTargetDpu, kDpuBnMulCfg, 0);
  w.emit(kTargetDpu, kDpuBnReluxCmpValue, 0);                                                                                         // 80
  const uint32_t ew_fused = kDpuEwCfg_EwCvtType.place(1) | kDpuEwCfg_EwDataMode.place(1) | kDpuEwCfg_EdataSize.place(1) | kDpuEwCfg_EwAluAlgo.place(2) | kDpuEwCfg_EwReluBypass.place(1) |
                            kDpuEwCfg_EwLutBypass.place(1) | kDpuEwCfg_EwOpSrc.place(1);
  const uint32_t ew_off = kDpuEwCfg_EwReluBypass.place(1) | kDpuEwCfg_EwOpCvtBypass.place(1) | kDpuEwCfg_EwLutBypass.place(1) | kDpuEwCfg_EwOpBypass.place(1) | kDpuEwCfg_EwBypass.place(1);
  w.emit(kTargetDpu, kDpuEwCfg, addend ? ew_fused : ew_off);
  w.emit(kTargetDpu, kDpuEwCvtOffsetValue, addend ? plan.addend_scale.offset : 0);
  w.emit(kTargetDpu, kDpuEwCvtScaleValue,
         addend ? kDpuEwCvtScaleValue_EwOpCvtShift.place(plan.addend_scale.shift) | kDpuEwCvtScaleValue_EwOpCvtScale.place(plan.addend_scale.scale) : kDpuEwCvtScaleValue_EwOpCvtScale.place(1));
  w.emit(kTargetDpu, kDpuEwReluxCmpValue, 0);
  w.emit(kTargetDpu, kDpuOutCvtOffset, plan.output_scale.offset);                                                                     // 85
  w.emit(kTargetDpu, kDpuOutCvtScale, kDpuOutCvtScale_OutCvtScale.place(plan.output_scale.scale));
  w.emit(kTargetDpu, kDpuOutCvtShift, kDpuOutCvtShift_OutCvtShift.place(plan.output_scale.shift));
  for (uint16_t i = 0; i < 8; ++i) w.emit(kTargetDpu, static_cast<uint16_t>(kDpuEwOpValue0 + 4 * i), 0);                              // 88-95
  w.emit(kTargetDpu, kDpuSurfaceAdd, kDpuSurfaceAdd_SurfAdd.place(plan.surfaces_per_row));
  w.emit(kTargetDpu, kDpuUnnamed40C4, 0);
  static constexpr uint16_t kLut[] = {kDpuLutAccessCfg, kDpuLutAccessData, kDpuLutCfg,     kDpuLutInfo,         kDpuLutLeStart,      kDpuLutLeEnd,
                                      kDpuLutLoStart,   kDpuLutLoEnd,      kDpuLutLeSlopeScale, kDpuLutLeSlopeShift, kDpuLutLoSlopeScale, kDpuLutLoSlopeShift};
  for (const uint16_t offset : kLut) w.emit(kTargetDpu, offset, 0);                                                                   // 98-109
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaDataCubeWidth, kDpuRdmaRdmaDataCubeWidth_Width.place(t.output_width - 1));                       // 110
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaDataCubeHeight, kDpuRdmaRdmaDataCubeHeight_Height.place(t.output_height - 1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaDataCubeChannel, kDpuRdmaRdmaDataCubeChannel_Channel.place(plan.output_channels - 1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSrcBaseAddr, addend ? addresses.addend + t.output_offset : 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaBrdmaCfg, kDpuRdmaRdmaBrdmaCfg_BrdmaDataUse.place(1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaBsBaseAddr, addresses.bias);                                                                     // 115
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaNrdmaCfg, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaBnBaseAddr, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaErdmaCfg,
         addend ? kDpuRdmaRdmaErdmaCfg_ErdmaDataMode.place(1) | kDpuRdmaRdmaErdmaCfg_ErdmaDataSize.place(1) : kDpuRdmaRdmaErdmaCfg_ErdmaDisable.place(1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaEwBaseAddr, addend ? addresses.addend + static_cast<uint32_t>(addend_surface) : 0);
  const uint32_t ew_stride = max_of(plane, 12);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaEwSurfStride, addend ? kDpuRdmaRdmaEwSurfStride_EwSurfStride.place(ew_stride) : 0);              // 120
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaFeatureModeCfg,
         kDpuRdmaRdmaFeatureModeCfg_BurstLen.place(15) | (addend ? kDpuRdmaRdmaFeatureModeCfg_CombUse.place(5) : kDpuRdmaRdmaFeatureModeCfg_MrdmaDisable.place(1)) |
             (dw ? kDpuRdmaRdmaFeatureModeCfg_ConvMode.place(3) : 0u));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSrcDmaCfg, 0);
  // (15 for an input three wide is empirical)
  const uint32_t notch = in.width == 3 ? 15 : ew_stride + t.output_width * (out.height - t.output_height);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSurfNotch, addend ? kDpuRdmaRdmaSurfNotch_SurfNotchAddr.place(notch) : 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaPadCfg, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaWeight, 0x01010101);                                                                             // 125
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaEwSurfNotch, addend ? kDpuRdmaRdmaEwSurfNotch_EwSurfNotch.place(notch) : 0);
  w.tail(kEnableConvolution);
  if (!w.ok()) [[unlikely]] return CompileError::OutOfMemory;
  return CompileError::None;
}

CompileError fill_convolution_weights(const ConvolutionPlan& plan, ByteView out, uint64_t* written) {
  *written = 0;
  if (plan.tasks.empty() || out.size() < plan.weight_buffer_bytes) [[unlikely]] return CompileError::BadWeights;
  if (!pack_weights(plan.spec.weights, plan.weight_shape(), plan.spec.weights_quantization.zero_point, out, written)) [[unlikely]] return CompileError::BadWeights;
  out.subview(*written).fill(0);
  return CompileError::None;
}

CompileError fill_convolution_bias(const ConvolutionPlan& plan, ByteView out) {
  if (plan.tasks.empty() || out.size() < plan.bias_buffer_bytes) [[unlikely]] return CompileError::BadBias;
  if (!pack_bias_table(plan.spec.bias, plan.spec.weights, plan.weight_shape(), plan.spec.weights_quantization.zero_point, plan.spec.input.zero_point, plan.truncate_bits, out)) [[unlikely]] {
    return CompileError::BadBias;
  }
  return CompileError::None;
}

bool pack_convolution_input(const ConvolutionPlan& plan, ConstByteView nhwc, ByteView out) {
  const TensorInfo& in = plan.spec.input;
  if (plan.tasks.empty()) [[unlikely]] return false;
  if (plan.raw_input) return pack_raw_input(nhwc, in.height, in.width, in.zero_point, plan.raw_widened, out);
  return pack_feature(nhwc, in.height, in.width, in.channels, in.zero_point, out);
}

CompileError average_pool_spec(const TensorInfo& input, const TensorInfo& output, uint32_t filter_height, uint32_t filter_width, uint32_t stride_y, uint32_t stride_x,
                               ByteBuffer& weights, ConvolutionSpec* spec) {
  if (filter_height != filter_width || (filter_width & 1) == 0 || filter_width > 31 || stride_x != stride_y || stride_x == 0 || input.channels != output.channels ||
      input.channels < 2) [[unlikely]] {
    return CompileError::PoolShape;
  }
  const uint64_t bytes = uint64_t{filter_height} * filter_width * input.channels;
  weights.clear();
  if (!weights.append_unwritten(bytes)) [[unlikely]] return CompileError::OutOfMemory;
  if (!fill_average_pool_weights(filter_height, filter_width, input.channels, weights.writable_view())) [[unlikely]] return CompileError::PoolShape;
  *spec = ConvolutionSpec();
  spec->input = input;
  spec->output = output;
  spec->depthwise = true;
  spec->kernel_height = filter_height;
  spec->kernel_width = filter_width;
  spec->stride_y = stride_y;
  spec->stride_x = stride_x;
  spec->weights = weights.view();
  spec->weights_quantization = NpuQuantization{quantized::average_pool_weight_scale_bits(filter_width, filter_height), quantized::kAveragePoolWeightZeroPoint};
  return CompileError::None;
}

CompileError plan_addition(const AdditionSpec& spec, AdditionPlan* plan) {
  const TensorInfo& out = spec.output;
  if (out.height == 0 || out.width == 0 || out.channels == 0) [[unlikely]] return CompileError::ZeroDimension;
  if (!same_shape(spec.first, out) || !same_shape(spec.second, out)) [[unlikely]] return CompileError::AddendShape;
  if (out.width > 8192 || out.height > 8192) [[unlikely]] return CompileError::DimensionTooLarge;   // the DPU cube fields have 13 bits
  if (out.channels > 8192) [[unlikely]] return CompileError::ChannelsTooLarge;
  const uint64_t plane = uint64_t{out.width} * out.height;
  const uint64_t bytes = feature_buffer_bytes(out.height, out.width, out.channels);
  if (!fits(plane, 28) || bytes == 0 || !fits(bytes, 32)) [[unlikely]] return CompileError::DimensionTooLarge;
  const CompileError error = from_quant(addition_scales(spec.first.quantization(), spec.second.quantization(), out.quantization(), &plan->scales));
  if (error != CompileError::None) [[unlikely]] return error;
  plan->spec = spec;
  plan->channels = align_up(out.channels, 16);
  plan->output_surface_stride = static_cast<uint32_t>(plane);
  plan->buffer_bytes = bytes;
  return CompileError::None;
}

CompileError emit_addition_task(const AdditionPlan& plan, const AdditionAddresses& addresses, List<uint64_t>& list) {
  if (plan.channels == 0) [[unlikely]] return CompileError::BadTask;
  const TensorInfo& out = plan.spec.output;
  const AdditionScales& s = plan.scales;
  using namespace reg;
  RegcmdWriter w(list);
  w.emit(kTargetDpu, kDpuSPointer, kPointerPingPong);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSPointer, kPointerPingPong);
  // FLYING_MODE: the input comes from memory through DPU_RDMA, not from the CORE.
  w.emit(kTargetDpu, kDpuFeatureModeCfg, kDpuFeatureModeCfg_BurstLen.place(15) | kDpuFeatureModeCfg_OutputMode.place(2) | kDpuFeatureModeCfg_FlyingMode.place(1));
  w.emit(kTargetDpu, kDpuDataFormat, kDpuDataFormat_BsMulShiftValueNeg.place(s.bs_shift));
  w.emit(kTargetDpu, kDpuOffsetPend, 0);
  w.emit(kTargetDpu, kDpuDstBaseAddr, addresses.output);
  w.emit(kTargetDpu, kDpuDstSurfStride, kDpuDstSurfStride_DstSurfStride.place(plan.output_surface_stride));
  w.emit(kTargetDpu, kDpuDataCubeWidth, kDpuDataCubeWidth_Width.place(out.width - 1));
  w.emit(kTargetDpu, kDpuDataCubeHeight, kDpuDataCubeHeight_Height.place(out.height - 1));
  w.emit(kTargetDpu, kDpuDataCubeNotchAddr, 0);
  w.emit(kTargetDpu, kDpuDataCubeChannel, kDpuDataCubeChannel_OrigChannel.place(plan.channels - 1) | kDpuDataCubeChannel_Channel.place(plan.channels - 1));
  w.emit(kTargetDpu, kDpuBsCfg, kDpuBsCfg_BsAluAlgo.place(2) | kDpuBsCfg_BsReluBypass.place(1));
  w.emit(kTargetDpu, kDpuBsAluCfg, s.bs_offset);
  w.emit(kTargetDpu, kDpuBsMulCfg, kDpuBsMulCfg_BsMulOperand.place(s.bs_scale) | kDpuBsMulCfg_BsMulShiftValue.place(s.bs_shift));
  w.emit(kTargetDpu, kDpuBsReluxCmpValue, 0);
  w.emit(kTargetDpu, kDpuBsOwCfg, kDpuBsOwCfg_OdBypass.place(1));
  w.emit(kTargetDpu, kDpuBsOwOp, 0);
  w.emit(kTargetDpu, kDpuWdmaSize0, kDpuWdmaSize0_ChannelWdma.place(plan.channels - 1));
  w.emit(kTargetDpu, kDpuWdmaSize1, kDpuWdmaSize1_HeightWdma.place(out.height - 1) | kDpuWdmaSize1_WidthWdma.place(out.width - 1));
  w.emit(kTargetDpu, kDpuBnCfg, kDpuBnCfg_BnReluBypass.place(1) | kDpuBnCfg_BnMulBypass.place(1) | kDpuBnCfg_BnAluBypass.place(1) | kDpuBnCfg_BnBypass.place(1));
  w.emit(kTargetDpu, kDpuBnAluCfg, 0);
  w.emit(kTargetDpu, kDpuBnMulCfg, 0);
  w.emit(kTargetDpu, kDpuBnReluxCmpValue, 0);
  w.emit(kTargetDpu, kDpuEwCfg,
         kDpuEwCfg_EwCvtType.place(1) | kDpuEwCfg_EwDataMode.place(1) | kDpuEwCfg_EdataSize.place(1) | kDpuEwCfg_EwAluAlgo.place(2) | kDpuEwCfg_EwReluBypass.place(1) |
             kDpuEwCfg_EwLutBypass.place(1) | kDpuEwCfg_EwOpSrc.place(1));
  w.emit(kTargetDpu, kDpuEwCvtOffsetValue, s.ew_offset);
  w.emit(kTargetDpu, kDpuEwCvtScaleValue, kDpuEwCvtScaleValue_EwOpCvtShift.place(s.ew_shift) | kDpuEwCvtScaleValue_EwOpCvtScale.place(s.ew_scale));
  w.emit(kTargetDpu, kDpuEwReluxCmpValue, 0);
  w.emit(kTargetDpu, kDpuOutCvtOffset, s.out_offset);
  w.emit(kTargetDpu, kDpuOutCvtScale, kDpuOutCvtScale_OutCvtScale.place(s.out_scale));
  w.emit(kTargetDpu, kDpuOutCvtShift, kDpuOutCvtShift_OutCvtShift.place(s.out_shift));
  for (uint16_t i = 0; i < 8; ++i) w.emit(kTargetDpu, static_cast<uint16_t>(kDpuEwOpValue0 + 4 * i), 0);
  w.emit(kTargetDpu, kDpuSurfaceAdd, kDpuSurfaceAdd_SurfAdd.place(plan.output_surface_stride));
  w.emit(kTargetDpu, kDpuUnnamed40C4, 0);
  static constexpr uint16_t kLut[] = {kDpuLutAccessCfg, kDpuLutAccessData, kDpuLutCfg,     kDpuLutInfo,         kDpuLutLeStart,      kDpuLutLeEnd,
                                      kDpuLutLoStart,   kDpuLutLoEnd,      kDpuLutLeSlopeScale, kDpuLutLeSlopeShift, kDpuLutLoSlopeScale, kDpuLutLoSlopeShift};
  for (const uint16_t offset : kLut) w.emit(kTargetDpu, offset, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaDataCubeWidth, kDpuRdmaRdmaDataCubeWidth_Width.place(out.width - 1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaDataCubeHeight, kDpuRdmaRdmaDataCubeHeight_Height.place(out.height - 1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaDataCubeChannel, kDpuRdmaRdmaDataCubeChannel_Channel.place(plan.channels - 1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSrcBaseAddr, addresses.first);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaBrdmaCfg, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaBsBaseAddr, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaNrdmaCfg, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaBnBaseAddr, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaErdmaCfg, kDpuRdmaRdmaErdmaCfg_ErdmaDataMode.place(1) | kDpuRdmaRdmaErdmaCfg_ErdmaDataSize.place(1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaEwBaseAddr, addresses.second);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaEwSurfStride, kDpuRdmaRdmaEwSurfStride_EwSurfStride.place(plan.output_surface_stride));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaFeatureModeCfg, kDpuRdmaRdmaFeatureModeCfg_BurstLen.place(15) | kDpuRdmaRdmaFeatureModeCfg_FlyingMode.place(1));
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSrcDmaCfg, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaSurfNotch, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaPadCfg, 0);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaWeight, 0x01010101);
  w.emit(kTargetDpuRdma, kDpuRdmaRdmaEwSurfNotch, 0);
  w.tail(kEnableElementWise);
  if (!w.ok()) [[unlikely]] return CompileError::OutOfMemory;
  return CompileError::None;
}

}  // namespace hardware::rknn
