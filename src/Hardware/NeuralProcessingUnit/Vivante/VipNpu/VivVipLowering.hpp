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

// Lowering of quantized operations to what the NN core computes (VipNpu.md 11.1, 11.2, 11.4): a convolution, depthwise convolution or
// average pool of INeuralProcessingUnit, a fully connected layer, an addition or subtraction, each becomes one NN job: the geometry the
// descriptor of 11.2 takes, the weights in the coefficient order [output channel][input channel z][a][b] (a over kernel_xy_size, b over
// kernel_y_size, b fastest), the biases at the scale input x weight, the zero points and the requantisation of 11.3.
//
// Image layout. The NN core reads and writes planar images ([channel][row][column], column fastest): the TP transpose (11.7) turns the
// interface's NHWC tensors into this form and back. A row of the planar image is the descriptor's X (in_image_x_size = W), a column its
// Y (= H); the kernel's a runs over rows (kernel_xy_size = KH) and b over columns (kernel_y_size = KW), so weight (z, a, b) meets pixel
// (z, y + a, x + b) of the window. Only square kernels are lowered (11.2: Mesa writes no other, so which extent the hardware takes for
// which axis is untested); a fully connected layer is the exception, with the orientation stated at lower_fully_connected().
//
// Choices where 11.4 allows any equivalent method (each in the status file):
//   - Padding is the input offset -pad (top, left), the position of the first window in the image. It agrees with Mesa's table of 11.2
//     for kernels up to 6; Mesa writes -2 for every kernel of 5 or more, which for 7 and above is not "same" padding (open gap).
//   - Stride 2 uses first-pixel pooling (pooling = 3, output sizes doubled) unless the options ask for space-to-depth, or on NN v7 for
//     a strided depthwise convolution whose input is 3 to 7 rows high, where the document's consistent choice is the TP reshuffle.
//     Space-to-depth gives the job a reshuffled input (11.7) and the weights of 11.4 step 5.
//   - Additions and subtractions on both versions are the general form of 11.4 step 8 (third case): a 1x1 kernel over the 2C planes of
//     both operands. The two weights and their zero point are quantised so that the datapath of 11.3 computes s1 (a - z1) + s2 (b - z2);
//     Mesa's weights for this case (the document's formulas) do not agree with that datapath (open gap), and v7's dedicated form
//     (step 7) is not used.
//   - A v8 depthwise convolution with more than one channel but fewer channels than NN cores is expanded as on v7: the v8 channel
//     selection of 11.6 leaves the channel range for it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCoefficients.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipQuant.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTiling.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::viv_vip {

enum class LoweringError : uint8_t {
  None,
  BadDescription,        // quantized::convolution_valid refused it, or views of the wrong size
  Stride,                // a stride other than 1 or 2, or different strides along X and Y (the NN core has none: 11.4)
  NonSquareKernel,       // KH != KW (11.2)
  KernelSize,            // a kernel above the chip's NN_KERNEL_X_SIZE (11.1)
  Padding,               // an input offset that does not fit NN_INIMAGE_OFFSET_BITS (11.2)
  ImageSize,             // a size above its descriptor field (13-bit X/Y, 14-bit Z, 20-bit kernel depth)
  FullyConnectedInputs,  // 1280 or more inputs (11.1: Mesa's limit)
  Scale,                 // a requantisation the core cannot express (11.3)
  OutOfMemory,
};
const char* lowering_error_name(LoweringError error);

struct VivVipLoweringOptions {
  bool space_to_depth = false;   // stride 2 through the TP reshuffle rather than first-pixel pooling
};

// One NN job, lowered.
class VivVipNnJob {
 public:
  explicit VivVipNnJob(allocators::IAllocator& allocator) : weights(allocator), biases(allocator) {}
  VivVipNnJob(const VivVipNnJob&) = delete;
  VivVipNnJob& operator=(const VivVipNnJob&) = delete;

