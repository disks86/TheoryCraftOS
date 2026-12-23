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

// The Ethos-U behind the system's neural-unit interface (INeuralProcessingUnit, contract section 4.6): quantized 8-bit convolutions (standard,
// depthwise, average pooling) and additions run on the NPU; everything else goes to the unit this one is put in front of (the CPU's), or is "cannot".
//
// A kept convolution is planned once (EthosUCompiler: plan_convolution) into its own buffers: region 0 holds the bias/scale table and the weight
// stream (11.7), region 1 the input map at offset 0 and the output map after it at a 64-byte boundary; the command stream is built once too, since
// its addresses are offsets into the regions (9.1), and EthosUDevice copies and validates it at every submit (17). A run copies the input into
// region 1, submits, waits, and copies the output out.
//
// add_quantized() lays the flat views out as a map of 16 channels, rows of up to 1024 columns (element i at row i / (16 * columns), column
// (i / 16) % columns, channel i % 16: in NHWC that is byte i again); the tail of the last row holds the zero points and its results are dropped.
//
// What the hardware path does not offer, and why:
//  - Kept matrices and matmul_i8 (computes_in_hardware() is false): the interface promises the exact 32-bit sums; the Ethos-U writes only the
//    requantized output of its output unit (11.4, 10.4: OFM precision 8, 16 or 32 bits after scaling), so the raw sums are not what it returns.
//  - activate() and softmax() take floats: the AArch64 kernel has no floating point (contract 8); they go to the fallback.
//  - A convolution the compiler refuses (CompileError::Unsupported, Scale, NoBlock: see EthosUCompiler.hpp) is kept all the same and computed on the
//    CPU, so the caller need not care; last_refusal() says why.
//
// A result is the CPU reference's (hardware::quantized) or one output step away from it, as the interface allows. A run whose job fails or times
// out is computed again on the CPU; after kBreakAfter such failures in a row the hardware path is given up (quantized_in_hardware() turns false).
//
// Thread-safe: runs of different convolutions are submitted side by side (the device queues them); runs of one convolution take turns, since it owns
// one set of buffers; additions share one set of buffers and take turns.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCompiler.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUDevice.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::ethos_u {

class EthosUNpu final : public INeuralProcessingUnit {
 public:
  static constexpr uint32_t kMaxKept = 256;
  static constexpr uint32_t kBreakAfter = 3;              // job failures in a row before the hardware path is given up
  static constexpr uint64_t kJobWaitUs = 5'000'000;       // far beyond the device's own timeout (500 ms, once extended): a wait that runs out means a stuck device
  static constexpr uint32_t kAddChannels = 16;
  static constexpr uint32_t kAddMostColumns = 1024;
  static constexpr uint32_t kAddMostRows = 65536;         // the map dimension limit (10.4: 16-bit minus-one fields)
  static constexpr uint64_t kMapAlignment = 64;           // where region 1's second and third maps start (9.2 asks for 16)

  // `fallback` (may be null) is asked for what the NPU does not do; it must outlive this object. The device must be started and outlive it too.
  EthosUNpu(EthosUDevice& device, allocators::IAllocator& allocator, INeuralProcessingUnit* fallback = nullptr)
      : device_(device), allocator_(allocator), fallback_(fallback) {}
  ~EthosUNpu() { shutdown(); }
  EthosUNpu(const EthosUNpu&) = delete;
  EthosUNpu& operator=(const EthosUNpu&) = delete;
  // The unit asked for what the NPU does not do. Set it before the first convolution is kept.
  void set_fallback(INeuralProcessingUnit* fallback) override { fallback_ = fallback; }

  // --- IHardware
  const char* name() const override { return "Arm Ethos-U NPU"; }
  bool initialize() override { return device_.started(); }
  // Drops every kept convolution and the addition's buffers (before the device stops).
  void shutdown() override;

  // --- INeuralProcessingUnit
  uint32_t compute_units() const override { return device_.started() ? device_.identity().cores : 0; }
  uint64_t memory_bytes() const override { return device_.sram_bytes(); }
  bool computes_in_hardware() const override { return false; }
  uint64_t busy_us() const override { return device_.statistics().busy_us; }
  bool matmul_i8(ArrayView<const int8_t> a, ArrayView<const int8_t> b, ArrayView<int32_t> c, uint32_t m, uint32_t n, uint32_t k) override {
    return fallback_ && fallback_->matmul_i8(a, b, c, m, n, k);
  }
  bool matmul_f32(ArrayView<const float> a, ArrayView<const float> b, ArrayView<float> c, uint32_t m, uint32_t n, uint32_t k) override {
    return fallback_ && fallback_->matmul_f32(a, b, c, m, n, k);
  }
  MatrixId keep_matrix(ArrayView<const int8_t> a, uint32_t rows, uint32_t columns) override { return fallback_ ? fallback_->keep_matrix(a, rows, columns) : 0; }
  void drop_matrix(MatrixId matrix) override {
    if (fallback_) fallback_->drop_matrix(matrix);
  }
  bool multiply_matrix(MatrixId matrix, ArrayView<const int8_t> vectors, uint32_t count) override {
    return fallback_ && fallback_->multiply_matrix(matrix, vectors, count);
  }
  bool matrix_sums(uint32_t row, ArrayView<int32_t> out) const override { return fallback_ && fallback_->matrix_sums(row, out); }
  bool activate(ArrayView<float> data, NpuActivation kind) override { return fallback_ && fallback_->activate(data, kind); }
  bool softmax(ArrayView<float> data) override { return fallback_ && fallback_->softmax(data); }

