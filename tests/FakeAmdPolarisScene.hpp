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
// A small scene for the AmdPolaris tests that run the 3D device (AmdPolarisGraphicsDevice) on the engines and the CP model
// (tests/FakeAmdPolarisCp.hpp): a B8G8R8A8 target cleared to green by CP DMA, then a triangle and an instanced, indexed triangle drawn
// over it. The CP model rasterises nothing, so the target reads back as the clear colour; the draws are checked from the packets.
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGraphicsDevice.hpp"

#if defined(AMD_POLARIS_GRAPHICS_DEVICE)

namespace fakepolaris {

inline constexpr char kSceneVs[] =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: MOV OUT[1], CONST[0]\n"
    "  2: END\n";
inline constexpr char kSceneFs[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";
inline constexpr uint32_t kSceneWidth = 64, kSceneHeight = 32;
inline constexpr uint32_t kSceneClear = 0xFF00FF00u;   // the clear colour as read_pixels gives it (0xAARRGGBB)

struct Scene {
  graphics::IGraphicsDevice& device;
  graphics::IShaderModule* vs = nullptr;
  graphics::IShaderModule* fs = nullptr;
  graphics::IPipeline* pipeline = nullptr;
  graphics::IBuffer* vertices = nullptr;
  graphics::IBuffer* indices = nullptr;
  graphics::IImage* target = nullptr;
  graphics::ICommandBuffer* commands = nullptr;

  explicit Scene(graphics::IGraphicsDevice& d) : device(d) {
    graphics::ShaderModuleDesc sd;
    sd.stage = graphics::ShaderStage::Vertex;
    sd.tgsi = kSceneVs;
    vs = device.create_shader_module(sd);
    sd.stage = graphics::ShaderStage::Fragment;
    sd.tgsi = kSceneFs;
    fs = device.create_shader_module(sd);
    if (vs && fs) {
      graphics::GraphicsPipelineDesc p;
      p.vertex_shader = vs;
      p.fragment_shader = fs;
      p.vertex_stride = 16;
      p.attributes[0] = graphics::VertexAttribute{0, graphics::VertexFormat::Float4, 0};
      p.attribute_count = 1;
      p.varying_count = 1;
      p.cull_mode = graphics::CullMode::None;
      pipeline = device.create_graphics_pipeline(p);
    }
    vertices = device.create_buffer(16 * 3, graphics::kBufferVertex);
    indices = device.create_buffer(8, graphics::kBufferIndex);
    if (vertices) {
      const float corners[12] = {-1.0f, -1.0f, 0.5f, 1.0f, 1.0f, -1.0f, 0.5f, 1.0f, 0.0f, 1.0f, 0.5f, 1.0f};
      ByteView bytes = vertices->map();
      for (uint32_t i = 0; i < 12 && bytes.size() >= 48; ++i) {
        const uint32_t v = __builtin_bit_cast(uint32_t, corners[i]);
        for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
      }
      vertices->unmap();
    }
    if (indices) {
      ByteView bytes = indices->map();
      const uint8_t list[8] = {0, 0, 1, 0, 2, 0, 0, 0};
      for (uint32_t i = 0; i < 8 && i < bytes.size(); ++i) bytes[i] = list[i];
      indices->unmap();
    }
    graphics::ImageDesc desc;
    desc.extent = {kSceneWidth, kSceneHeight};
    desc.format = graphics::Format::B8G8R8A8Unorm;
    desc.usage = graphics::kImageColorAttachment | graphics::kImageSampled;
    target = device.create_image(desc);
    commands = device.create_command_buffer();
  }
  ~Scene() {
    device.destroy_command_buffer(commands);
    device.destroy_image(target);
    device.destroy_buffer(indices);
    device.destroy_buffer(vertices);
    device.destroy_pipeline(pipeline);
    device.destroy_shader_module(fs);
    device.destroy_shader_module(vs);
  }
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;

  bool ready() const { return vs && fs && pipeline && vertices && indices && target && commands; }

  // Record and submit: clear, one triangle, then the same triangle indexed and drawn twice (instances).
  bool submit() {
    if (!ready()) return false;
    commands->begin();
    graphics::RenderPassBegin pass;
    pass.color = target;
    pass.clear_color = true;
    pass.clear_color_value = graphics::Vec4{0.0f, 1.0f, 0.0f, 1.0f};
    commands->begin_render_pass(pass);
    commands->bind_pipeline(pipeline);
    commands->bind_vertex_buffer(vertices);
    const float constants[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    commands->push_constants(constants, sizeof(constants));
    commands->draw(3);
    commands->bind_index_buffer(indices, graphics::IndexType::Uint16);
    commands->draw_indexed(3, 0, 0, 2);
    commands->end_render_pass();
    if (!commands->end()) return false;
    return device.submit(commands);
  }

  // Copies the whole target into `other` (an image of the same size and format) on the device: CP DMA (11.5).
  bool copy_into(graphics::IImage* other) {
    if (!ready() || other == nullptr) return false;
    commands->begin();
    commands->copy_image(other, 0, 0, 0, 0, target, 0, 0, graphics::Rect2D{0, 0, kSceneWidth, kSceneHeight});
    if (!commands->end()) return false;
    return device.submit(commands);
  }

  // True when every pixel of `image` (the target by default) reads back as the clear colour.
  bool cleared(graphics::IImage* image = nullptr) {
    std::vector<uint32_t> back(kSceneWidth * kSceneHeight);
    if (!(image ? image : target)->read_pixels(ArrayView<uint32_t>(back.data(), back.size()))) return false;
    for (const uint32_t v : back) {
      if (v != kSceneClear) return false;
    }
    return true;
  }
};

}  // namespace fakepolaris

#endif  // AMD_POLARIS_GRAPHICS_DEVICE
