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


// Inference on a GPU, through compute shaders (GpuShaders.hpp) on any graphics device of the kernel that has them (IGraphicsDevice.hpp). Weights and working
// memory are buffers of the GPU's own memory; the operations are recorded and submitted a few hundred at a time.
#pragma once
#include <initializer_list>
#include "Ai/GpuShaders.hpp"
#include "Ai/ITensorDevice.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace ai {

class GpuTensorDevice final : public ITensorDevice {
 public:
  // `memory`: how much of the GPU's memory the buffers may take together. The graphics device must outlive this.
  GpuTensorDevice(allocators::IAllocator& allocator, graphics::IGraphicsDevice& device, uint64_t memory);
  ~GpuTensorDevice();
  GpuTensorDevice(const GpuTensorDevice&) = delete;
  GpuTensorDevice& operator=(const GpuTensorDevice&) = delete;

  // Whether a graphics device can be used: a GPU (not the CPU drawing in its place) with compute shaders.
  static bool usable(const graphics::IGraphicsDevice& device);
  // Compiles a shader and runs it: false if the GPU does not do what it should after all.
  [[nodiscard]] bool self_test();

  DeviceKind kind() const override { return DeviceKind::Graphics; }
  StringView name() const override { return device_.info().name; }
  uint64_t memory_bytes() const override { return memory_; }
  uint64_t used_bytes() const override;
  bool shares_memory() const override { return false; }
  uint64_t working_bytes(uint64_t scores_of_one, uint32_t batch) const override;

  BufferId create_buffer(uint64_t bytes, bool readable) override;
  void destroy_buffer(BufferId buffer) override;
  [[nodiscard]] bool write(BufferId buffer, uint64_t offset, ConstByteView bytes) override;
  [[nodiscard]] bool read(BufferId buffer, uint64_t offset, ByteView bytes) override;
  void begin() override;
  [[nodiscard]] bool finish() override;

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

 private:
  struct Buffer {
    graphics::IBuffer* buffer = nullptr;
    uint64_t bytes = 0;
    bool readable = false;
  };
  struct Pipeline {
    graphics::IShaderModule* module = nullptr;
    graphics::IPipeline* pipeline = nullptr;
    uint32_t group = 64;
    bool tried = false;
  };
  // The shaders: Multiply for each weight type, for one input and for several; then the others.
  static constexpr uint32_t kWeightTypes = 31, kPipelines = kWeightTypes * 2 + static_cast<uint32_t>(GpuShader::kCount);

  Pipeline* pipeline(GpuShader shader, TensorType type = TensorType::F32, uint32_t tokens = 1);
  // Records one dispatch of `x` by `y` groups. The buffers are bound whole, in order; `constants` is a multiple of four numbers.
  void run(Pipeline* p, std::initializer_list<BufferId> buffers, std::initializer_list<uint32_t> constants, uint32_t x, uint32_t y = 1);
  bool flush();
  bool has(Floats f, uint64_t count);      // whether these floats are in their buffer; if not, the operations have failed
  Buffer held(BufferId buffer);
  bool ensure_scores(uint64_t bytes);
  void fail() { failed_ = true; }

  allocators::IAllocator& allocator_;
  graphics::IGraphicsDevice& device_;
  graphics::ICommandBuffer* commands_ = nullptr;
  mutable kernel::Mutex lock_;      // of buffers_ and used_: the loader writes to buffers while another thread computes
  List<Buffer> buffers_;
  Pipeline pipelines_[kPipelines];
  BufferId iq_steps_ = 0;      // the tables of the IQ1 .. IQ3 types, once there are such weights
  BufferId scores_ = 0;
  uint64_t scores_bytes_ = 0;
  uint64_t memory_, used_ = 0;
  uint64_t work_ = 0;             // bytes of weights read by what is recorded
  uint32_t recorded_ = 0;
  bool open_ = false, failed_ = false;
};

}  // namespace ai
