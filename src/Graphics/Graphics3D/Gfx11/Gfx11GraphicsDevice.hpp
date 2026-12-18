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

// An IGraphicsDevice on the graphics engine of a graphics 11.5 APU (Strix Halo: Radeon 8050S / 8060S), built on AmdGfx11Rings::draw (a draw's
// data in the GPU's carve-out, its state and DRAW_INDEX_AUTO on the graphics ring, the targets read back after a fence). The TGSI shaders are
// compiled by rdna3::compile_tgsi when the module is made; a pipeline carries the blend and cull state and links the pixel shader's inputs to
// the vertex shader's parameters by their meaning.
//
// How it works, and what it costs: the images live in system memory (0xAARRGGBB), because each draw goes up with its targets' and textures'
// contents and the targets come back, merged inside the scissor. A pass of one draw is one round trip; a pass of hundreds is hundreds, so this
// device is for 3D work of modest size (as the Vega M device is), not for the desktop's 2D renderer.
//
// What it does not take (an image, pipeline or submit that needs it is refused): depth and stencil images (graphics 10 and later have no
// linear depth surfaces; see AmdGfx11Draw.hpp), float formats, mip chains and texture kinds other than 2D, independent blending, lines and
// points, instancing, queries.
//
// present() shows a B8G8R8A8 image on the screen given with set_display (the firmware's framebuffer: the APU's own display engine is what
// shows it), copied there by the CPU as the CPU renderer does; without a screen it is refused.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/Gfx11/Gfx11Program.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"

namespace graphics {

class Gfx11GraphicsDevice final : public IGraphicsDevice {
 public:
  Gfx11GraphicsDevice(allocators::IAllocator& allocator, hardware::AmdGfx11Rings& rings);
  ~Gfx11GraphicsDevice();
  Gfx11GraphicsDevice(const Gfx11GraphicsDevice&) = delete;
  Gfx11GraphicsDevice& operator=(const Gfx11GraphicsDevice&) = delete;

  bool usable() const { return scratch_ != nullptr; }
  // Draws the card has run, and the last failure ("" when the last submit worked).
  uint64_t hardware_draws() const { return draws_; }
  const char* last_error() const { return error_; }

  DeviceInfo info() const override {
    DeviceLimits limits;
    limits.vertex_attributes = rdna3::abi::kMaxAttributes;
    limits.texture_units = rdna3::abi::kMaxSamplers;
    limits.vertex_buffers = kMaxVertexBuffers;
    limits.color_targets = hardware::kGfx11MaxTargets;
    limits.varyings = 16;
    return {"Radeon 8060S (graphics engine)", DeviceKind::Gpu, true, 128, kFeatureVertexFormats | kFeatureAddressModes | kFeatureMultipleTargets, 0, limits};
  }

  IBuffer* create_buffer(uint64_t size, uint32_t usage) override;
  void destroy_buffer(IBuffer* buffer) override;
  IImage* create_image(const ImageDesc& desc) override;
  void destroy_image(IImage* image) override;
  IShaderModule* create_shader_module(const ShaderModuleDesc& desc) override;
  void destroy_shader_module(IShaderModule* module) override;
  IPipeline* create_graphics_pipeline(const GraphicsPipelineDesc& desc) override;
  void destroy_pipeline(IPipeline* pipeline) override;
  ICommandBuffer* create_command_buffer() override;
  void destroy_command_buffer(ICommandBuffer* commands) override;

  bool submit(ICommandBuffer* commands) override;
  bool present(IImage* image) override;
  // The screen present() shows images on (nullptr: none). Set before the device is shared, and it must outlive the device.
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }

 private:
  struct DrawArgs;
  bool run_draw(const DrawArgs& args);
  bool fail(const char* why) {
    error_ = why;
    return false;
  }
  allocators::IAllocator& allocator_;
  hardware::AmdGfx11Rings& rings_;
  uint64_t draws_ = 0;
  const char* error_ = "";
  gfx11::DrawScratch* scratch_ = nullptr;   // (room kept between draws)
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
};

}  // namespace graphics
