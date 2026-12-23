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

// The block configuration of one compute operation (docs/Hardware/Arm/EthosU.md 11.2, 11.3, 11.8, EthosU.U55.md 1-2): the OFM block the NPU works
// in, the IFM block that follows from it, and the internal buffer layout it needs.
//
// - U55/U65: the OFM block is a multiple of the configuration's minimum block (U55.md 1; 2x2x8 on the U65 and the U55-256), within 64 x 32 x 128, and
//   the SHRAM partition (IFM_IB_END, AB_START, IFM2_IB_START) is computed with Vela's granules (U55.md 1-2), which reproduce the TRM's steps; the U65
//   is the U55-256 per core (11.3, 11.8: the U65-512 is driven as one core, PARALLEL_MODE 0).
// - U85-128 and U85-256: the OFM micro-block is chosen by Mesa's rules (11.3), its ACC_FORMAT value written, and the block must fit the IFM and
//   accumulator RAM of the configuration (11.2, 11.8) with two blocks in each. The configurations with several weight decoders (512 and up) are
//   refused: their weights must be split into one stream per decoder in a way the document only outlines (11.8).
// The cheapest block by Mesa's estimate (IFM and weight fetches) is kept. The choice affects only speed, as long as the layout fits (11.2).
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUFeatureMap.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUWeights.hpp"

namespace hardware::ethos_u {

enum class OperationKind : uint8_t { Convolution, Depthwise, Pooling, Elementwise };

// The parts of an operation the block configuration depends on.
struct BlockProblem {
  OperationKind kind = OperationKind::Convolution;
  uint32_t ofm_height = 1, ofm_width = 1, ofm_depth = 1;
  uint32_t ifm_depth = 1;
  uint32_t kernel_height = 1, kernel_width = 1;   // dilated: (k - 1) * dilation + 1
  uint32_t stride_y = 1, stride_x = 1;
  uint32_t pad_top = 0, pad_bottom = 0, pad_left = 0, pad_right = 0;
  bool upscale = false;                           // IFM_UPSCALE not 0
  ElementType ifm_type = ElementType::U8;
  bool part_kernel = false;                       // the weight order (Convolution only)
  bool reduce_sum = false;                        // a pooling in REDUCE_SUM mode
  bool scaled = true;                             // the operation scales its output (accumulator choice, U55.md 2)
  uint32_t lut_bytes = 0;                         // a LUT the operation uses (0: none)
  bool ifm2_tensor = false;                       // an elementwise operation with a tensor second operand
};

struct BlockConfig {
  uint32_t ofm_width = 0, ofm_height = 0, ofm_depth = 0;
  uint32_t ifm_width = 0, ifm_height = 0, ifm_depth = 0;
  // U55/U65 (11.3, U55.md 2), in banks.
  uint32_t ib_end = 0, ab_start = 0, ifm2_ib_start = 0;
  uint8_t acc_format = 0;                         // ACC_FORMAT: 0 = 32-bit, 1 = 40-bit (U55/U65), 0 = 32-bit (U85)
  // U85 (11.3).
  uint8_t microblock = 0;                         // ACC_FORMAT.microblock
  uint32_t ublock_width = 0, ublock_height = 0, ublock_depth = 0;
  uint32_t ifm_block_depth = 0;                   // the weight order's IFM block depth (Formats 2.2)
  // The weight order's OFM micro-block depth (Formats 2.1, 2.2).
  uint32_t weight_ublock_depth = 8;
};

enum class BlockError : uint8_t {
  None,
  Unsupported,   // a configuration this file has no tables for (U85-512 and up), or a 32-bit IFM
  BadProblem,    // a zero dimension, a stride or kernel out of range
  NoFit,         // no block fits the internal buffers
};
const char* block_error_name(BlockError error);

// Mesa's choice of part-kernel-first order for a non-depthwise convolution (11.2).
bool choose_part_kernel(uint32_t ifm_depth, uint32_t kernel_elements);

// The rows (or columns) of the IFM that `outputs` rows of output need with a kernel of `kernel` (dilated) rows (U55.md 2, TRM table 4-140).
uint32_t ifm_rows_needed(uint32_t outputs, uint32_t stride, uint32_t kernel, bool upscale);

[[nodiscard]] BlockError choose_block(const Identity& identity, const BlockProblem& problem, BlockConfig* out);

// For tests and the stream emitter: the SHRAM layout of a given U55/U65 block (fills the bank fields of `config`). False if it does not fit.
[[nodiscard]] bool shram_layout(const Identity& identity, const BlockProblem& problem, BlockConfig* config);

}  // namespace hardware::ethos_u
