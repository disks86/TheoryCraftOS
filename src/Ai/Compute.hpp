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

// Chooses what the assistant computes with: a tensor unit if the machine has one, else a neural unit, else a GPU, and the CPU only where there is none of these
// (or the model cannot be run on them).
#pragma once
#include "Ai/CpuTensorDevice.hpp"
#include "Ai/GpuTensorDevice.hpp"
#include "Ai/NpuTensorDevice.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

// What the machine has. Everything in it must outlive its use.
struct ComputeHardware {
  ITensorDevice* tensor_unit = nullptr;                          // a driver for a tensor unit brings its own device
  hardware::INeuralProcessingUnit* neural_unit = nullptr;
  StringView neural_unit_name = "Neural processor";
  graphics::IGraphicsDevice* graphics = nullptr;
  uint64_t graphics_memory = 0;                                  // bytes of the GPU's memory the assistant may take
  uint32_t processors = 1;                                       // cores
  bool (*enable_wide)() = nullptr;                               // see WorkerPool
  uint64_t free_memory = 0;                                      // bytes of RAM nobody uses
};

class ComputeDevice {
 public:
  explicit ComputeDevice(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ComputeDevice(const ComputeDevice&) = delete;
  ComputeDevice& operator=(const ComputeDevice&) = delete;

  // Opens the first kind of device from `first` on that the machine has and that works. False: not even the CPU (no memory).
  [[nodiscard]] bool open(const ComputeHardware& hardware, DeviceKind first);
  // Frees what open() made. Nothing may use the device any more.
  void close();
  ITensorDevice* device() const { return device_; }
  // How much RAM copies of weights may take that do not fit on the device.
  uint64_t host_memory() const { return host_memory_; }

 private:
  allocators::IAllocator& allocator_;
  UniquePointer<WorkerPool> pool_;
  UniquePointer<CpuTensorDevice> cpu_;
  UniquePointer<NpuTensorDevice> npu_;
  UniquePointer<GpuTensorDevice> gpu_;
  ITensorDevice* device_ = nullptr;
  uint64_t host_memory_ = 0;
};

}  // namespace ai
