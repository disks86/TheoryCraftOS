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

// From a network operation to what an RKNN job needs (docs/Hardware/Rockchip/RknnNpu.md 11): the plan of a convolution (the geometry the registers take,
// the split into tasks that fit the convolution buffer, the requantization values, the sizes of the buffers), the contents of the weight and bias buffers,
// and the register-command list of each task. The operations: convolution, depthwise convolution, average pooling (as a depthwise convolution), each
// optionally with a second tensor added to its result in the DPU, and the stand-alone addition of two tensors.
//
// How a driver uses it, for a convolution:
//
//   ConvolutionPlan plan(allocator);
//   if (plan_convolution(spec, &plan) != CompileError::None) -> not for the hardware: compute it on the CPU
//   allocate plan.input_buffer_bytes, plan.output_buffer_bytes, plan.weight_buffer_bytes, plan.bias_buffer_bytes of device memory, map them
//   fill_convolution_weights(plan, weights_view, &written);  fill_convolution_bias(plan, bias_view);          // once
//   for each task i: emit_convolution_task(plan, i, addresses, list_i)                                         // once; 130 words each
//   (optional) chain_regcmd_list(list_i, address of list_i+1, words of list_i+1)
//   per run: pack_convolution_input(plan, nhwc, input_view); run the tasks in order on one core; unpack_feature(output_view, ...)
//
// The plan keeps the spec, whose weight and bias views are the caller's: they must stay valid until the buffers are filled (the emit functions do not
// read them). Nothing here allocates except the plan's task list and the List the caller passes to an emit function.
//
// Whatever section 11.1 of the document says the hardware path does not do is refused with an error, never programmed approximately: unequal strides,
// shapes beyond a register field, an output shape that does not follow from the input, scales the DPU's fields cannot hold.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnLayout.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnQuant.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnRegcmd.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::rknn {

// The convolution buffer (RknnNpu.md 3.3).
inline constexpr uint32_t kCbufBanks = 12, kCbufEntriesPerBank = 256, kCbufEntryBytes = 128;

struct TensorInfo {
  uint32_t height = 0, width = 0, channels = 0;
  uint8_t zero_point = 0;
  uint32_t scale_bits = 0x3F800000;
  constexpr NpuQuantization quantization() const { return NpuQuantization{scale_bits, zero_point}; }
};

enum class CompileError : uint8_t {
  None,
  ZeroDimension,      // a size, kernel or stride of zero
  UnequalStrides,     // the hardware path is only known for stride_x == stride_y
  StrideTooLarge,     // above 7
  KernelTooLarge,     // above 31
  PadTooLarge,        // above 15, or not below the kernel size
  DimensionTooLarge,  // a width, height, atom count or stride beyond its register field
  ChannelsTooLarge,
  ShapeMismatch,      // the output shape is not (input + pads - kernel) / stride + 1, or the channel counts do not fit the kind
  BadWeights,         // the weight view is shorter than the shape
  BadBias,            // the bias view is shorter than the output channels, or a table entry leaves 32 bits
  BadScale,           // a scale that is not a positive finite number
  ScaleOutOfRange,    // scales too far apart for the DPU's shift fields
  AddendShape,        // the tensor to add does not have the output's shape
  BufferTooSmall,     // not even one kernel's rows of the input fit the convolution buffer
  TooManyTasks,
  PoolShape,          // an average pool the hardware path does not take: filter not square, even or above 31, unequal strides, padding, channel counts that differ
  AddressRange,       // an address plus an offset passes 32 bits, or the list address is not 16-byte aligned
  BadTask,            // a task index beyond the plan
  OutOfMemory,
};
const char* compile_error_name(CompileError error);

struct ConvolutionSpec {
  TensorInfo input, output;
  bool depthwise = false;             // one kernel per channel (channel multiplier 1; input and output channels > 1 and equal)
  uint32_t kernel_height = 0, kernel_width = 0;
  uint32_t stride_y = 1, stride_x = 1;
  uint32_t pad_top = 0, pad_bottom = 0, pad_left = 0, pad_right = 0;
  ArrayView<const uint8_t> weights;   // [output channel][kernel row][kernel column][input channel]; depthwise [kernel row][kernel column][channel]
  NpuQuantization weights_quantization;
  ArrayView<const int32_t> bias;      // per output channel at scale input * weights; empty: zeros
  bool has_addend = false;            // a second tensor of the output's shape is added to the result in the DPU (the fused addition)
  TensorInfo addend;
  bool feeds_addition = false;        // this convolution's output is the second tensor of another convolution's fused addition (changes some values, 11.3)
};

// One task: the rows of the input one run of the hardware takes.
struct ConvolutionTask {
  uint32_t top_row = 0, bottom_row = 0;    // input rows, inclusive
  uint32_t input_height = 0;               // bottom_row - top_row + 1
  uint32_t output_width = 0, output_height = 0;
  uint32_t output_row = 0;                 // the first output row this task writes
  uint32_t pad_top = 0, pad_bottom = 0, pad_left = 0, pad_right = 0;
  uint32_t input_offset = 0, output_offset = 0;   // bytes added to the input and output addresses
  uint32_t input_banks = 0, weight_banks = 0;     // CNA_CBUF_CON0 DATA_BANK / WEIGHT_BANK
  uint32_t retained_rows = 0;              // rows shared with the previous task (its last rows are this task's first)
  bool weight_reuse = false;               // CNA_CBUF_CON0 WEIGHT_REUSE: the weights are still in the convolution buffer from the task before
};

struct ConvolutionPlan {
  explicit ConvolutionPlan(allocators::IAllocator& allocator) : tasks(allocator) {}

