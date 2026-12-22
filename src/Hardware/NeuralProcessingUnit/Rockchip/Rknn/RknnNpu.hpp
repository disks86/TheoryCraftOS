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

// The RKNN NPU behind the system's neural-unit interface (INeuralProcessingUnit): quantized 8-bit convolutions (standard, depthwise, average pooling) and
// additions run on the NPU's cores; everything else the interface has goes to the unit this one is put in front of (the CPU's), or is answered "cannot".
//
// What the hardware path does not offer, and why:
//  - Kept matrices and matmul_i8 (computes_in_hardware() is false): that interface promises the exact 32-bit sums of each strip. The NPU's only output path
//    is the DPU's requantized 8-bit result (docs/Hardware/Rockchip/RknnNpu.md 11.4; the other output precisions are not documented), so the sums cannot be
//    read back.
//  - A convolution the compiler refuses (unequal strides, shapes beyond a register field, scales the DPU's shift fields cannot hold, an average pool that is
//    not a square odd filter without padding, more tasks than one job holds): kept all the same, and computed on the CPU, so the caller need not care.
//
// A result is the CPU reference's (hardware::quantized) or one output step away from it, as the interface allows. A run whose job fails or times out is
// computed again on the CPU, so a caller always gets a correct result; after kBreakAfter such failures in a row the hardware path is given up
// (quantized_in_hardware() turns false) and everything is computed on the CPU.
//
// add_quantized() maps the flat views onto a cube the DPU takes: 16 channels, rows of up to 1024 columns, element i at row i / (16 * columns), column
// (i / 16) % columns, channel i % 16, which in the NPU's feature layout is byte i again; the tail of the last row is filled with the zero points.
//
// Thread-safe: runs of different convolutions go on side by side (on different cores when they are free); runs of one convolution take turns, since it owns
// one set of buffers.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnCompiler.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnDevice.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::rknn {

class RknnNpu final : public INeuralProcessingUnit {
 public:
  static constexpr uint32_t kMaxKept = 256;
  static constexpr uint32_t kBreakAfter = 3;            // job failures in a row before the hardware path is given up
  static constexpr uint64_t kJobWaitUs = 5'000'000;     // far beyond the device's own job timeout: a wait that runs out means the device is stuck

  // `fallback` (may be null) is asked for what the NPU does not do; it must outlive this object. The device must be started and outlive it too.
  RknnNpu(RknnDevice& device, allocators::IAllocator& allocator, INeuralProcessingUnit* fallback = nullptr) : device_(device), allocator_(allocator), fallback_(fallback) {}
  ~RknnNpu() { shutdown(); }
  // The unit asked for what the NPU does not do. Set it before the first convolution is kept.
  void set_fallback(INeuralProcessingUnit* fallback) override { fallback_ = fallback; }
  RknnNpu(const RknnNpu&) = delete;
  RknnNpu& operator=(const RknnNpu&) = delete;

  // --- IHardware
  const char* name() const override { return "Rockchip RKNN NPU"; }
  bool initialize() override { return device_.started(); }
  // Drops every kept convolution and the addition's buffers (before the device stops).
  void shutdown() override;

  // --- INeuralProcessingUnit
  uint32_t compute_units() const override { return device_.working_cores(); }
  uint64_t memory_bytes() const override { return 0; }
  bool computes_in_hardware() const override { return false; }
  uint64_t busy_us() const override { return device_.busy_us(); }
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
  bool multiply_matrix(MatrixId matrix, ArrayView<const int8_t> vectors, uint32_t count) override { return fallback_ && fallback_->multiply_matrix(matrix, vectors, count); }
  bool matrix_sums(uint32_t row, ArrayView<int32_t> out) const override { return fallback_ && fallback_->matrix_sums(row, out); }
  bool activate(ArrayView<float> data, NpuActivation kind) override { return fallback_ && fallback_->activate(data, kind); }
  bool softmax(ArrayView<float> data) override { return fallback_ && fallback_->softmax(data); }