  ConvolutionId keep_convolution(const NpuConvolution& convolution) override;
  bool run_convolution(ConvolutionId convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) override;
  void drop_convolution(ConvolutionId convolution) override;
  bool add_quantized(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out,
                     NpuQuantization qout) override;
  bool quantized_in_hardware() const override {
    return !__atomic_load_n(&broken_, __ATOMIC_ACQUIRE) && device_.started() && !device_.broken();
  }

  // --- what happened
  uint64_t hardware_runs() const { return __atomic_load_n(&hardware_runs_, __ATOMIC_RELAXED); }   // convolutions and additions the NPU computed
  uint64_t cpu_runs() const { return __atomic_load_n(&cpu_runs_, __ATOMIC_RELAXED); }             // ... the CPU computed (refused, or after a failure)
  uint64_t failed_jobs() const { return __atomic_load_n(&failed_jobs_, __ATOMIC_RELAXED); }       // runs whose job failed or timed out
  // Whether the kept convolution is one the NPU computes (false: the compiler refused it; last_refusal() says why for the last refusal).
  bool kept_in_hardware(ConvolutionId convolution);
  CompileError last_refusal() const { return static_cast<CompileError>(__atomic_load_n(&last_refusal_, __ATOMIC_RELAXED)); }

 private:
  struct Kept {
    explicit Kept(allocators::IAllocator& allocator) : weights(allocator), bias(allocator), stream(allocator) {}
    ConvolutionId id = 0;
    bool hardware = false;
    ConvolutionId fallback_id = 0;       // the fallback unit's number, when it keeps the convolution for the CPU path
    NpuConvolution description;          // (its views point into `weights` and `bias`)
    ByteBuffer weights;
    List<int32_t> bias;
    ByteBuffer stream;                   // the command stream, little-endian words
    driver::DmaBuffer coefficients;      // region 0 (empty for a pool: no coefficients)
    driver::DmaBuffer io;                // region 1: input at 0, output at ofm_offset
    uint64_t ifm_bytes = 0, ofm_offset = 0, ofm_bytes = 0;
    kernel::Mutex run_lock;              // one run at a time: the buffers are this convolution's
    uint32_t users = 0;                  // runs that hold the object (taken under table_lock_); drop waits for 0 before it destroys it
  };

  // Builds the hardware side of `kept`. False: not for the hardware (a refusal, or no memory); nothing is left allocated.
  [[nodiscard]] bool build_hardware(Kept& kept);
  static void release_hardware(Kept& kept);
  // What became of one job: Done; Failed (the NPU ran it and it failed or timed out: counts towards kBreakAfter); NotRun (it never reached the
  // NPU: no memory for the device's copy of the stream, a queue that stayed full, a device that stopped: not the hardware's failure).
  enum class RunResult : uint8_t { Done, Failed, NotRun };
  [[nodiscard]] RunResult run_hardware(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
  [[nodiscard]] bool run_cpu(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
  // Submits one job (waiting for room in the queue) and waits for it.
  [[nodiscard]] RunResult run_job(ConstByteView stream, const driver::DmaBuffer* region0, const driver::DmaBuffer* region1);
  void note_result(RunResult result);
  void note_refusal(CompileError error);
  Kept* acquire(ConvolutionId id);
  static void release(Kept* kept) { __atomic_fetch_sub(&kept->users, 1u, __ATOMIC_RELEASE); }
  static void await_unused(Kept& kept);
  [[nodiscard]] bool add_hardware(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out,
                                  NpuQuantization qout);

  EthosUDevice& device_;
  allocators::IAllocator& allocator_;
  INeuralProcessingUnit* fallback_;
  kernel::Mutex table_lock_;                 // kept_ and next_id_
  UniquePointer<Kept> kept_[kMaxKept];
  ConvolutionId next_id_ = 1;
  kernel::Mutex add_lock_;                   // the addition's buffer
  driver::DmaBuffer add_io_;
  uint8_t last_refusal_ = 0;                 // a CompileError (atomics take integers)
  bool broken_ = false;
  uint32_t failures_in_a_row_ = 0;
  uint64_t hardware_runs_ = 0, cpu_runs_ = 0, failed_jobs_ = 0;
};

// Adds the unit to a registry (EthosURegistration.cpp): "arm,ethos-u65", "arm,ethos-u85" and their SoC compatibles.
void register_ethos_u(driver::DriverRegistry& registry);

}  // namespace hardware::ethos_u
