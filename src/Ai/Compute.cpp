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

#include "Ai/Compute.hpp"

namespace ai {

namespace {
constexpr uint32_t kMaxThreads = 16;      // (the memory, not the cores, is what more of them would wait for)
}

void ComputeDevice::close() {
  device_ = nullptr;
  gpu_.reset(), npu_.reset(), cpu_.reset(), pool_.reset();
}

bool ComputeDevice::open(const ComputeHardware& hardware, DeviceKind first) {
  close();
  host_memory_ = hardware.free_memory / 2;
  if (first <= DeviceKind::TensorUnit && hardware.tensor_unit) {
    device_ = hardware.tensor_unit;
    return true;
  }
  // One core is left to everything else: the desktop must stay quick while the model writes.
  const uint32_t threads = hardware.processors <= 2 ? 1 : hardware.processors - 1 < kMaxThreads ? hardware.processors - 1 : kMaxThreads;
  const uint64_t memory = hardware.free_memory / 4 * 3;
  if (first <= DeviceKind::NeuralUnit && hardware.neural_unit && hardware.neural_unit->computes_in_hardware()) {
    pool_ = UniquePointer<WorkerPool>::make(allocator_, allocator_, threads, hardware.enable_wide);
    if (pool_) npu_ = UniquePointer<NpuTensorDevice>::make(allocator_, allocator_, *pool_, memory, *hardware.neural_unit, hardware.neural_unit_name);
    device_ = npu_.get();
    if (device_) return true;
    pool_.reset();
  }
  if (first <= DeviceKind::Graphics && hardware.graphics && GpuTensorDevice::usable(*hardware.graphics)) {
    gpu_ = UniquePointer<GpuTensorDevice>::make(allocator_, allocator_, *hardware.graphics, hardware.graphics_memory);
    if (gpu_ && gpu_->self_test()) {
      device_ = gpu_.get();
      return true;
    }
    gpu_.reset();
  }
  pool_ = UniquePointer<WorkerPool>::make(allocator_, allocator_, threads, hardware.enable_wide);
  if (pool_) cpu_ = UniquePointer<CpuTensorDevice>::make(allocator_, allocator_, *pool_, memory);
  device_ = cpu_.get();
  return device_ != nullptr;
}

}  // namespace ai