  // Descriptor geometry (11.2).
  uint32_t in_x = 0, in_y = 0, in_z = 0;   // the planar input the core reads (after a reshuffle: the reshuffled image)
  uint32_t out_x = 0, out_y = 0;           // the descriptor's output sizes (doubled under first-pixel pooling)
  uint32_t out_z = 0;                      // output channels
  uint32_t result_x = 0, result_y = 0;     // the output plane in memory
  uint32_t kernel_xy = 0, kernel_y = 0;    // K1 (a, rows), K2 (b, columns)
  int32_t in_x_offset = 0, in_y_offset = 0;
  uint32_t stride = 1;                     // the operation's own stride (the tiling of 11.9 uses it)
  bool first_pixel_pooling = false;
  bool depthwise = false;                  // v8 native depthwise (descriptor depthwise = 1); v7: the sequential order's b split
  bool pointwise = false;                  // a 1x1 convolution of the model (the v7 core-6 order)
  bool fully_connected = false;
  // Space-to-depth: the input goes through the TP reshuffle of 11.7 first.
  bool reshuffle = false;
  uint32_t source_x = 0, source_y = 0, source_z = 0;   // the image the reshuffle reads (planar)
  uint32_t reshuffle_pad_x = 0, reshuffle_pad_y = 0;   // its window starts at -pad
  // Quantisation.
  uint8_t input_zero_point = 0, weight_zero_point = 0, output_zero_point = 0;
  uint32_t input_scale_bits = 0, weight_scale_bits = 0, output_scale_bits = 0;
  VivVipRequant requant;                   // from input x weight / output scale (11.3)
  // Coefficients before coding.
  ByteBuffer weights;                      // [out_z][in_z][kernel_xy][kernel_y] (v8 depthwise: [out_z][kernel_xy][kernel_y])
  List<int32_t> biases;                    // per output channel at scale input x weight, input zero point not folded in

  // The coder's view of the weights (valid while the job lives).
  VivVipKernelSet kernel_set() const;
};

// A convolution, depthwise convolution or average pool of the interface (NHWC uint8, per-tensor scales).
[[nodiscard]] LoweringError lower_convolution(const NpuConvolution& convolution, const VivVipChip& chip, const VivVipLoweringOptions& options,
                                              VivVipNnJob* job);

// A fully connected layer of `inputs` inputs (11.4 step 6): weights [outputs][inputs], one bias per output. X = the largest divisor of N
// up to 15, Y = the largest divisor of N / X up to 15 (up to the chip's NN_KERNEL_X_SIZE where that is smaller: 11 on the A311D), Z = N / (X x Y); kernel_xy_size = X, kernel_y_size = Y. Under this unit's reading
// (a over rows) the input vector is the planar image of X rows of Y columns and Z planes, so neither the input nor the weights are
// reordered: element i of both meets at the same window position.
[[nodiscard]] LoweringError lower_fully_connected(uint32_t inputs, uint32_t outputs, ArrayView<const uint8_t> weights, ArrayView<const int32_t> bias,
                                                  NpuQuantization input, NpuQuantization weight, NpuQuantization output, const VivVipChip& chip,
                                                  VivVipNnJob* job);

// out = a + b (or a - b) of two planar tensors of `channels` planes of `height` x `width`, laid back to back in one buffer (a first).
[[nodiscard]] LoweringError lower_addition(uint32_t height, uint32_t width, uint32_t channels, NpuQuantization a, NpuQuantization b,
                                           NpuQuantization output, bool subtract, const VivVipChip& chip, VivVipNnJob* job);

// The tiling input of 11.9 for a job.
VivVipTilingInput tiling_input(const VivVipNnJob& job, const VivVipChip& chip);

// The NN descriptor of a lowered job (11.2, 11.3, 11.9, 11.10): sizes, strides (row pitch = X size, rows per plane = Y size, both
// doubled under first-pixel pooling as Mesa writes them), offsets, zero points, requantisation, tiling, caching and the three
// addresses (the kernel address 64-byte aligned).
void fill_nn_descriptor(const VivVipNnJob& job, const VivVipChip& chip, const VivVipTiling& tiling, const VivVipSramPlan& sram,
                        uint32_t input_address, uint32_t output_address, uint32_t kernel_address, VivVipNnDescriptor* descriptor);

// The factorisation of 11.4 step 6 (exposed for the tests).
void fully_connected_shape(uint32_t inputs, uint32_t limit, uint32_t* x, uint32_t* y, uint32_t* z);

}  // namespace hardware::viv_vip
