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

// Host test board for the RKNN unit: a made-up RK3588 with its three NPU cores (tests/FakeRknnCore.hpp), their IOMMUs (tests/FakeRknnIommu.hpp, core 0's
// with two instances), the three shared interrupt lines, clocks, resets and power domains (tests/FakeResourceControl.hpp, wired to the core models), device
// memory, a virtual clock and the device tree of tests/FdtRk3588Npu.hpp. A test either hands services() to a DriverHost, so that the unit finds everything
// as on the machine, or builds an RknnDevice from device_config().
//
// How the models are tied together:
//  - A core model reaches memory through its IOMMU model. A page fault is delivered on the shared line when the register write that ran the task has
//    returned (the models lock themselves, so the IOMMU's interrupt cannot be raised from inside the core model): the PC window the driver is given is a
//    wrapper that does this. After finish_pending() of a held task, call deliver(core).
//  - A power domain going off cuts the core model's power; its clocks are aclk, hclk and pclk together; srst_a and srst_h asserted and then released are
//    one reset pulse. Releasing only one of them while the other was asserted too, or asserting only one, is counted in reset_mistakes.
#pragma once
#include <math.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <random>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeResourceControl.hpp"
#include "FakeRknnCore.hpp"
#include "FakeRknnIommu.hpp"
#include "FdtRk3588Npu.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnCompiler.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnLayout.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnNpu.hpp"
#include "ObjectContainer/List.hpp"

namespace drivertest {

class FakeRknnBoard {
 public:
  static constexpr uint32_t kCores = 3;

  explicit FakeRknnBoard(uint32_t enabled_cores = 7) : resources(log), bus(arena), blob_(Rk3588NpuTree::build(enabled_cores)), spaces_(*this) {
    built = bus.build(ConstByteView(blob_.data(), blob_.size()));
    for (uint32_t c = 0; c < kCores; ++c) {
      node[c] = bus.find_compatible("rockchip,rk3588-rknn-core", c);
      line[c] = node[c] && node[c]->interrupt_count ? node[c]->interrupts[0].number : 0;
      iommu[c] = std::make_unique<FakeRknnIommu>("iommu" + std::to_string(c), c == 0 ? 2u : 1u, arena);   // (no line of its own: see deliver())
      core[c] = std::make_unique<FakeRknnCore>(
          "core" + std::to_string(c), c,
          [this, c](uint32_t iova, uint32_t bytes, bool write) {
            uint8_t* memory = iommu[c]->translate(iova, bytes, write);
            if (!memory) fault_pending_[c].store(true);
            return memory;
          },
          &lines, line[c]);
      core[c]->set_powered(false);
      core[c]->set_clocks(false);
      iommu[c]->dead = true;
      pc_[c] = std::make_unique<PcWindow>(*this, c);
    }
    resources.observer = [this](const char* call, const FakeResourceControl::Device& device, const std::string& resource) { resource_changed(call, device, resource); };
  }

  EventLog log;                 // the resource calls, in order
  DmaArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeResourceControl resources;
  hardware::driver::FdtPlatformBus bus;
  bool built = false;
  const hardware::driver::PlatformDevice* node[kCores] = {};
  uint32_t line[kCores] = {};
  std::unique_ptr<FakeRknnIommu> iommu[kCores];
  std::unique_ptr<FakeRknnCore> core[kCores];
  std::atomic<uint32_t> reset_mistakes{0};
  // Core c's IOMMU answers nothing even with its clocks on (FakeRknnIommu::dead follows the clocks otherwise). Set while the core is off.
  std::atomic<bool> iommu_broken[kCores] = {};

  // What a DriverHost is given. (`platform` is set by DriverHost::start_platform_devices.)
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces_;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    return s;
  }

  // The same description of the cores the unit's registration builds from the tree, for tests of RknnDevice by itself.
  hardware::rknn::RknnDevice::Config device_config(uint32_t cores = 7) {
    hardware::rknn::RknnDevice::Config config;
    config.allocator = &arena;
    config.time = &time;
    config.resources = &resources;
    config.interrupts = &lines;
    for (uint32_t c = 0; c < kCores; ++c) {
      if (!((cores >> c) & 1) || !node[c]) continue;
      hardware::rknn::RknnDevice::CoreSetup& setup = config.cores[config.core_count++];
      setup.core.pc = pc_[c].get();
      setup.core.cna = &core[c]->cna();
      setup.core.core = &core[c]->core();
      for (uint32_t i = 0; i < iommu[c]->instance_count(); ++i) setup.core.iommu[i] = &iommu[c]->instance(i);
      setup.core.iommu_count = iommu[c]->instance_count();
      setup.core.device = node[c];
      setup.core.index = c;
      setup.has_interrupt = true;
      setup.interrupt = line[c];
    }
    return config;
  }

