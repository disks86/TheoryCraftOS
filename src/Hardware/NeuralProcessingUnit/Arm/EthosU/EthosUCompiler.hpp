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

// From operations to an Ethos-U command stream (docs/Hardware/Arm/EthosU.md 10.5, 10.6, 11): plan, then emit.
//
// - Planning (plan_convolution, plan_addition) turns an operation of the system's NPU interface (NpuConvolution, a quantized addition) into a fully
//   described ComputeOp: feature maps, block configuration (EthosUBlock), scales (EthosUScale) and, for convolutions, the coefficient bytes of region 0
//   (the bias/scale table at offset 0, the MLW weight stream after it at a 16-byte aligned offset: 11.7, 9.2). Addresses come from a Placement, so the
//   same plan serves any buffers.
// - Emission (EthosUStreamBuilder) writes the command sequences of 10.5 for compute operations and DMA transfers, with NPU_SET_BLOCKDEP before every
//   compute operation (11.6) and NPU_OP_KERNEL_WAIT / NPU_OP_DMA_WAIT before an operation that conflicts with an earlier one still running (10.6), and
//   ends with NPU_OP_STOP 0xffff. Parameters are sticky (the writer skips unchanged ones).
//
// What planning refuses (CompileError::Unsupported), and why: shapes beyond 65536, convolution kernels beyond the TRM limits (kernel_x * kernel_y <= 4096,
// kernel_y <= 64, padding 0-31 / 0-32), strides above 3, a weight sum above 127 x 65536 per channel (U55.md 3), scales whose ratio no 6-bit shift can
// hold, and U85 configurations with more than one weight decoder (EthosUBlock). An average pool outside the AVERAGE limits (kernel above 8x8 with
// padding, padding above 3 / 4) is planned as a depthwise convolution whose every weight is the same, which computes the same mean.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUBlock.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUFeatureMap.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosULut.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUScale.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUStream.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUWeights.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::ethos_u {

enum class CompileError : uint8_t {
  None,
  BadDescription,   // the operation itself is not valid (quantized::convolution_valid, a zero size)
  Unsupported,      // valid, but outside what the NPU (or this compiler) does: see the header
  BadMap,           // a feature map breaks the rules of 9.2 / 9.3 (check_map)
  Scale,            // a scale the hardware's multiplier and shift cannot hold
  NoBlock,          // no block configuration fits the internal buffers
  OutOfMemory,
  Stream,           // the stream writer refused a command (a value beyond its field)
};
const char* compile_error_name(CompileError error);

enum class PoolMode : uint8_t { Max = 0, Average = 1, ReduceSum = 2, Sum = 3 };   // NPU_OP_POOL (10.3); Sum is U85 only
enum class ElementwiseMode : uint8_t { Mul = 0x00, Add = 0x01, Sub = 0x02, Min = 0x03, Max = 0x04 };   // NPU_OP_ELEMENTWISE (10.3)

inline constexpr uint8_t kActivationLutNone = 0xFF;

// One compute operation, fully placed.
struct ComputeOp {
  OperationKind kind = OperationKind::Convolution;
  FeatureMap ifm, ifm2, ofm;
  bool ifm2_tensor = false;                      // elementwise: IFM2 is a tensor of the OFM shape (no broadcast)
  uint32_t kernel_height = 1, kernel_width = 1;  // undilated
  uint32_t stride_x = 1, stride_y = 1;
  uint32_t dilation_x = 1, dilation_y = 1;
  uint32_t pad_top = 0, pad_left = 0, pad_bottom = 0, pad_right = 0;
  Traversal traversal = Traversal::DepthFirst;   // convolution: DepthFirst or PartKernel; depthwise: Depthwise
  uint8_t weight_region = 0, scale_region = 0;
  uint64_t weight_base = 0, weight_length = 0, scale_base = 0, scale_length = 0;
  PoolMode pool_mode = PoolMode::Average;
  ElementwiseMode elementwise_mode = ElementwiseMode::Add;
  ScalePair ofm_scale;                           // pooling, elementwise and (U85) the first channel of a convolution
  AddScales add;                                 // elementwise ADD / SUB
  RoundMode round = RoundMode::DoubleSymmetric;  // the output rounding (U85: OFM_SCALE.round_mode, U55/U65: OFM_PRECISION.round_mode)
  uint8_t dbl_rnd = 0;                           // U85 OFM_SCALE.dbl_rnd
  RoundMode input_round = RoundMode::DoubleSymmetric;   // ADD/SUB input scaling (U85: Natural or DoubleSymmetric)
  int32_t activation_min = 0, activation_max = 255;
  uint8_t lut_slot = kActivationLutNone;         // an 8-bit table activation (11.5): the slot (U55/U65) or table number (U85), or none
  BlockConfig block;
};

