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

// One operation of the interface compiled into what the NPU runs (VipNpu.md 9.4, 10.3, 10.4, 10.5, 11): the NN job, the TP jobs around it,
// the coefficient buffer, the descriptors, the layout of one device buffer that holds all of it, and the command stream of the inference.
//
// Plan, then emit. compile_*() lowers the operation, tiles it, codes its coefficients, plans the VIP SRAM and checks the TP plans; it
// fixes every size, so layout() is known before any device memory exists. emit() is given that memory (its CPU view and its GPU address)
// and writes the coefficients and every descriptor into it, and the stream into a command writer:
//
//   convolution: TP transpose (NHWC input -> planar), [TP reshuffle (space-to-depth)], NN job, TP detranspose (planar -> NHWC output),
//                the epilogue (GL_FLUSH_CACHE 0xC23 twice);
//   addition:    the NN job over both operands laid back to back, the epilogue (element-wise: the layout does not matter).
//
// Within the stream the jobs run in order and each sees the previous one's output (10.5): the NN descriptor has nn_layer_flush = 1, a
// multi-core TP operation no_flush = 1 on all but its last descriptor. Mesa's eight zero words before the first job and two after the
// epilogue are left out (10.1, status file).
//
// Buffer layout, every part 64-byte aligned (the descriptors must be, 5.5; the rest so that no two parts share a cache line):
//   input (NHWC; for an addition a then b), planar input, reshuffled input, planar output (v7: the padded channel count of 11.5),
//   output (NHWC), coefficients, descriptors (the NN descriptor in the chip's size, then each TP plan's descriptors 128 bytes apart).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCoefficients.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLowering.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTiling.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTp.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::viv_vip {

enum class CompileError : uint8_t {
  None,
  Lowering,        // the lowering refused the operation (lowering_error() says why)
  Tiling,          // tiling_error()
  Coefficients,    // coefficient_error()
  Sram,            // sram_error()
  Tp,              // a TP plan was refused (tp_error())
  NoTpCores,       // a convolution needs the TP transposes and the chip has no TP engine
  HeaderCores,     // NN v8 with more NN cores than the coefficient header describes (status file, open gaps)
  TooLarge,        // the buffer would pass the 32-bit GPU address space
  NotCompiled,     // emit() before a successful compile
  BufferTooSmall,  // emit() was given less than layout().total bytes
  Stream,          // the command writer ran out of room or refused an address
  Misaligned,      // emit() was given a buffer address that is not 64-byte aligned
  OutOfMemory,
};
const char* compile_error_name(CompileError error);

// Byte offsets in the operation's device buffer; 0 bytes where a part is absent.
struct VivVipLayout {
  uint64_t input = 0, input_bytes = 0;
  uint64_t planar_input = 0, planar_input_bytes = 0;
  uint64_t reshuffled = 0, reshuffled_bytes = 0;
  uint64_t planar_output = 0, planar_output_bytes = 0;
  uint64_t output = 0, output_bytes = 0;
  uint64_t coefficients = 0, coefficient_bytes = 0;
  uint64_t descriptors = 0, descriptor_bytes = 0;
  uint64_t total = 0;
};

// The most words emit() writes into the stream: every job start in its longer (vendor) form, PS_UNK10A4 after each TP operation,
// and the epilogue.
inline constexpr uint32_t kOperationStreamWords = 2 * (9 * (kMaxTpCores + 2) + 9 + 2);

class VivVipOperation {
 public:
  explicit VivVipOperation(allocators::IAllocator& allocator) : job_(allocator), coefficients_(allocator) {}
  VivVipOperation(const VivVipOperation&) = delete;
  VivVipOperation& operator=(const VivVipOperation&) = delete;

  [[nodiscard]] CompileError compile_convolution(const NpuConvolution& convolution, const VivVipChip& chip, const VivVipLoweringOptions& options);
  // out = a + b (or a - b) of two tensors of height x width x channels elements; the input part of the buffer holds a, then b.
  [[nodiscard]] CompileError compile_addition(uint32_t height, uint32_t width, uint32_t channels, NpuQuantization a, NpuQuantization b,
                                              NpuQuantization output, bool subtract, const VivVipChip& chip);

  bool compiled() const { return compiled_; }
  const VivVipLayout& layout() const { return layout_; }
  const VivVipNnJob& job() const { return job_; }
  const VivVipTiling& tiling() const { return tiling_; }
  const VivVipCoefficientInfo& coefficient_info() const { return info_; }
  ConstByteView coefficients() const { return coefficients_.view(); }
  bool is_addition() const { return addition_; }
  // The number of TP operations and NN jobs the stream starts (for an addition: 0 and 1).
  uint32_t tp_operations() const { return addition_ ? 0 : (job_.reshuffle ? 3u : 2u); }
  // The detail of the last error.
  LoweringError lowering_error() const { return lowering_error_; }
  TilingError tiling_error() const { return tiling_error_; }
  CoefficientError coefficient_error() const { return coefficient_error_; }
  SramError sram_error() const { return sram_error_; }
  TpError tp_error() const { return tp_error_; }

  // Writes the coefficients and the descriptors into `buffer` (the CPU view of the device buffer at GPU address `base`, at least
  // layout().total bytes; the other parts are left as they are) and the job starts and epilogue into `stream`.
  [[nodiscard]] CompileError emit(ByteView buffer, uint32_t base, const JobOptions& options, viv_gc::VivGcCommandWriter& stream);

 private:
  [[nodiscard]] CompileError finish_nn(const VivVipChip& chip);
  [[nodiscard]] CompileError plan_tp(uint32_t base, VivVipTpPlan* transpose, VivVipTpPlan* reshuffle, VivVipTpPlan* detranspose);
  void reset();

  VivVipNnJob job_;
  ByteBuffer coefficients_;
  VivVipCoefficientInfo info_;
  VivVipTiling tiling_;
  VivVipSramPlan sram_;
  VivVipChip chip_;
  VivVipLayout layout_;
  // The TP plans (members: three plans are a few kilobytes, too much for a kernel stack).
  VivVipTpPlan transpose_, reshuffle_, detranspose_;
  // The convolution's NHWC shapes (the transposes).
  uint32_t in_h_ = 0, in_w_ = 0, in_c_ = 0, out_h_ = 0, out_w_ = 0, out_c_ = 0;
  uint32_t tp_cores_ = 0;
  bool addition_ = false;
  bool compiled_ = false;
  LoweringError lowering_error_ = LoweringError::None;
  TilingError tiling_error_ = TilingError::None;
  CoefficientError coefficient_error_ = CoefficientError::None;
  SramError sram_error_ = SramError::None;
  TpError tp_error_ = TpError::None;
};

}  // namespace hardware::viv_vip