  // Raises the core's line if its IOMMU has an interrupt pending (a fault from a task that was finished by hand, an injected bus error).
  void deliver(uint32_t c) {
    fault_pending_[c].store(false);
    bool pending = false;
    for (uint32_t i = 0; i < iommu[c]->instance_count(); ++i) pending |= (iommu[c]->raw_interrupts(i) & iommu[c]->interrupt_mask(i)) != 0;
    if (pending) lines.raise(line[c]);
  }

  // Violations of every model, and what the board itself saw.
  uint64_t violations() const {
    uint64_t n = reset_mistakes.load();
    for (uint32_t c = 0; c < kCores; ++c) n += core[c]->violations().size() + iommu[c]->violations().size();
    return n;
  }
  void dump_violations() const {
    for (uint32_t c = 0; c < kCores; ++c) {
      core[c]->dump_violations();
      for (const std::string& v : iommu[c]->violations()) printf("  iommu%u: %s\n", c, v.c_str());
    }
    if (reset_mistakes.load()) printf("  board: %u reset lines not pulsed together\n", reset_mistakes.load());
  }
  void clear_violations() {
    for (uint32_t c = 0; c < kCores; ++c) core[c]->clear_violations();
    reset_mistakes.store(0);
  }

 private:
  // The PC window as the driver sees it: the model's, with the IOMMU's fault interrupt delivered after the write that caused it.
  class PcWindow final : public hardware::driver::IRegisterSpace {
   public:
    PcWindow(FakeRknnBoard& board, uint32_t c) : board_(board), core_(c) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override { return board_.core[core_]->pc().read(offset, bytes); }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      board_.core[core_]->pc().write(offset, bytes, value);
      if (board_.fault_pending_[core_].exchange(false)) board_.deliver(core_);
    }
    uint64_t length() const override { return board_.core[core_]->pc().length(); }

   private:
    FakeRknnBoard& board_;
    uint32_t core_;
  };

  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeRknnBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      for (uint32_t c = 0; c < kCores; ++c) {
        const uint64_t base = Rk3588NpuTree::kCoreBase[c];
        if (physical == base) return board_.pc_[c].get();
        if (physical == base + 0x1000) return &board_.core[c]->cna();
        if (physical == base + 0x3000) return &board_.core[c]->core();
        if (c == 0 && physical == base + 0x9000) return &board_.iommu[c]->instance(0);
        if (physical == base + 0xA000) return &board_.iommu[c]->instance(c == 0 ? 1 : 0);
      }
      return nullptr;
    }

   private:
    FakeRknnBoard& board_;
  };

  void resource_changed(const char* call_name, const FakeResourceControl::Device& device, const std::string& resource) {
    if (!device.is_compatible("rockchip,rk3588-rknn-core") || device.compatible_index >= kCores) return;
    const uint32_t c = device.compatible_index;
    const std::string call = call_name;
    Wiring& w = wiring_[c];
    if (call == "power_on") ++w.domain;
    else if (call == "power_off") --w.domain;
    else if (call == "clock_enable" || call == "clock_disable") {
      const int change = call == "clock_enable" ? 1 : -1;
      if (resource == "aclk") w.aclk += change;
      else if (resource == "hclk") w.hclk += change;
      else if (resource == "pclk") w.pclk += change;
    } else if (call == "reset_assert") {
      (resource == "srst_a" ? w.reset_a : w.reset_h) = true;
    } else if (call == "reset_release") {
      bool& mine = resource == "srst_a" ? w.reset_a : w.reset_h;
      bool& other = resource == "srst_a" ? w.reset_h : w.reset_a;
      if (mine) {
        mine = false;
        if (other) {
          w.pulse_open = true;          // the second release ends the pulse
        } else if (w.pulse_open) {
          w.pulse_open = false;
          core[c]->pulse_reset();
        } else {
          ++reset_mistakes;             // one line alone
        }
      }
    }
    const bool on = w.domain > 0, clocks = on && w.aclk > 0 && w.hclk > 0 && w.pclk > 0;
    core[c]->set_powered(on);
    core[c]->set_clocks(clocks);
    iommu[c]->dead = !clocks || iommu_broken[c].load();
  }

  struct Wiring {
    int domain = 0, aclk = 0, hclk = 0, pclk = 0;
    bool reset_a = false, reset_h = false, pulse_open = false;
  };

  std::vector<uint8_t> blob_;
  Spaces spaces_;
  std::unique_ptr<PcWindow> pc_[kCores];
  std::atomic<bool> fault_pending_[kCores] = {};
  Wiring wiring_[kCores];
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// What the unit's tests share: convolutions with made-up weights and their expected results, a job built by hand, and a CPU unit that counts its calls.

