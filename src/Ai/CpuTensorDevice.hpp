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

// Inference on the CPU: the fallback where the machine has no accelerator, and what the others are tested against.
#pragma once
#include "Ai/ITensorDevice.hpp"
#include "Ai/WorkerPool.hpp"
#include "ObjectContainer/List.hpp"

namespace ai {

// (NpuTensorDevice.hpp derives from it.)
class CpuTensorDevice : public ITensorDevice {
 public:
  // `memory` is how much RAM the buffers may take together. The pool must outlive this.
  CpuTensorDevice(allocators::IAllocator& allocator, WorkerPool& pool, uint64_t memory);
  ~CpuTensorDevice();
  CpuTensorDevice(const CpuTensorDevice&) = delete;
  CpuTensorDevice& operator=(const CpuTensorDevice&) = delete;

  DeviceKind kind() const override { return DeviceKind::Processor; }
  StringView name() const override { return "CPU"; }
  uint64_t memory_bytes() const override { return memory_; }
  uint64_t used_bytes() const override { return used_; }
  bool shares_memory() const override { return true; }

  BufferId create_buffer(uint64_t bytes, bool readable) override;
  void destroy_buffer(BufferId buffer) override;
  [[nodiscard]] bool write(BufferId buffer, uint64_t offset, ConstByteView bytes) override;
  [[nodiscard]] bool read(BufferId buffer, uint64_t offset, ByteView bytes) override;
  void begin() override { failed_ = false; }
  [[nodiscard]] bool finish() override { return !failed_; }

  void multiply(const Weights& w, Floats x, Floats y, uint32_t count) override;
  void normalize(Floats weight, Floats x, Floats y, uint32_t width, uint32_t count, float epsilon) override;
  void center(Floats x, Floats y, uint32_t width, uint32_t count) override;
  void add(Floats a, float a_scale, Floats b, float b_scale, Floats y, uint32_t n) override;
  void add_to_each(Floats bias, Floats x, uint32_t width, uint32_t count) override;
  void gate(Activation activation, Floats gate, Floats up, Floats y, uint32_t n) override;
  void rotate(Floats x, Floats turns, uint32_t heads, uint32_t width, uint32_t count, bool neighbours) override;
  void store_keys(const AttentionLayout& a, Floats keys, Floats values, uint32_t past, uint32_t count) override;
  void attend(const AttentionLayout& a, Floats queries, Floats y, uint32_t past, uint32_t count, uint32_t window, float scale, bool together) override;
  void gather(Floats x, Floats index, Floats y, uint32_t width, uint32_t count) override;
  void scatter_add(Floats x, Floats index, Floats scale, Floats y, uint32_t width, uint32_t count) override;

 protected:
  // The n elements of a buffer's memory an operation names; empty (and the operation failed) if they are not all in it.
  template <class T>
  ArrayView<T> view(BufferId buffer, uint64_t offset, uint64_t n) {
    const ByteView all = buffer && buffer <= buffers_.count() ? buffers_[buffer - 1] : ByteView();
    ByteView part;
    ArrayView<T> result;
    if (n > all.size() || !all.try_subview(offset, n * sizeof(T), &part) || !part.try_cast(&result) || result.empty()) [[unlikely]] failed_ = true;
    return result;
  }
  ArrayView<float> floats(Floats f, uint64_t n) { return view<float>(f.buffer, f.offset, n); }

  allocators::IAllocator& allocator_;
  WorkerPool& pool_;
  bool failed_ = false;

 private:
  List<ByteView> buffers_;
  ArrayView<int8_t> quantized_;      // multiply()'s inputs as integers, with their scales and sums behind them
  ArrayView<float> scales_, sums_, scores_;
  uint64_t memory_, used_ = 0;
};

}  // namespace ai
