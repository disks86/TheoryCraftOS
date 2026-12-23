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

// Host tests only: the unit EthosUNpu is put in front of (the CPU's, contract 4.6), computing through hardware::quantized and counting what it is
// asked, so a test sees which calls were passed on.
#pragma once
#include <stdint.h>
#include <atomic>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace drivertest {

class FakeEthosUCpuUnit final : public hardware::INeuralProcessingUnit {
 public:
  std::atomic<uint32_t> kept{0}, dropped{0}, runs{0}, additions{0}, matrix_calls{0}, float_calls{0};
  bool refuse_keep = false;   // keep_convolution answers 0 (the reference itself must then compute)

  const char* name() const override { return "counting CPU unit"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t compute_units() const override { return 1; }
  uint64_t memory_bytes() const override { return 0; }
  bool matmul_i8(ArrayView<const int8_t>, ArrayView<const int8_t>, ArrayView<int32_t>, uint32_t, uint32_t, uint32_t) override { return ++matrix_calls, true; }
  bool matmul_f32(ArrayView<const float>, ArrayView<const float>, ArrayView<float>, uint32_t, uint32_t, uint32_t) override { return ++matrix_calls, true; }
  MatrixId keep_matrix(ArrayView<const int8_t>, uint32_t, uint32_t) override { return ++matrix_calls, 77; }
  void drop_matrix(MatrixId) override { ++matrix_calls; }
  bool multiply_matrix(MatrixId, ArrayView<const int8_t>, uint32_t) override { return ++matrix_calls, true; }
  bool matrix_sums(uint32_t, ArrayView<int32_t>) const override { return true; }
  bool activate(ArrayView<float>, hardware::NpuActivation) override { return ++float_calls, true; }
  bool softmax(ArrayView<float>) override { return ++float_calls, true; }

  ConvolutionId keep_convolution(const hardware::NpuConvolution& convolution) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (refuse_keep) return 0;
    ++kept;
    const ConvolutionId id = next_++;
    Entry& entry = entries_[id];
    entry.c = convolution;
    entry.weights.assign(convolution.weights.begin(), convolution.weights.end());
    entry.bias.assign(convolution.bias.begin(), convolution.bias.end());
    entry.c.weights = ArrayView<const uint8_t>(entry.weights.data(), entry.weights.size());
    entry.c.bias = ArrayView<const int32_t>(entry.bias.data(), entry.bias.size());
    return id;
  }
  bool run_convolution(ConvolutionId id, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) override {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = entries_.find(id);
    if (found == entries_.end()) return false;
    ++runs;
    return hardware::quantized::convolve(found->second.c, input, output);
  }
  void drop_convolution(ConvolutionId id) override {
    std::lock_guard<std::mutex> guard(mutex_);
    dropped += static_cast<uint32_t>(entries_.erase(id));
  }
  bool add_quantized(ArrayView<const uint8_t> a, hardware::NpuQuantization qa, ArrayView<const uint8_t> b, hardware::NpuQuantization qb, ArrayView<uint8_t> out,
                     hardware::NpuQuantization qout) override {
    ++additions;
    return hardware::quantized::add(a, qa, b, qb, out, qout);
  }
  uint64_t live() {
    std::lock_guard<std::mutex> guard(mutex_);
    return entries_.size();
  }

 private:
  struct Entry {
    hardware::NpuConvolution c;
    std::vector<uint8_t> weights;
    std::vector<int32_t> bias;
  };
  std::mutex mutex_;
  std::map<ConvolutionId, Entry> entries_;
  ConvolutionId next_ = 5000;   // (far from the adapter's own numbers: a mix-up of the two shows)
};

}  // namespace drivertest