inline uint32_t rknn_float_bits(float value) {
  uint32_t bits = 0;
  memcpy(&bits, &value, sizeof bits);
  return bits;
}

struct RknnCase {
  std::string name;
  hardware::NpuConvolution c;
  std::vector<uint8_t> weights;
  std::vector<int32_t> bias;
  std::vector<uint8_t> input, expected;   // expected: hardware::quantized::convolve()
  bool valid = false;

  ArrayView<const uint8_t> input_view() const { return ArrayView<const uint8_t>(input.data(), input.size()); }
};

// A convolution of the given shape with pseudo-random weights, bias, zero points and input, and scales that spread the results over the output range.
inline RknnCase make_rknn_case(const std::string& name, hardware::NpuConvolutionKind kind, uint32_t ih, uint32_t iw, uint32_t ic, uint32_t oc, uint32_t kh, uint32_t kw,
                               uint32_t stride_y, uint32_t stride_x, uint32_t pad_top, uint32_t pad_bottom, uint32_t pad_left, uint32_t pad_right, uint32_t seed) {
  using hardware::NpuConvolutionKind;
  RknnCase k;
  k.name = name;
  std::mt19937 random(seed);
  auto byte = [&random] { return static_cast<uint8_t>(random() & 0xFF); };
  hardware::NpuConvolution& c = k.c;
  c.kind = kind;
  c.input_height = ih, c.input_width = iw, c.input_channels = ic;
  c.kernel_height = kh, c.kernel_width = kw;
  c.stride_y = stride_y, c.stride_x = stride_x;
  c.pad_top = pad_top, c.pad_bottom = pad_bottom, c.pad_left = pad_left, c.pad_right = pad_right;
  c.output_height = (ih + pad_top + pad_bottom - kh) / stride_y + 1;
  c.output_width = (iw + pad_left + pad_right - kw) / stride_x + 1;
  c.output_channels = kind == NpuConvolutionKind::Standard ? oc : ic;
  const float input_scale = 0.02f, weight_scale = 0.005f;
  c.input = {rknn_float_bits(input_scale), static_cast<uint8_t>(100 + random() % 56)};
  if (kind == NpuConvolutionKind::AveragePool) {
    c.output = {rknn_float_bits(input_scale * 0.9f), static_cast<uint8_t>(100 + random() % 56)};
  } else {
    const uint32_t products = kh * kw * (kind == NpuConvolutionKind::Standard ? ic : 1);
    k.weights.resize(uint64_t{kh} * kw * ic * (kind == NpuConvolutionKind::Standard ? oc : 1));
    for (uint8_t& w : k.weights) w = byte();
    k.bias.resize(c.output_channels);
    for (int32_t& b : k.bias) b = static_cast<int32_t>(random() % 4001) - 2000;
    c.weights_quantization = {rknn_float_bits(weight_scale), static_cast<uint8_t>(110 + random() % 36)};
    // A sum of `products` products of two centred bytes has a spread of about 5400 * sqrt(products); the output gets about 40 steps of it.
    const float multiplier = 40.0f / (5400.0f * sqrtf(static_cast<float>(products)));
    c.output = {rknn_float_bits(input_scale * weight_scale / multiplier), static_cast<uint8_t>(100 + random() % 56)};
    c.weights = ArrayView<const uint8_t>(k.weights.data(), k.weights.size());
    c.bias = ArrayView<const int32_t>(k.bias.data(), k.bias.size());
  }
  k.valid = hardware::quantized::convolution_valid(c);
  if (!k.valid) return k;
  k.input.resize(hardware::quantized::input_bytes(c));
  for (uint8_t& b : k.input) b = byte();
  k.expected.resize(hardware::quantized::output_bytes(c));
  k.valid = hardware::quantized::convolve(c, k.input_view(), ArrayView<uint8_t>(k.expected.data(), k.expected.size()));
  return k;
}

// The largest difference between two results, in output steps (256: the sizes differ).
inline uint32_t rknn_difference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  if (a.size() != b.size()) return 256;
  uint32_t most = 0;
  for (uint64_t i = 0; i < a.size(); ++i) {
    const uint32_t d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
    most = d > most ? d : most;
  }
  return most;
}

// One convolution task as a job built by hand on an RknnDevice (what RknnNpu does for a kept convolution), for tests of the device by itself.
struct RknnHandJob {
  explicit RknnHandJob(allocators::IAllocator& allocator) : plan(allocator), words(allocator) {}
  RknnCase test;
  hardware::rknn::ConvolutionPlan plan;
  List<uint64_t> words;
  hardware::rknn::RknnBuffer input, output, weights, bias, list;

