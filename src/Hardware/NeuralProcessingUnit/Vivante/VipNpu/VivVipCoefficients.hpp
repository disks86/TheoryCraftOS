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

// The two coefficient formats of the NN core (VipNpu.md 11.5 and 11.6): the buffer `kernel_address` points at, holding the weights of a
// lowered convolution (11.4), its biases with the input zero-point correction folded in, and (v7) each channel's output offset.
//
// NN v7, zero-run-length (11.5):
//   header of align64(4 x NN cores) bytes: word c = core c's stream size in bytes rounded up to 64
//   core streams, each starting on a 64-byte boundary: z (8 bits), kernels per core (16 bits), the coded kernels of every superblock,
//   zero bits up to a 32-bit boundary. A weight byte is 8 bits (z = 0) or a record (run of zero points: z bits, value: 8 bits).
//   Three kernel orders: "core 6" (1x1 kernels, more than 8 output channels), "interleaved" (more than one input channel), "sequential".
//   z is searched from NN_ZRL_BITS down to 0 for the smallest buffer (0 for additions and 1x1 kernels).
// NN v8, variable-length (11.6):
//   64-byte header (VipNpu.Descriptors.md 3), one stream per used core padded to 512 bits, then one 32-bit bias per output channel.
//   Every value is (w - wzp) mod 256 coded as a 3-bit (or 5-bit) symbol for its bit length and a payload, in the pipelined pair order.
//   The symbol map is chosen from the histogram of the bit lengths actually coded (the document allows any permutation; Mesa histograms
//   the raw bytes, which the document calls the worse input).
//
// Weights come in the order of 11.4 step 1: [output channel][input channel z][a over kernel_xy_size][b over kernel_y_size], b fastest,
// unsigned (a signed tensor is shifted by +128, its zero point likewise; the bias corrections only use w - wzp, which the shift keeps).
// A v8 depthwise kernel set holds one K1 x K2 kernel per channel.
//
// Pure functions that write into a ByteBuffer: no state, safe from any thread. Only 8-bit coefficients are produced (data type 0, as
// Mesa); the 16-bit forms of 11.11 are an open gap of the status file.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFields.hpp"

