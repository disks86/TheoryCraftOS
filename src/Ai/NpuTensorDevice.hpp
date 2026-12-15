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

// Inference with a neural processing unit (INeuralProcessingUnit): it multiplies the matrices, in 8-bit integers, which is nearly all of the work; the CPU does
// the rest. The weights are brought into 8 bits the first time each matrix is used, and kept by the unit. For units that compute in hardware only. If the unit
// fails or has no room, the CPU does that work too.
#pragma once
#include "Ai/CpuTensorDevice.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"

namespace ai {

class NpuTensorDevice final : public CpuTensorDevice {
 public:
  // As for CpuTensorDevice; the unit must outlive this and be used by nothing else meanwhile.
  NpuTensorDevice(allocators::IAllocator& allocator, WorkerPool& pool, uint64_t memory, hardware::INeuralProcessingUnit& npu, StringView name)
      : CpuTensorDevice(allocator, pool, memory), npu_(npu), name_(name), prepared_(allocator), writes_(allocator) {}
  ~NpuTensorDevice();

  DeviceKind kind() const override { return DeviceKind::NeuralUnit; }
  StringView name() const override { return name_; }
  // (the weights are there twice: as they are in the file and as the unit takes them)
  uint64_t memory_bytes() const override { return CpuTensorDevice::memory_bytes() / 5 * 2; }

  void destroy_buffer(BufferId buffer) override;
  [[nodiscard]] bool write(BufferId buffer, uint64_t offset, ConstByteView bytes) override;
  void multiply(const Weights& w, Floats x, Floats y, uint32_t count) override;

 private:
  // A matrix in 8 bits, kept by the unit. It is cut into strips of kStrip columns, and each row has a scale for each strip: scales[row * strips + strip].
  static constexpr uint32_t kStrip = hardware::INeuralProcessingUnit::kStripColumns;
  struct Prepared {
    Weights weights;
    uint32_t writes = 0;        // writes_[buffer - 1] when it was made
    hardware::INeuralProcessingUnit::MatrixId matrix = 0;   // 0: the unit could not take it, and the CPU does this one
    ArrayView<float> scales;
  };
  const Prepared* prepare(const Weights& w);
  void forget(Prepared& p);
  uint32_t writes_of(BufferId buffer);

  hardware::INeuralProcessingUnit& npu_;
  StringView name_;
  List<Prepared> prepared_;
  kernel::Mutex lock_;          // of writes_ (a loader writes while another thread computes)
  List<uint32_t> writes_;       // how often each buffer was written
  ArrayView<int8_t> inputs_;
  ArrayView<float> input_scales_;   // [vector * strips + strip]
  ArrayView<int32_t> products_;
};

}  // namespace ai
