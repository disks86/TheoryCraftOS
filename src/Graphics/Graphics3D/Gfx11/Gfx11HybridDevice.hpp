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

// The Strix Halo's Direct3D device: the CPU renderer, with the graphics engine drawing every draw it can do exactly (Gfx11DrawOffload). So it
// has every feature of the CPU renderer - depth and stencil, multisampling, every format and texture kind, queries, compute, geometry and
// tessellation - and a draw the engine cannot do is drawn by the CPU, in the same images, in its turn. To programs it is the Radeon (its name
// gives the adapter AMD's PCI numbers), not a software adapter.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/Gfx11/Gfx11DrawOffload.hpp"
#include "Graphics/Graphics3D/Software/SoftwareDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdImageHeap.hpp"

namespace graphics {

class Gfx11HybridDevice final : public IGraphicsDevice {
 public:
  static constexpr const char* kName = "AMD Radeon 8060S Graphics";

  // The images the engine can draw into or sample where they are go in its video memory (the rings' image heap, when there is one).
  Gfx11HybridDevice(allocators::IAllocator& allocator, hardware::AmdGfx11Rings& rings)
      : cpu_(allocator, nullptr), offload_(allocator, rings, rings.image_heap()) {
    cpu_.set_draw_offload(&offload_);
    cpu_.set_video_memory(rings.image_heap());
  }
  ~Gfx11HybridDevice() { cpu_.set_draw_offload(nullptr); }
  Gfx11HybridDevice(const Gfx11HybridDevice&) = delete;
  Gfx11HybridDevice& operator=(const Gfx11HybridDevice&) = delete;

  bool usable() const { return offload_.usable(); }
  // The screen present() shows images on (the APU's display: the firmware's framebuffer). Before the device is shared.
  void set_display(hardware::IGraphicsProcessingUnit* display) { cpu_.set_display(display); }
  Gfx11DrawOffload& offload() { return offload_; }
  uint64_t engine_draws() const { return cpu_.offloaded_draws(); }

  DeviceInfo info() const override {
    DeviceInfo i = cpu_.info();
    i.name = kName;
    i.kind = DeviceKind::Gpu;
    i.accelerated = true;
    return i;
  }
  uint32_t format_caps(Format format) const override { return cpu_.format_caps(format); }
  uint32_t max_image_dimension() const override { return cpu_.max_image_dimension(); }
  IBuffer* create_buffer(uint64_t size, uint32_t usage) override { return cpu_.create_buffer(size, usage); }
  void destroy_buffer(IBuffer* buffer) override { cpu_.destroy_buffer(buffer); }
  IImage* create_image(const ImageDesc& desc) override { return cpu_.create_image(desc); }
  void destroy_image(IImage* image) override { cpu_.destroy_image(image); }
  IShaderModule* create_shader_module(const ShaderModuleDesc& desc) override { return cpu_.create_shader_module(desc); }
  void destroy_shader_module(IShaderModule* module) override { cpu_.destroy_shader_module(module); }
  IPipeline* create_graphics_pipeline(const GraphicsPipelineDesc& desc) override { return cpu_.create_graphics_pipeline(desc); }
  IPipeline* create_compute_pipeline(const IShaderModule* shader) override { return cpu_.create_compute_pipeline(shader); }
  void destroy_pipeline(IPipeline* pipeline) override { cpu_.destroy_pipeline(pipeline); }
  ICommandBuffer* create_command_buffer() override { return cpu_.create_command_buffer(); }
  void destroy_command_buffer(ICommandBuffer* commands) override { cpu_.destroy_command_buffer(commands); }
  void interrupt_clock() override { cpu_.interrupt_clock(); }
  bool submit(ICommandBuffer* commands) override { return cpu_.submit(commands); }
  uint32_t last_submit_failure() const override { return cpu_.last_submit_failure(); }
  uint32_t take_deferred_submit_failure() override { return cpu_.take_deferred_submit_failure(); }
  bool submit_start(ICommandBuffer* commands) override { return cpu_.submit_start(commands); }
  bool submit_finish(ICommandBuffer* commands) override { return cpu_.submit_finish(commands); }
  bool present(IImage* image) override { return cpu_.present(image); }
  bool presents_alongside() const override { return cpu_.presents_alongside(); }
  bool buffers_in_place() const override { return cpu_.buffers_in_place(); }
  gpusched::IScheduler* scheduler() override { return cpu_.scheduler(); }
  gpusched::IHardwareQueues* hardware_queues() override { return cpu_.hardware_queues(); }
  void set_deferred_work_sink(gpusched::IDeferredWork* sink) override { cpu_.set_deferred_work_sink(sink); }
  bool submit_on_queue(uint32_t queue, ICommandBuffer* commands) override { return cpu_.submit_on_queue(queue, commands); }

 private:
  SoftwareDevice cpu_;
  Gfx11DrawOffload offload_;
};

}  // namespace graphics