  ConvolutionSpec spec;
  bool raw_input = false;        // the input has one channel: unsigned bytes, converted by the CNA ("raw1")
  bool raw_widened = false;      // ... with rows of at least 16 bytes (more than one output channel, or an addition)
  bool addition = false;         // has_addend or feeds_addition
  bool reuse_weights = false;    // the weights stay in the convolution buffer between tasks: all tasks go into one job, on one core
  // 11.3.1, for the whole operation.
  uint32_t input_width = 0, input_channels = 0, input_channels_real = 0;
  uint32_t output_channels = 0;            // padded: what the CORE and the DPU are programmed with
  uint32_t weights_kernels = 0;
  uint32_t input_line_stride = 0, input_surface_stride = 0, output_surface_stride = 0;
  uint32_t input_data_entries = 0, surfaces_per_row = 0;
  // 11.3.2 and 11.3.3.
  uint32_t cvt_con0 = 0, cvt_con1 = 0, cvt_con5 = 0, pad_value = 0;
  // 11.4.
  uint32_t truncate_bits = 0;
  OutputScale output_scale;
  AddendScale addend_scale;      // (has_addend)
  // Device memory to allocate (each a whole number of bytes; the driver rounds to pages).
  uint64_t input_buffer_bytes = 0;    // what pack_convolution_input() writes into
  uint64_t output_buffer_bytes = 0;   // the output feature map: read with unpack_feature(height, width, channels of spec.output). Also the size the addend must have.
  uint64_t weight_buffer_bytes = 0;
  uint64_t bias_buffer_bytes = 0;
  List<ConvolutionTask> tasks;        // in order; at least one

  WeightShape weight_shape() const { return WeightShape{spec.output.channels, spec.kernel_height, spec.kernel_width, spec.input.channels, spec.depthwise}; }
};

// Checks the spec and fills the plan (an earlier content is replaced).
[[nodiscard]] CompileError plan_convolution(const ConvolutionSpec& spec, ConvolutionPlan* plan);

// The NPU addresses (IOVAs) of an operation's buffers.
struct ConvolutionAddresses {
  uint32_t input = 0, output = 0, weights = 0, bias = 0;
  uint32_t addend = 0;   // (has_addend) a feature map of the output's shape
};
inline constexpr uint32_t kConvolutionTaskWords = 130;   // 126 commands and the tail
// Appends the list of task `task` to `list`: exactly the commands of RknnNpu.md 11.2, in that order, ending with the tail for enable mask 0x1D.
// On an error nothing useful is in `list` (the caller drops it).
[[nodiscard]] CompileError emit_convolution_task(const ConvolutionPlan& plan, uint32_t task, const ConvolutionAddresses& addresses, List<uint64_t>& list);

// The weight buffer in the hardware's layout (pack_weights of the plan's shape). `written`: bytes produced; the rest of `out` is zeroed.
[[nodiscard]] CompileError fill_convolution_weights(const ConvolutionPlan& plan, ByteView out, uint64_t* written);
// The bias table, corrected and truncated; `out` (at least bias_buffer_bytes) is filled to its end with zeros.
[[nodiscard]] CompileError fill_convolution_bias(const ConvolutionPlan& plan, ByteView out);
// The input tensor (NHWC, spec.input's shape) into the input buffer: the feature layout, or the raw layout for a one-channel input.
[[nodiscard]] bool pack_convolution_input(const ConvolutionPlan& plan, ConstByteView nhwc, ByteView out);

// Average pooling as the hardware does it: a depthwise convolution whose every weight is 0x90, weight zero point 0x80 and weight scale
// 1 / (filter * filter * 16), no bias. Accepted: a square filter of odd size up to 31, equal strides, no padding, the same channel count in and out
// (more than one channel, as for any depthwise convolution). `weights` is filled with the weights and must outlive the use of `spec`.
[[nodiscard]] CompileError average_pool_spec(const TensorInfo& input, const TensorInfo& output, uint32_t filter_height, uint32_t filter_width, uint32_t stride_y, uint32_t stride_x,
                                             ByteBuffer& weights, ConvolutionSpec* spec);

// --- stand-alone addition (11.7): output = first + second, three feature maps of one shape

struct AdditionSpec {
  TensorInfo first, second, output;
};
struct AdditionPlan {
  AdditionSpec spec;
  AdditionScales scales;
  uint32_t channels = 0;                // align(channels, 16): what the DPU is programmed with
  uint32_t output_surface_stride = 0;   // width * height
  uint64_t buffer_bytes = 0;            // of each of the three feature maps
};
[[nodiscard]] CompileError plan_addition(const AdditionSpec& spec, AdditionPlan* plan);
struct AdditionAddresses {
  uint32_t first = 0, second = 0, output = 0;
};
inline constexpr uint32_t kAdditionTaskWords = 73;   // 69 commands and the tail
// Appends the list of the addition: the commands of 11.7 in the table's order, tail with enable mask 0x18.
[[nodiscard]] CompileError emit_addition_task(const AdditionPlan& plan, const AdditionAddresses& addresses, List<uint64_t>& list);

// Whether an addition whose one operand a convolution produces may be folded into that convolution (the rule of 11.1), given what the caller knows of
// the network around it.
struct FusionQuery {
  bool convolution_has_addend = false;        // the convolution already has a fused addition
  bool operand_read_elsewhere = false;        // the convolution's output is read by something other than this addition
  bool operand_is_network_output = false;
  bool other_is_convolution_input = false;    // the other operand is that convolution's own input
  bool other_produced_earlier = false;        // the other operand is a network input or produced before the convolution runs
};
constexpr bool can_fuse_addition(const FusionQuery& q) {
  return !q.convolution_has_addend & !q.operand_read_elsewhere & !q.operand_is_network_output & !q.other_is_convolution_input & q.other_produced_earlier;
}

}  // namespace hardware::rknn