// A 1D transfer (10.5): from an external region to an external region, or into internal memory (the LUT: `dst_internal`, destination 0x103).
struct DmaOp {
  uint8_t src_region = 0;
  uint64_t src = 0;
  uint8_t dst_region = 0;
  bool dst_internal = false;
  uint64_t dst = 0;
  uint64_t length = 0;
};

// 11.6: NPU_SET_BLOCKDEP for `next` after the compute operation `previous` (null: none; DMA transfers between them do not count).
uint32_t block_dependency(Product product, const ComputeOp* previous, const ComputeOp& next);

class EthosUStreamBuilder {
 public:
  EthosUStreamBuilder(const Identity& identity, List<uint32_t>& words);
  EthosUStreamBuilder(const EthosUStreamBuilder&) = delete;
  EthosUStreamBuilder& operator=(const EthosUStreamBuilder&) = delete;

  [[nodiscard]] CompileError compute(const ComputeOp& op);
  [[nodiscard]] CompileError dma(const DmaOp& op);
  // NPU_OP_STOP 0xffff; the stream is complete.
  [[nodiscard]] CompileError finish();
  // What the last compute() emitted, for tests.
  uint32_t last_blockdep() const { return last_blockdep_; }
  int32_t last_kernel_wait() const { return last_kernel_wait_; }   // -1: none
  int32_t last_dma_wait() const { return last_dma_wait_; }

 private:
  // A byte range one operation touches: region 0-7, 8 = the internal LUT memory.
  struct Range {
    uint8_t region = 0;
    uint64_t low = 0, high = 0;
  };
  struct Access {
    bool compute = false;
    Range reads[4];
    uint32_t read_count = 0;
    Range writes[2];
    uint32_t write_count = 0;
  };
  static constexpr uint32_t kHistory = 8;
  Access access_of(const ComputeOp& op) const;
  static Access access_of(const DmaOp& op);
  static bool conflict(const Access& a, const Access& b);
  void waits_for(const Access& next, bool skip_producer_read);
  void remember(const Access& access);
  void common_block(const ComputeOp& op);
  void block_and_layout(const ComputeOp& op);
  CompileError result();

  Identity identity_;
  EthosUStreamWriter writer_;
  bool prologue_done_ = false;
  bool finished_ = false;
  ComputeOp previous_;
  bool has_previous_ = false;
  Access history_[kHistory];
  uint32_t history_count_ = 0;
  uint32_t last_blockdep_ = 0;
  int32_t last_kernel_wait_ = -1, last_dma_wait_ = -1;
};

// Where an operation's data lies.
struct Placement {
  uint8_t coefficient_region = 0;
  uint64_t coefficient_base = 0;
  uint8_t ifm_region = 1, ifm2_region = 1, ofm_region = 1;
  uint64_t ifm_base = 0, ifm2_base = 0, ofm_base = 0;
};

struct ConvolutionPlan {
  explicit ConvolutionPlan(allocators::IAllocator& allocator) : coefficients(allocator) {}
  ComputeOp op;
  ByteBuffer coefficients;          // region `coefficient_region` from `coefficient_base`: the bias/scale table, then the weight stream (empty for a pool)
  uint64_t ifm_bytes = 0, ofm_bytes = 0;
  bool as_depthwise_pool = false;   // an average pool planned as a depthwise convolution
};

// A convolution of the interface (standard, depthwise or average pool) as one operation over NHWC uint8 maps at the placement's offsets.
[[nodiscard]] CompileError plan_convolution(const Identity& identity, const NpuConvolution& convolution, const Placement& placement, ConvolutionPlan* out);

// out = a + b over `height x width x depth` uint8 elements (NHWC), each with its quantization (5.3).
[[nodiscard]] CompileError plan_addition(const Identity& identity, uint32_t height, uint32_t width, uint32_t depth, NpuQuantization qa, NpuQuantization qb,
                                         NpuQuantization qout, const Placement& placement, ComputeOp* out);

// 11.5: makes `op` look its 8-bit OFM up in the table at `table_offset` of external region `table_region` (16-byte aligned, 256 bytes: EthosULut),
// loaded into LUT slot `slot`: ACTIVATION selects it, the clamp becomes the OFM type's range (the table's input range, as Mesa writes it), the block is
// chosen again with the LUT's SHRAM banks kept free, and `load` is the DMA (destination 0x103) to emit before `op`; the builder then waits for it.
// Unsupported for an OFM that is not 8-bit.
[[nodiscard]] CompileError attach_lut(const Identity& identity, uint32_t slot, uint8_t table_region, uint64_t table_offset, ComputeOp* op, DmaOp* load);

// The rounding this compiler uses: U85 Symmetric (round half away from zero, the reference's), U55/U65 Natural (the closest the U65 field offers).
constexpr RoundMode output_rounding(Product product) { return product == Product::U85 ? RoundMode::Symmetric : RoundMode::Natural; }

}  // namespace hardware::ethos_u
