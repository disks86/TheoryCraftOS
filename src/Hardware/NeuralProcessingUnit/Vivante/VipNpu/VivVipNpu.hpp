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

// The VIP NPU behind the system's neural-unit interface (INeuralProcessingUnit): quantized 8-bit convolutions (standard, depthwise, average
// pooling) and additions run on the NN and TP engines through VivVipOperation (VivVipCompile) and the device (VivVipDevice); everything else
// goes to the unit set with set_fallback() (the CPU's).
//
// What the hardware path does not offer, and why:
//  - Kept matrices and matmul_i8 (computes_in_hardware() is false): those promise exact 32-bit sums, and the NN core's only output is its
//    requantised 8-bit image (VipNpu.md 11.3).
//  - A convolution the compiler refuses (VivVipCompile: kernel shapes, strides, sizes beyond the descriptor fields, scales the shift cannot
//    hold, chips without TP cores, the v8 12-core header, a VIP SRAM too small) is kept all the same and computed on the CPU under the
//    same id; last_refusal() says why.
//
// A result is the CPU reference's (hardware::quantized) or one output step away, as the interface allows. A run whose job fails (MMU
// fault, AXI error, hang, timeout) is computed again on the CPU, so a caller always gets a correct result; after kBreakAfter failures in
// a row the hardware path is given up (quantized_in_hardware() turns false).
//
// add_quantized() lays the flat views out as c planes of h rows of w columns (VivVipOperation::compile_addition: the addition is element
// by element, so any shape whose element count covers the views works): w = min(n, kAddWidth), c the fewest planes such that h stays
// within the 13-bit size fields (11.2), h = ceil(n / (w c)); the h w c - n elements past the end are filled with each operand's zero point
// and their results dropped. Above kAddMaxPlanes planes the addition is the CPU's. The compiled addition and its buffer are kept and
// reused while the shape and the quantizations stay the same.
//
// The owner tag of every buffer this class makes is the VivVipOperation it holds (VivVipDevice::owner_of), so that a fault report names
// the operation.
//
// Thread-safe: runs of different convolutions go on side by side (the GC core keeps several jobs on its ring); runs of one convolution
// take turns, since it owns one buffer; additions take turns for the same reason.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCompile.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::viv_vip {

class VivVipNpu final : public INeuralProcessingUnit {
 public:
  static constexpr uint32_t kMaxKept = 256;
  static constexpr uint32_t kBreakAfter = 3;               // job failures in a row before the hardware path is given up
  static constexpr uint64_t kJobWaitUs = kRunLimitUs;      // a run's wait; the GC core's hang check ends a stuck job long before
  static constexpr uint32_t kAddWidth = 1024;              // columns of an addition's planes
  static constexpr uint32_t kAddMaxRows = 8191;            // the 13-bit size fields (11.2)
  static constexpr uint32_t kAddMaxPlanes = 64;            // planes per operand (the 1x1 kernel has planes x 2 planes weights)

  // The device must be started and outlive this object; `fallback` (may be null) too.
  VivVipNpu(VivVipDevice& device, allocators::IAllocator& allocator, INeuralProcessingUnit* fallback = nullptr)
      : device_(device), allocator_(allocator), fallback_(fallback) {}
  ~VivVipNpu() { shutdown(); }
  VivVipNpu(const VivVipNpu&) = delete;
  VivVipNpu& operator=(const VivVipNpu&) = delete;
  void set_fallback(INeuralProcessingUnit* fallback) override { fallback_ = fallback; }

  // --- IHardware
  const char* name() const override { return "Vivante VIP NPU"; }
  bool initialize() override { return device_.started(); }
  // Drops every kept convolution and the addition (before the device stops).
  void shutdown() override;

  // --- INeuralProcessingUnit
  uint32_t compute_units() const override { return device_.chip().nn_cores; }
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
  bool quantized_in_hardware() const override { return !__atomic_load_n(&broken_, __ATOMIC_ACQUIRE) && device_.started(); }

  // --- what happened
  uint64_t hardware_runs() const { return __atomic_load_n(&hardware_runs_, __ATOMIC_RELAXED); }
  uint64_t cpu_runs() const { return __atomic_load_n(&cpu_runs_, __ATOMIC_RELAXED); }
  uint64_t failed_jobs() const { return __atomic_load_n(&failed_jobs_, __ATOMIC_RELAXED); }
  bool kept_in_hardware(ConvolutionId convolution);
  CompileError last_refusal() const { return static_cast<CompileError>(__atomic_load_n(&last_refusal_, __ATOMIC_RELAXED)); }
  // The report of the last run that failed on the device.
  VivVipJobReport last_failure();
  VivVipDevice& device() { return device_; }

  // The plane shape of an addition of `count` elements (see above). False: more than kAddMaxPlanes planes, or count 0.
  [[nodiscard]] static bool addition_shape(uint64_t count, uint32_t* height, uint32_t* width, uint32_t* planes);

 private:
  struct Kept {
    explicit Kept(allocators::IAllocator& allocator) : weights(allocator), bias(allocator), operation(allocator) {}
    ConvolutionId id = 0;
    bool hardware = false;
    ConvolutionId fallback_id = 0;
    NpuConvolution description;          // (its views point into `weights` and `bias`)
    ByteBuffer weights;
    List<int32_t> bias;
    VivVipOperation operation;
    VivVipBuffer buffer;
    kernel::Mutex run_lock;              // one run at a time: the buffer is this convolution's
    uint32_t users = 0;                  // runs that hold the object (taken under table_lock_)
  };
  struct Addition {
    explicit Addition(allocators::IAllocator& allocator) : operation(allocator) {}
    VivVipOperation operation;
    VivVipBuffer buffer;
    bool compiled = false;
    uint32_t height = 0, width = 0, planes = 0;
    NpuQuantization qa, qb, qout;
  };

  [[nodiscard]] bool build_hardware(Kept& kept);
  [[nodiscard]] bool run_hardware(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
  [[nodiscard]] bool run_cpu(Kept& kept, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
  [[nodiscard]] bool add_hardware(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb,
                                  ArrayView<uint8_t> out, NpuQuantization qout);
  void note_result(bool hardware_ok, const VivVipJobReport& report);
  void note_refusal(const VivVipOperation& operation, CompileError error);
  Kept* acquire(ConvolutionId id);
  void release(Kept* kept) { __atomic_fetch_sub(&kept->users, 1u, __ATOMIC_RELEASE); }
  void await_unused(Kept& kept);
  void discard(UniquePointer<Kept> kept);

  VivVipDevice& device_;
  allocators::IAllocator& allocator_;
  INeuralProcessingUnit* fallback_;
  kernel::Mutex table_lock_;             // kept_ and next_id_
  UniquePointer<Kept> kept_[kMaxKept];
  ConvolutionId next_id_ = 1;
  kernel::Mutex add_lock_;               // addition_
  UniquePointer<Addition> addition_;
  kernel::Mutex failure_lock_;           // last_failure_
  VivVipJobReport last_failure_;
  uint8_t last_refusal_ = 0;             // (a CompileError)
  bool broken_ = false;
  uint32_t failures_in_a_row_ = 0;
  uint64_t hardware_runs_ = 0, cpu_runs_ = 0, failed_jobs_ = 0;
};

// Adds the unit to a registry (VivVipRegistration.cpp): devicetree "vivante,gc" at a higher priority than the GC unit.
void register_viv_vip(driver::DriverRegistry& registry);

}  // namespace hardware::viv_vip
