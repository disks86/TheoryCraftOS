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

// The Cloud AI 100 as an INeuralProcessingUnit (checklist item I2; gap G-NPU in docs/Hardware/Status/Qualcomm/CloudAi100.md).
//
// What the card can serve through this interface: nothing in hardware. The card computes only networks compiled ahead of time by Qualcomm's
// compiler into a QPC (Hexagon V68 programs for the NSPs with their HMX/HVX code, the metadata of CloudAi100.Metadata.md and the constants);
// the host loads such a network (NNC LOAD_ELF, LOAD_CONSTANTS, ACTIVATE: QcomAicCommands), feeds its buffers through the DMA Bridge
// (QcomAicDataPath, with the slices metadata_slices() builds) and reads the results. The interface asks for single operations described at
// run time (an 8-bit matrix product, a quantized convolution, an addition, an activation), and turning one of those into an NSP program
// needs that compiler, which this system does not have and cannot run in the kernel. So computes_in_hardware() and quantized_in_hardware()
// are false, every operation goes to the fallback unit the system gives (the CPU's), and without one every operation is refused (false or 0),
// never faked. Compiled networks are run through the device object's services, not through this interface.
//
// What the adapter does tell is true of the card: its NSP count (compute_units) and its DDR (memory_bytes), read with one NNC STATUS
// (host_api_resource_info_t in host_api_info_data_t, DDR in KiB) when the card comes ONLINE (refresh(), called by the driver instance after
// start() and resume()), and the firmware, serial number and protocol versions in describe(). Before a refresh, or after one that failed,
// both counts are 0.
//
// Threads: refresh() and forget() run on the instance's thread (start, resume, suspend, stop); the counts are atomics and the facts for
// describe() are guarded by a mutex (copied out, never held across a call), so the accessors may be called from any thread. The fallback is set once, before the unit is used.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicManage.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::qcom_aic {

class QcomAicDevice;

// The facts STATUS gives that the properties window shows.
struct QcomAicNpuFacts {
  bool known = false;
  NncVersion firmware, nsp_firmware;
  char serial[sizeof(NncDeviceInfo::serial)] = {};
  char board_serial[sizeof(NncDeviceInfo::board_serial)] = {};
  char image_variant[sizeof(NncDeviceInfo::image_variant)] = {};
  uint16_t metadata_major = 0, metadata_minor = 0, nnc_major = 0, nnc_minor = 0;
  uint32_t nsps = 0, nsps_free = 0;
  uint64_t ddr_bytes = 0, ddr_free_bytes = 0;
  uint8_t loaded_networks = 0, active_networks = 0;
};

class QcomAicNpu final : public INeuralProcessingUnit {
 public:
  // The STATUS info_type the adapter asks for (G-STATUSINFO: no source lists the values; 0 is what Mesa's use corresponds to).
  static constexpr uint8_t kStatusInfoType = 0;

  // `device` must outlive the adapter (the driver instance owns both).
  QcomAicNpu(const char* name, QcomAicDevice& device, driver::ITimeSource& time, allocators::IAllocator& allocator)
      : name_(name), device_(device), time_(time), allocator_(allocator) {}
  QcomAicNpu(const QcomAicNpu&) = delete;
  QcomAicNpu& operator=(const QcomAicNpu&) = delete;

  // One STATUS through a client of its own (opened and closed here): the NSP count, the DDR and the facts. Not Ok leaves everything at 0
  // (NoDevice while the device has no card: not started, or not ONLINE).
  [[nodiscard]] CommandStatus refresh();
  // Back to "nothing known" (the card went away: stop, suspend, a failed boot).
  void forget();
  QcomAicNpuFacts facts() const;
  uint32_t refreshes() const { return __atomic_load_n(&refreshes_, __ATOMIC_ACQUIRE); }

  // IHardware
  const char* name() const override { return name_; }
  bool initialize() override { return compute_units() != 0; }
  void shutdown() override {}
  void describe(IPropertySink& sink) const override;

  // INeuralProcessingUnit
  uint32_t compute_units() const override { return __atomic_load_n(&nsps_, __ATOMIC_ACQUIRE); }
  uint64_t memory_bytes() const override { return __atomic_load_n(&ddr_bytes_, __ATOMIC_ACQUIRE); }
  bool computes_in_hardware() const override { return false; }
  bool quantized_in_hardware() const override { return false; }
  void set_fallback(INeuralProcessingUnit* fallback) override { fallback_ = fallback; }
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
  ConvolutionId keep_convolution(const NpuConvolution& convolution) override { return fallback_ ? fallback_->keep_convolution(convolution) : 0; }
  bool run_convolution(ConvolutionId convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) override {
    return fallback_ && fallback_->run_convolution(convolution, input, output);
  }
  void drop_convolution(ConvolutionId convolution) override {
    if (fallback_) fallback_->drop_convolution(convolution);
  }
  bool add_quantized(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out,
                     NpuQuantization qout) override {
    return fallback_ && fallback_->add_quantized(a, qa, b, qb, out, qout);
  }
  bool activate(ArrayView<float> data, NpuActivation kind) override { return fallback_ && fallback_->activate(data, kind); }
  bool softmax(ArrayView<float> data) override { return fallback_ && fallback_->softmax(data); }

 private:
  const char* name_;
  QcomAicDevice& device_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  INeuralProcessingUnit* fallback_ = nullptr;
  uint32_t nsps_ = 0;       // atomic
  uint64_t ddr_bytes_ = 0;  // atomic
  uint32_t refreshes_ = 0;  // atomic: STATUS answers taken
  mutable kernel::Mutex facts_mutex_;
  QcomAicNpuFacts facts_;   // under facts_mutex_
};

}  // namespace hardware::qcom_aic