  [[nodiscard]] bool build(hardware::rknn::RknnDevice& device, uint32_t seed) {
    using namespace hardware::rknn;
    test = make_rknn_case("hand", hardware::NpuConvolutionKind::Standard, 4, 4, 16, 16, 1, 1, 1, 1, 0, 0, 0, 0, seed);
    if (!test.valid) return false;
    const hardware::NpuConvolution& c = test.c;
    ConvolutionSpec spec;
    spec.input = TensorInfo{c.input_height, c.input_width, c.input_channels, c.input.zero_point, c.input.scale_bits};
    spec.output = TensorInfo{c.output_height, c.output_width, c.output_channels, c.output.zero_point, c.output.scale_bits};
    spec.kernel_height = spec.kernel_width = 1;
    spec.weights = c.weights;
    spec.weights_quantization = c.weights_quantization;
    spec.bias = c.bias;
    if (plan_convolution(spec, &plan) != CompileError::None || plan.tasks.count() != 1) return false;
    if (!device.create_buffer(plan.input_buffer_bytes, &input) || !device.create_buffer(plan.output_buffer_bytes, &output) ||
        !device.create_buffer(plan.weight_buffer_bytes, &weights) || !device.create_buffer(plan.bias_buffer_bytes, &bias) || !device.create_buffer(4096, &list))
      return false;
    uint64_t written = 0;
    if (fill_convolution_weights(plan, weights.view(), &written) != CompileError::None || fill_convolution_bias(plan, bias.view()) != CompileError::None) return false;
    if (!pack_convolution_input(plan, ConstByteView(test.input.data(), test.input.size()), input.view())) return false;
    if (emit_convolution_task(plan, 0, ConvolutionAddresses{input.iova, output.iova, weights.iova, bias.iova, 0}, words) != CompileError::None) return false;
    store();
    input.clean(), weights.clean(), bias.clean();
    return true;
  }
  // Writes `words` into the list buffer (again, after a test changed them).
  void store() {
    const ByteView bytes = list.view();
    for (uint64_t i = 0; i < words.count(); ++i)
      for (uint32_t b = 0; b < 8; ++b) bytes[i * 8 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
    list.clean();
  }
  hardware::rknn::RknnJobDescription job(int32_t core = -1) const {
    hardware::rknn::RknnJobDescription description;
    description.tasks[0] = hardware::rknn::RknnTask{list.iova, static_cast<uint32_t>(words.count())};
    description.task_count = 1;
    description.core = core;
    return description;
  }
  // The output buffer against the CPU's result, in output steps.
  uint32_t difference() const {
    std::vector<uint8_t> result(test.expected.size());
    output.invalidate();
    if (!hardware::rknn::unpack_feature(output.view(), test.c.output_height, test.c.output_width, test.c.output_channels, ByteView(result.data(), result.size()))) return 256;
    return rknn_difference(result, test.expected);
  }
  void clear_output() { output.view().fill(0); }
  void destroy(hardware::rknn::RknnDevice& device) {
    device.destroy_buffer(input), device.destroy_buffer(output), device.destroy_buffer(weights), device.destroy_buffer(bias), device.destroy_buffer(list);
  }
};

// The CPU's unit as the RKNN adapter sees it: computes with the reference and counts what it was asked.
class CountingCpuUnit final : public hardware::INeuralProcessingUnit {
 public:
  std::atomic<uint32_t> kept{0}, dropped{0}, runs{0}, additions{0}, matrix_calls{0};

  const char* name() const override { return "counting CPU unit"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t compute_units() const override { return 1; }
  uint64_t memory_bytes() const override { return 0; }
  bool matmul_i8(ArrayView<const int8_t>, ArrayView<const int8_t>, ArrayView<int32_t>, uint32_t, uint32_t, uint32_t) override { return ++matrix_calls, true; }
  bool matmul_f32(ArrayView<const float>, ArrayView<const float>, ArrayView<float>, uint32_t, uint32_t, uint32_t) override { return ++matrix_calls, true; }
  bool activate(ArrayView<float>, hardware::NpuActivation) override { return ++matrix_calls, true; }
  bool softmax(ArrayView<float>) override { return ++matrix_calls, true; }
  ConvolutionId keep_convolution(const hardware::NpuConvolution& convolution) override {
    std::lock_guard<std::mutex> guard(mutex_);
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
  ConvolutionId next_ = 1000;   // (far from the adapter's own numbers: a mix-up of the two shows)
};

}  // namespace drivertest
