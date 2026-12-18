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

// Draws the CPU renderer (SoftwareDevice) hands to another engine. The CPU renderer keeps every resource and runs every command; when it
// reaches a draw, it first offers it to its offload (SoftwareDevice::set_draw_offload) as views of its own memory. The offload draws it there
// and says so, or changes nothing and declines, and the CPU then draws it as it always does. So a device with an offload does all that the
// CPU renderer does, and the draws the other engine can do exactly go to it.
//
// What is offered: a list of triangles of one instance, through a pipeline of a vertex and a fragment shader that each have TGSI text, into
// one level and layer of colour targets of one sample in the 8-bit unorm formats (B8G8R8A8, R8G8B8A8), with textures that are one level and
// layer of 2D images in those formats, no depth or stencil test or write, no query open, no view instancing, no shading rate, one viewport and
// no depth bounds test. The offload
// checks the rest of the pipeline's state itself, and declines what it cannot draw as the CPU renderer would.
#pragma once
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"

namespace graphics {

// A colour target of the draw (the level and layer drawn into): rows of `width` pixels.
struct OffloadTarget {
  ArrayView<uint32_t> pixels;
  bool rgba = false;   // the words hold R, G, B, A bytes in memory order (R8G8B8A8Unorm); otherwise 0xAARRGGBB (B8G8R8A8Unorm)
};

// A texture unit the pipeline samples: one level and layer of a 2D image, and its sampler.
struct OffloadTexture {
  ArrayView<const uint32_t> pixels;   // rows of `width` pixels (empty: the unit has something the offer cannot describe)
  uint32_t width = 0, height = 0;
  bool rgba = false;
  SamplerDesc sampler;
};

struct OffloadDraw {
  const IPipeline* pipeline = nullptr;   // the CPU renderer's: its identity until IDrawOffload::forget_pipeline
  const GraphicsPipelineDesc* desc = nullptr;
  const char* vertex_tgsi = nullptr;     // the shaders' TGSI text (ShaderModuleDesc::tgsi); never null in an offer
  const char* fragment_tgsi = nullptr;
  OffloadTarget targets[kMaxColorTargets];
  uint32_t target_count = 0;             // the pass's colour targets (at least desc->color_target_count)
  uint32_t width = 0, height = 0;        // every target's
  Viewport viewport;
  Rect2D scissor;                        // the pixels the draw may change: the scissor and the viewport's pixels, inside the targets
  ConstByteView streams[kMaxVertexBuffers];   // each slot's vertices from its bound offset; empty: nothing bound
  ConstByteView indices;                 // from the bound offset (an indexed draw)
  IndexType index_type = IndexType::Uint16;
  bool indexed = false;
  uint32_t count = 0, first = 0;         // vertices (or indices), a multiple of 3 or not
  int32_t base_vertex = 0;
  ConstByteView constants;               // the bytes pushed so far, a multiple of 16
  OffloadTexture textures[kMaxTextureUnits];   // units 0 .. desc->texture_count - 1
};

class IDrawOffload {
 public:
  // Draws `draw` into its targets and returns true, or leaves them as they were and returns false.
  [[nodiscard]] virtual bool draw(const OffloadDraw& draw) = 0;
  // The CPU renderer destroys `pipeline`: whatever the offload kept for it goes (the pointer may be given to another pipeline next).
  virtual void forget_pipeline(const IPipeline* pipeline) = 0;

 protected:
  // (not virtual: the kernel has no operator delete; the owner destroys the class it made)
  IDrawOffload() = default;
  ~IDrawOffload() = default;
};

}  // namespace graphics