  ConvolutionId keep_convolution(const NpuConvolution& convolution) override;
  bool run_convolution(ConvolutionId convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) override;
  void drop_convolution(ConvolutionId convolution) override;
  bool add_quantized(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out, NpuQuantization qout) override;
  bool quantized_in_hardware() const override { return !__atomic_load_n(&broken_, __ATOMIC_ACQUIRE) && device_.started() && device_.working_cores() != 0; }

  // --- what happened
  uint64_t hardware_runs() const { return __atomic_load_n(&hardware_runs_, __ATOMIC_RELAXED); }      // convolutions and additions the NPU computed
  uint64_t cpu_runs() const { return __atomic_load_n(&cpu_runs_, __ATOMIC_RELAXED); }                // ... the CPU computed (refused by the compiler, or after a failure)
  uint64_t failed_jobs() const { return __atomic_load_n(&failed_jobs_, __ATOMIC_RELAXED); }          // runs whose job failed or timed out
  // Whether the kept convolution is one the NPU computes (false: the compiler refused it, and compile_error() of the last refusal says why).
  bool kept_in_hardware(ConvolutionId convolution);
  CompileError last_refusal() const { return last_refusal_; }

 private:
  struct Kept {
    explicit Kept(allocators::IAllocator& allocator) : weights(allocator), bias(allocator), pool_weights(allocator), plan(allocator), tasks(allocator) {}
    ConvolutionId id = 0;
    bool hardware = false;
    ConvolutionId fallback_id = 0;       // the fallback unit's number, when it keeps the convolution for the CPU path
    NpuConvolution description;          // (its views point into `weights` and `bias`)
    ByteBuffer weights;
    List<int32_t> bias;
    ByteBuffer pool_weights;             // the weights an average pool has as a depthwise convolution
    ConvolutionPlan plan;
    RknnBuffer input, output, weight_buffer, bias_buffer, lists;
    List<RknnTask> tasks;
    kernel::Mutex run_lock;              // one run at a time: the buffers are this convolution's
    uint32_t users = 0;                  // runs that hold the object (taken under table_lock_); drop waits for 0 before it destroys it
  };

  // Builds the hardware side of `kept`. False: not for the hardware (refusal, or no memory for the buffers); nothing is left allocated.
  [[nodiscard]] bool build_hardware(Kept& kept);
  void release_hardware(Kept& kept);
  [[nodiscard]] bool run_hardware(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
  [[nodiscard]] bool run_cpu(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
  // Submits one job, waiting for room in the queue; then waits for every job in `handles`. True if all finished well.
  [[nodiscard]] bool submit_job(const RknnJobDescription& job, RknnJobHandle* handle);
  [[nodiscard]] bool wait_jobs(ArrayView<const RknnJobHandle> handles);
  void note_result(bool hardware_ok);
  // The kept convolution, held until release(): drop_convolution() of another thread waits for the holders.
  Kept* acquire(ConvolutionId id);
  void release(Kept* kept) { __atomic_fetch_sub(&kept->users, 1u, __ATOMIC_RELEASE); }
  void await_unused(Kept& kept);
  [[nodiscard]] bool add_hardware(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out, NpuQuantization qout);

  RknnDevice& device_;
  allocators::IAllocator& allocator_;
  INeuralProcessingUnit* fallback_;
  kernel::Mutex table_lock_;                 // kept_ and next_id_
  UniquePointer<Kept> kept_[kMaxKept];
  ConvolutionId next_id_ = 1;
  kernel::Mutex add_lock_;                   // the addition's buffers
  RknnBuffer add_first_, add_second_, add_output_, add_list_;
  CompileError last_refusal_ = CompileError::None;
  bool broken_ = false;
  uint32_t failures_in_a_row_ = 0;
  uint64_t hardware_runs_ = 0, cpu_runs_ = 0, failed_jobs_ = 0;
};

// Adds the unit to a registry (RknnRegistration.cpp): compatible "rockchip,rk3588-rknn-core".
void register_rknn(driver::DriverRegistry& registry);

}  // namespace hardware::rknn