namespace hardware::viv_vip {

enum class CoefficientError : uint8_t {
  None,
  BadShape,          // a zero size, a kernel extent above 15, a depth above 20 bits, views of the wrong size
  TooManyKernels,    // the kernel count per core does not fit its 16-bit field
  BadSuperblocks,    // superblocks of 0, or more than the kernels per core, or (v8) a split that leaves the last superblock negative
  BadCores,          // NN core count 0
  HeaderCores,       // v8 with more cores than the 64-byte header describes (kV8HeaderMaxCores)
  BadZrlBits,        // a v7 run-length width above 8
  TooLarge,          // a size that does not fit 32 bits
  OutOfMemory,
};
const char* coefficient_error_name(CoefficientError error);

struct VivVipKernelSet {
  ConstByteView weights;                 // output_channels x input_channels x kernel_xy x kernel_y bytes (v8 depthwise: no input_channels)
  ArrayView<const int32_t> biases;       // one per output channel, as the model has them (int32, input zero point not yet folded in)
  uint32_t output_channels = 0;
  uint32_t input_channels = 0;           // Z, kernel_z_size
  uint32_t kernel_xy = 0;                // K1, the extent written to kernel_xy_size (a)
  uint32_t kernel_y = 0;                 // K2, the extent written to kernel_y_size (b)
  uint8_t weight_zero_point = 0;
  uint8_t input_zero_point = 0;          // after the +128 shift of a signed tensor
  bool depthwise = false;                // v7: splits b at 3 in the sequential order; v8: depthwise channel selection and blocks
  // NN v7 only.
  bool pointwise = false;                // a 1x1 convolution as the model had it: the "core 6" order when more than 8 output channels.
                                         // Off for a 1x1 kernel that came from a fully connected layer (Mesa's choice, see the status file).
  bool addition = false;                 // a v7 addition (11.4 step 7): output offset replaced by addition_offset, z = 0
  int32_t addition_offset = 0;
  uint32_t input_x_size = 0;             // in_image_x_size: inputs wider than 64 split b at 3 in the sequential order
  uint32_t output_plane = 0;             // elements of one output plane (W' x H'): the output offset of channel oc is output_plane x oc
};

struct VivVipCoefficientInfo {
  uint32_t total_bytes = 0;      // the buffer size
  uint32_t cache_bytes = 0;      // what 11.10 calls the coefficient cache size
  uint32_t cores_used = 0;       // u = min(OC, NN cores)
  uint32_t kernels_per_core = 0; // v7: ceil(OC / u), written in every stream; v8: ceil(OC / u) as well (the largest k(c))
  uint32_t zrl_bits = 0;         // v7: the z chosen
  uint32_t symbol_map = 0;       // v8: the header's symbol map
  uint32_t padded_channels = 0;  // v7: u x kernels per core; channels past OC are coded as zero-point kernels with bias 0, and the
                                 // core writes their planes, so the output buffer must hold this many planes (status file, gaps)
  uint32_t stream_bytes[16] = {};   // v7: header word c; v8: stream_size[c] in bits
};

inline constexpr uint32_t kMaxZrlBits = 8;          // the z field is 8 bits; no database entry goes above 8
inline constexpr uint32_t kV7StreamAlignment = 64;
inline constexpr uint32_t kV8StreamAlignmentBits = 512;
inline constexpr uint32_t kV8Version = 1;

// NN v7: `max_zrl_bits` is the chip's NN_ZRL_BITS, `superblocks` the S of 11.9. `out` is cleared and receives the whole buffer.
[[nodiscard]] CoefficientError encode_coefficients_v7(const VivVipKernelSet& kernels, uint32_t nn_cores, uint32_t max_zrl_bits,
                                                      uint32_t superblocks, ByteBuffer& out, VivVipCoefficientInfo* info);
// The same with a fixed z (the tests walk every z; the search above calls it).
[[nodiscard]] CoefficientError encode_coefficients_v7_with(const VivVipKernelSet& kernels, uint32_t nn_cores, uint32_t zrl_bits,
                                                           uint32_t superblocks, ByteBuffer& out, VivVipCoefficientInfo* info);

// NN v8 (cores must be at most kV8HeaderMaxCores).
[[nodiscard]] CoefficientError encode_coefficients_v8(const VivVipKernelSet& kernels, uint32_t nn_cores, uint32_t superblocks,
                                                      ByteBuffer& out, VivVipCoefficientInfo* info);

// Pieces of the v8 code, exposed for the tests and the engine model.
struct VivVipV8Code {
  uint8_t part0 = 0;       // 3 bits
  uint8_t part1 = 0;       // 2 bits, present when part0 = 2
  bool has_part1 = false;
  uint8_t part2 = 0;
  uint8_t part2_bits = 0;
};
// Bit length L of a value (0..7) as 11.6 steps 1 and 2 define it.
uint32_t v8_bit_length(uint8_t value);
// The code of `value` under `symbol_map` (bits 4i+3:4i = length of symbol i; must be a permutation of 0..7).
VivVipV8Code v8_code(uint8_t value, uint32_t symbol_map);
// The symbol map from a histogram of bit lengths: Mesa's starting map and compare-exchange network (11.6).
uint32_t v8_symbol_map(const uint32_t (&histogram)[8]);
// k(c) of 11.6: kernels of core c of u for `channels` output channels.
constexpr uint32_t v8_core_kernels(uint32_t channels, uint32_t cores_used, uint32_t core) {
  return channels / cores_used + (core < channels % cores_used ? 1u : 0u);
}

}  // namespace hardware::viv_vip
