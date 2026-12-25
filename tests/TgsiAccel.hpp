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

// The reference "device" of the 3D hardware path for host tests (GlAccelTest, PiglitShaderTest --accel-machine): an IAccelerator that runs the TGSI the translator
// wrote with tests/TgsiMachine.hpp on the CPU rasterizer of src/WebGl. A picture it draws is what a device that runs the same TGSI would draw.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include "WebGl/Accelerator.hpp"
#include "WebGl/GpuDevice.hpp"
#include "WebGl/Raster.hpp"
#include "Graphics/Graphics3D/Software/Tessellator.hpp"
#include "Graphics/Graphics3D/TexelBuffer.hpp"
#include "Graphics/BlockCompression.hpp"
#include "TgsiMachine.hpp"
#include "WebGl/DxbcTranslator.hpp"
#include "Kernel/Dxgkrnl/D3d9Shader.hpp"

namespace webgl {

// --- The translated shaders run as the CPU runs the GLSL --------------------------------------------------------------------------------------------------
// A reference "device": the TGSI the translator wrote is run by the test interpreter (tests/TgsiMachine.hpp), on the CPU rasterizer of src/WebGl, with the state
// of AccelState. A scene drawn by it and by the CPU path must give the same picture, which checks the translation (and GlAccel's packing of the inputs).
struct TgsiAccel : IAccelerator {
  struct Allocator final : allocators::IAllocator {      // (the tessellator's lists)
    void* allocate(uint64_t size) override { return malloc(size); }
    void* allocate_aligned(uint64_t size, uint64_t) override { return malloc(size); }
    void deallocate(void* p) override { free(p); }
  };
  struct Prog {
    std::string vs, fs, gs, tcs, tes; uint32_t attributes = 0, varyings = 0, textures = 0; bool flat[16] = {}; int position = -1, face = -1, pcoord = -1, prim_id = -1, psize = -1; bool depth_out = false, derivatives = false; int depth_reg = 1; AccelStages st;
    UniquePointer<dxgk::D3d9Program> vsProgram, fsProgram, gsProgram, tcsProgram, tesProgram;
    Prog() = default;
    Prog(const Prog&) = delete;
    Prog& operator=(const Prog&) = delete;
    Prog(Prog&&) = default;
    Prog& operator=(Prog&&) = default;
  };
  Allocator dxbcAllocator;   // (lives longer than progs: the compiled DXBC programs hold it)
  bool dxbc = false;         // (true: compile and run the shaders as DXBC through D3d9Program)
  // A texture or a device image (create_image: renderable unless mipmapped; a Depth image keeps its depth in `f`, one float per texel). Mipmapped images keep level 0 only.
  struct Tex { uint32_t w = 0, h = 0; std::vector<uint8_t> rgba; std::vector<float> f; bool floats = false; bool image = false, depth = false; uint32_t levels = 1; uint32_t layers = 0; AccelKind kind = AccelKind::Volume; std::vector<uint8_t> stencil; uint8_t blocks = 0; uint32_t samples = 1; };
  struct Tgt { uint32_t w = 0, h = 0; std::vector<uint8_t> rgba; std::vector<float> depth; std::vector<uint8_t> stencil; };
  struct Buf { std::vector<uint8_t> bytes; uint32_t flags = 0; bool alive = false; };
  struct Surfaces;
  std::vector<Prog> progs;
  std::vector<Tex> texs;
  std::vector<Tgt> tgts;
  std::vector<Buf> bufs;
  int draws = 0, refused = 0;
  struct Query { bool predicate = false, open = false; uint64_t samples = 0, result = 0; };
  std::vector<Query> queries;
  std::vector<uint32_t> open_queries;
  bool query_support = true;   // (false: a device without occlusion queries)
  bool conditional_active = false, conditional_inverted = false, conditional_pass = true;
  const char* name() const override { return "tgsi reference"; }
  bool stages = true;   // (false: a device without geometry and tessellation stages)
  bool provoke_last = true;   // (false: a device that can only take the first vertex for flat varyings)
  AccelLimits limits() const override {
    AccelLimits l{256, 16, 14, 16, true, true, stages, stages, true, true, 30, upload};
    l.image_colors = images;
    l.draw_buffer_gaps = true;
    l.float_images = true;
    l.sampled_depth = true;
    l.mip_images = true;
    l.instancing = true;
    l.independent_blend = true;
    l.depth_bias = true;
    l.layered_textures = true;
    l.stencil = true;
    l.logic_ops = true;
    l.line_modes = true;
    l.point_size = true;
    l.provoking_last = provoke_last;
    l.polygon_modes = true;
    l.polygon_point = true;
    l.separate_fill_modes = true;
    l.blend_constant = true;
    l.occlusion_queries = query_support;
    l.conditional_render = query_support;
    l.depth_clamp = true;
    l.depth_transfer = depth_transfer;
    l.layered_depth = depth_transfer;      // (create_image_layers: depth arrays, a layer drawn into at a time)
    l.texture_levels = texture_levels;
    l.sampler_state = sampler_state;
    l.multisample = multisample;
    l.multisample_textures = multisample != 0;
    l.multisample_arrays = multisample != 0;
    l.multisample_depth_textures = multisample != 0;
    l.texel_buffers = true;
    return l;
  }
  uint32_t images = 4;   // (0: a device without device images)
  int image_reads = 0, image_writes = 0, image_draws = 0, image_clears = 0;
  bool upload = true;   // (false: a device without write_color)
  bool depth_transfer = false;   // (true: write_image/read_image of depth images and write_depth/read_depth of targets)
  // (true: create_texture_levels / write_level, BC1-3 blocks taken as they are - kept decoded here; level 0 is what the tests sample)
  bool texture_levels = false;
  bool sampler_state = false;
  uint32_t multisample = 4;   // (the largest sample count create_image_samples takes; 0: none)
  int level_writes = 0, block_writes = 0;
  bool takes_blocks(AccelBlocks b) const override { return texture_levels && (b == AccelBlocks::Bc1 || b == AccelBlocks::Bc2 || b == AccelBlocks::Bc3); }
  uint32_t create_texture_levels(const AccelTextureDesc& d) override {
    if (!texture_levels || d.w == 0 || d.h == 0 || d.levels == 0 || d.layers == 0) return 0;
    if (d.blocks != AccelBlocks::None && !takes_blocks(d.blocks)) return 0;
    Tex t;
    t.w = d.w;
    t.h = d.h;
    t.levels = d.levels;
    t.layers = d.kind == AccelKind::Plain ? 0 : d.layers;
    t.kind = d.kind == AccelKind::Plain ? AccelKind::Volume : d.kind;
    t.floats = d.blocks == AccelBlocks::None && (d.format == AccelFormat::Rgba16F || d.format == AccelFormat::Rgba32F);
    t.blocks = static_cast<uint8_t>(d.blocks);
    const uint64_t n = uint64_t{d.w} * d.h * 4 * (t.layers ? t.layers : 1);
    if (t.floats) t.f.assign(n, 0.0f);
    else t.rgba.assign(n, 0);
    texs.push_back(t);
    return static_cast<uint32_t>(texs.size());
  }
  bool write_level(uint32_t image, uint32_t level, uint32_t layer, ConstByteView data) override {
    Tex& t = texs.at(image - 1);
    if (level >= t.levels || layer >= (t.layers ? t.layers : 1)) return false;
    ++level_writes;
    if (level) return true;      // (only level 0 is kept: the tests sample at the texture's own size)
    const uint64_t texels = uint64_t{t.w} * t.h;
    if (t.blocks) {
      ++block_writes;
      const graphics::Format f = t.blocks == uint8_t(AccelBlocks::Bc1) ? graphics::Format::Bc1Unorm : t.blocks == uint8_t(AccelBlocks::Bc2) ? graphics::Format::Bc2Unorm : graphics::Format::Bc3Unorm;
      std::vector<uint32_t> px(texels);
      if (!graphics::decode_blocks(f, data, t.w, t.h, ArrayView<uint32_t>(px.data(), px.size()))) return false;
      for (uint64_t i = 0; i < texels; ++i) {
        uint8_t* o = t.rgba.data() + (uint64_t{layer} * texels + i) * 4;
        o[0] = static_cast<uint8_t>(px[i] >> 16), o[1] = static_cast<uint8_t>(px[i] >> 8), o[2] = static_cast<uint8_t>(px[i]), o[3] = static_cast<uint8_t>(px[i] >> 24);
      }
      return true;
    }
    if (data.size() != texels * (t.floats ? 16 : 4)) return false;
    if (t.floats) memcpy(t.f.data() + uint64_t{layer} * texels * 4, data.data(), data.size());
    else memcpy(t.rgba.data() + uint64_t{layer} * texels * 4, data.data(), data.size());
    return true;
  }
  int depth_reads = 0, depth_writes = 0;
  bool write_depth(uint32_t target, ConstByteView d) override {
    if (!depth_transfer) return false;
    Tgt& t = tgts.at(target - 1);
    if (d.size() != t.depth.size() * 4) return false;
    ++depth_writes;
    memcpy(t.depth.data(), d.data(), d.size());
    return true;
  }
  bool clear_stencil(uint32_t target, int32_t value, uint8_t write_mask) override {
    Tgt& t = tgts.at(target - 1);
    for (uint8_t& s : t.stencil) s = static_cast<uint8_t>((s & ~write_mask) | (value & write_mask));
    return true;
  }
  bool write_stencil(uint32_t target, ConstByteView stencil) override {
    Tgt& t = tgts.at(target - 1);
    if (stencil.size() != t.stencil.size()) return false;
    memcpy(t.stencil.data(), stencil.data(), stencil.size());
    return true;
  }
  bool read_stencil(uint32_t target, ByteView stencil) override {
    Tgt& t = tgts.at(target - 1);
    if (stencil.size() != t.stencil.size()) return false;
    memcpy(stencil.data(), t.stencil.data(), stencil.size());
    return true;
  }
  bool read_depth(uint32_t target, ByteView d) override {
    if (!depth_transfer) return false;
    Tgt& t = tgts.at(target - 1);
    if (d.size() != t.depth.size() * 4) return false;
    ++depth_reads;
    memcpy(d.data(), t.depth.data(), d.size());
    return true;
  }
  // A depth image's planes as write_image/read_image take them: a float a texel, and with a stencil plane a word after it.
  bool depth_image_transfer(Tex& t, const uint8_t* in, uint8_t* out, size_t size) {
    const bool write = in != nullptr;
    const uint64_t n = uint64_t{t.w} * t.h;
    const bool st = !t.stencil.empty();
    if (!depth_transfer || size != n * (st ? 8 : 4)) return false;
    for (uint64_t i = 0; i < n; ++i) {
      const uint64_t at = i * (st ? 8 : 4);
      if (write) {
        memcpy(&t.f[i], in + at, 4);
        if (st) { uint32_t v; memcpy(&v, in + at + 4, 4); t.stencil[i] = static_cast<uint8_t>(v); }
      } else {
        memcpy(out + at, &t.f[i], 4);
        if (st) { const uint32_t v = t.stencil[i]; memcpy(out + at + 4, &v, 4); }
      }
    }
    if (write) ++depth_writes; else ++depth_reads;
    return true;
  }
  bool write_color(uint32_t target, ConstByteView rgba) override {
    if (!upload) return false;
    Tgt& t = tgts.at(target - 1);
    if (rgba.size() != t.rgba.size()) return false;
    memcpy(t.rgba.data(), rgba.data(), rgba.size());
    return true;
  }
  uint32_t create_program(const char* vs, const char* fs, uint32_t attributes, uint32_t varyings, uint32_t textures) override {
    return create_program_stages(vs, fs, attributes, varyings, textures, AccelStages());
  }
  uint32_t create_program_stages(const char* vs, const char* fs, uint32_t attributes, uint32_t varyings, uint32_t textures, const AccelStages& stages) override {
    Prog p;
    p.vs = vs;
    p.fs = fs;
    if (stages.gs) p.gs = stages.gs;
    if (stages.tcs) p.tcs = stages.tcs;
    if (stages.tes) p.tes = stages.tes;
    p.st = stages;
    p.st.gs = p.st.tcs = p.st.tes = nullptr;
    if (getenv("TGSI_DUMP")) printf("--- vs\n%s--- tcs\n%s--- tes\n%s--- gs\n%s--- fs\n%s", vs, p.tcs.c_str(), p.tes.c_str(), p.gs.c_str(), fs);
    p.attributes = attributes;
    p.varyings = varyings;
    p.textures = textures;
    size_t at = 0;
    while ((at = p.fs.find("DCL IN[", at)) != std::string::npos) {
      const int i = atoi(p.fs.c_str() + at + 7);
      const size_t eol = p.fs.find('\n', at);
      const std::string line = p.fs.substr(at, eol - at);
      if (line.find("CONSTANT") != std::string::npos && line.find("GENERIC") != std::string::npos && i < 16) p.flat[i] = true;
      if (line.find("POSITION") != std::string::npos) p.position = i;
      if (line.find("FACE") != std::string::npos) p.face = i;
      if (line.find("PCOORD") != std::string::npos) p.pcoord = i;
      if (line.find("PRIM_ID") != std::string::npos) p.prim_id = i;
      at = eol;
    }
    p.psize = declared(p.vs, "OUT", "PSIZE");
    if (!p.gs.empty()) p.psize = declared(p.gs, "OUT", "PSIZE");
    else if (!p.tes.empty()) p.psize = declared(p.tes, "OUT", "PSIZE");
    p.depth_reg = declared(p.fs, "OUT", "POSITION");
    p.depth_out = p.depth_reg >= 0;
    p.derivatives = p.fs.find("DDX") != std::string::npos || p.fs.find("DDY") != std::string::npos || (dxbc && p.fs.find("TXB") != std::string::npos);
    if (dxbc) {
      DxbcLimits dl;
      dl.patch_vertices = p.st.patch_vertices ? p.st.patch_vertices : 3;
      const int tcsOut = p.tcs.empty() ? 0 : property(p.tcs, "TCS_VERTICES_OUT");
      dl.control_points = p.st.tcs_vertices ? p.st.tcs_vertices : (tcsOut > 0 ? static_cast<uint32_t>(tcsOut) : dl.patch_vertices);
      dl.tess_domain = p.st.tess_domain;
      dl.tess_partitioning = p.st.tess_partitioning;
      dl.tess_output = p.st.tess_output;
      const auto convert = [&](const std::string& text, UniquePointer<dxgk::D3d9Program>* out) {
        ByteBuffer container(dxbcAllocator);
        const char* why = nullptr;
        if (!webgl::translate_tgsi_to_dxbc(dxbcAllocator, StringView(text.data(), text.size()), &container, &why, dl)) {
          if (getenv("TGSI_TRACE")) printf("dxbc: %s\n", why ? why : "translation refused");
          return false;
        }
        const dxgk::NtStatus st = dxgk::D3d9Program::compile_dxbc(dxbcAllocator, ConstByteView(container.view()), out);
        if (st != dxgk::status::kSuccess) {
          if (getenv("TGSI_TRACE")) printf("dxbc: compile refused %08x line %u\n", st, dxgk::dxbc_refused_line());
          return false;
        }
        return true;
      };
      if (!convert(p.vs, &p.vsProgram) || !convert(p.fs, &p.fsProgram)) return 0;
      if (!p.gs.empty() && !convert(p.gs, &p.gsProgram)) return 0;
      if (!p.tcs.empty() && !convert(p.tcs, &p.tcsProgram)) return 0;
      if (!p.tes.empty() && !convert(p.tes, &p.tesProgram)) return 0;
    }
    progs.push_back(std::move(p));
    return static_cast<uint32_t>(progs.size());
  }
  void destroy_program(uint32_t) override {}
  uint32_t create_image(uint32_t w, uint32_t h, AccelFormat f, uint32_t levels) override {
    if (!images || w == 0 || h == 0 || levels == 0) return 0;
    if (levels > 1 && f != AccelFormat::Rgba8 && f != AccelFormat::Rgba8Srgb) return 0;
    Tex t;
    t.w = w;
    t.h = h;
    t.image = true;
    t.levels = levels;
    t.depth = f == AccelFormat::Depth || f == AccelFormat::DepthStencil;
    if (f == AccelFormat::DepthStencil) t.stencil.assign(uint64_t{w} * h, 0);
    t.floats = f == AccelFormat::Rgba16F || f == AccelFormat::Rgba32F;
    if (t.depth) t.f.assign(uint64_t{w} * h, 1.0f);
    else if (t.floats) t.f.assign(uint64_t{w} * h * 4, 0.0f);
    else t.rgba.assign(uint64_t{w} * h * 4, 0);
    texs.push_back(t);
    return static_cast<uint32_t>(texs.size());
  }
  uint32_t create_image_samples(uint32_t w, uint32_t h, AccelFormat f, uint32_t samples, uint32_t layers = 1) override {
    if (!images || !multisample || samples < 2 || samples > multisample || w == 0 || h == 0 || layers == 0) return 0;
    Tex t;
    const uint32_t ss = 2;
    t.w = w * ss;
    t.h = h * ss;
    t.image = true;
    t.samples = samples <= 4 ? 4 : samples;
    t.layers = layers > 1 ? layers : 0;
    t.kind = layers > 1 ? AccelKind::Array : AccelKind::Volume;
    t.depth = f == AccelFormat::Depth || f == AccelFormat::DepthStencil;
    t.floats = !t.depth && (f == AccelFormat::Rgba16F || f == AccelFormat::Rgba32F);
    const uint64_t n = uint64_t{t.w} * t.h * layers;
    if (t.depth) t.f.assign(n, 1.0f);
    else if (t.floats) t.f.assign(n * 4, 0.0f);
    else t.rgba.assign(n * 4, 0);
    if (f == AccelFormat::DepthStencil) t.stencil.assign(n, 0);
    texs.push_back(t);
    return static_cast<uint32_t>(texs.size());
  }
  bool resolve_image(uint32_t destination, uint32_t source, uint32_t source_layer = 0) override {
    if (!source || source > texs.size() || !destination || destination > texs.size()) return false;
    const Tex& s = texs[source - 1];
    Tex& d = texs[destination - 1];
    if (s.samples <= 1 || s.w != d.w * 2 || s.h != d.h * 2 || s.depth != d.depth) return false;
    if (source_layer >= (s.layers ? s.layers : 1u)) return false;
    const uint64_t in_layer = uint64_t{s.w} * s.h;
    for (uint32_t y = 0; y < d.h; ++y)
      for (uint32_t x = 0; x < d.w; ++x) {
        const uint64_t o = uint64_t{y} * d.w + x;
        if (s.depth) {
          d.f[o] = s.f[uint64_t{source_layer} * in_layer + uint64_t{y * 2} * s.w + x * 2];
          if (!s.stencil.empty() && d.stencil.size() == uint64_t{d.w} * d.h) d.stencil[o] = s.stencil[uint64_t{source_layer} * in_layer + uint64_t{y * 2} * s.w + x * 2];
          continue;
        }
        if (s.floats) {
          for (int k = 0; k < 4; ++k) {
            float acc = 0;
            for (uint32_t j = 0; j < 2; ++j)
              for (uint32_t i = 0; i < 2; ++i) acc += s.f[(uint64_t{source_layer} * in_layer + uint64_t{y * 2 + j} * s.w + (x * 2 + i)) * 4 + k];
            d.f[o * 4 + k] = acc * 0.25f;
          }
          continue;
        }
        for (int k = 0; k < 4; ++k) {
          uint32_t acc = 0;
          for (uint32_t j = 0; j < 2; ++j)
            for (uint32_t i = 0; i < 2; ++i) acc += s.rgba[(uint64_t{source_layer} * in_layer + uint64_t{y * 2 + j} * s.w + (x * 2 + i)) * 4 + k];
          d.rgba[o * 4 + k] = static_cast<uint8_t>((acc + 2) / 4);
        }
      }
    return true;
  }
  // A depth array: `layers` layers of floats in `f`, one after the other (a draw's depth is one of them: AccelAttachments::depth_layer; sampled as an array).
  uint32_t create_image_layers(uint32_t w, uint32_t h, uint32_t layers, AccelFormat f) override {
    if (!images || !depth_transfer || f != AccelFormat::Depth || w == 0 || h == 0 || layers == 0) return 0;
    Tex t;
    t.w = w;
    t.h = h;
    t.image = true;
    t.depth = true;
    t.layers = layers;
    t.kind = AccelKind::Array;
    t.f.assign(uint64_t{w} * h * layers, 1.0f);
    texs.push_back(t);
    return static_cast<uint32_t>(texs.size());
  }
  bool write_image_layer(uint32_t image, uint32_t layer, ConstByteView px) override {
    Tex& t = texs.at(image - 1);
    const uint64_t n = uint64_t{t.w} * t.h;
    if (!t.depth || !t.layers || layer >= t.layers || px.size() != n * 4) return false;
    memcpy(t.f.data() + n * layer, px.data(), n * 4);
    ++depth_writes;
    return true;
  }
  bool read_image_layer(uint32_t image, uint32_t layer, ByteView px) override {
    const Tex& t = texs.at(image - 1);
    const uint64_t n = uint64_t{t.w} * t.h;
    if (!t.depth || !t.layers || layer >= t.layers || px.size() != n * 4) return false;
    memcpy(px.data(), t.f.data() + n * layer, n * 4);
    ++depth_reads;
    return true;
  }
  uint32_t create_layered(uint32_t w, uint32_t h, uint32_t layers, AccelKind kind) override {
    if (w == 0 || h == 0 || layers == 0 || (kind == AccelKind::Cube && (layers != 6 || w != h))) return 0;
    Tex t;
    t.w = w;
    t.h = h;
    t.layers = layers;
    t.kind = kind;
    t.rgba.assign(uint64_t{w} * h * 4 * layers, 0);
    texs.push_back(t);
    return static_cast<uint32_t>(texs.size());
  }
  bool write_layer(uint32_t image, uint32_t layer, ConstByteView px) override {
    Tex& t = texs.at(image - 1);
    const uint64_t bytes = uint64_t{t.w} * t.h * 4;
    if (!t.layers || layer >= t.layers || px.size() != bytes) return false;
    memcpy(t.rgba.data() + bytes * layer, px.data(), bytes);
    return true;
  }
  bool write_image(uint32_t image, uint32_t level, ConstByteView px) override {
    Tex& t = texs.at(image - 1);
    if (t.image && t.depth && t.layers) return false;      // (a depth array: write_image_layer)
    if (t.image && t.depth && level == 0) return depth_image_transfer(t, px.data(), nullptr, px.size());
    if (!t.image || t.depth || level >= t.levels) return false;
    ++image_writes;
    const uint32_t w = t.w >> level ? t.w >> level : 1, h = t.h >> level ? t.h >> level : 1;
    if (px.size() != uint64_t{w} * h * (t.floats ? 16 : 4)) return false;
    if (level) return true;      // (only level 0 is kept: the tests sample at the texture's own size)
    if (t.floats) memcpy(t.f.data(), px.data(), px.size());
    else memcpy(t.rgba.data(), px.data(), px.size());
    return true;
  }
  bool read_image(uint32_t image, ByteView px) override {
    Tex& t = texs.at(image - 1);
    if (t.image && t.depth && t.layers) return false;      // (a depth array: read_image_layer)
    if (t.image && t.depth) return depth_image_transfer(t, nullptr, px.data(), px.size());
    if (!t.image || t.depth) return false;
    ++image_reads;
    if (px.size() != uint64_t{t.w} * t.h * (t.floats ? 16 : 4)) return false;
    if (t.floats) memcpy(px.data(), t.f.data(), px.size());
    else memcpy(px.data(), t.rgba.data(), px.size());
    return true;
  }
  // The images of `a` as a render target: false if they are not all images of one size.
  bool surfaces(const AccelAttachments& a, Surfaces* out) {
    out->n = a.color_count;
    out->samples = 0;
    for (uint32_t i = 0; i < a.color_count; ++i) {
      if (!a.colors[i]) continue;      // (a gap)
      if (a.colors[i] > texs.size()) return false;
      Tex& t = texs[a.colors[i] - 1];
      if (!t.image || t.depth || t.levels != 1) return false;
      if (out->w == 0) { out->w = t.w; out->h = t.h; out->samples = t.samples; }
      if (t.w != out->w || t.h != out->h || t.samples != out->samples) return false;
      out->colors[i] = &t;
    }
    if (a.depth) {
      if (a.depth > texs.size() || !texs[a.depth - 1].depth) return false;
      Tex& d = texs[a.depth - 1];
      if (out->w == 0) { out->w = d.w; out->h = d.h; out->samples = d.samples; }
      if (d.w != out->w || d.h != out->h || d.samples != out->samples) return false;
      if (a.depth_layer >= (d.layers ? d.layers : 1u)) return false;
      out->depth = d.f.data() + uint64_t{d.w} * d.h * a.depth_layer;      // (the layer of a depth array the draw goes into)
      out->stencil = d.stencil.empty() ? nullptr : d.stencil.data() + uint64_t{d.w} * d.h * a.depth_layer;
    }
    if (!out->samples) out->samples = 1;
    return out->w != 0;
  }
  bool clear_images(const AccelAttachments& a, bool color, const float rgba[4], bool depth, float d) override {
    Surfaces s;
    if (!surfaces(a, &s)) return false;
    if (predicated_out()) return true;
    ++image_clears;
    for (uint64_t i = 0; i < uint64_t{s.w} * s.h; ++i) {
      if (color)
        for (uint32_t c = 0; c < s.n; ++c) {
          if (!s.colors[c]) continue;
          for (int k = 0; k < 4; ++k) {
            if (s.colors[c]->floats) s.colors[c]->f[i * 4 + k] = rgba[k];
            else s.colors[c]->rgba[i * 4 + k] = to8(rgba[k]);
          }
        }
      if (depth && s.depth) s.depth[i] = d;
      if (s.stencil && a.stencil_clear >= 0) s.stencil[i] = static_cast<uint8_t>(a.stencil_clear);
    }
    return true;
  }
  uint8_t last_image_mask = 0xFF;   // the colour channels the last draw_images was told to write
  bool draw_images(const AccelAttachments& a, uint32_t program, const AccelState& st, ConstByteView vertices, uint32_t count, ConstByteView constants) override {
    Surfaces s;
    if (!surfaces(a, &s)) return false;
    for (uint32_t k = 0; k < st.texture_count; ++k)
      for (uint32_t i = 0; i < a.color_count; ++i)
        if ((a.colors[i] && st.textures[k] == a.colors[i]) || (a.depth && st.textures[k] == a.depth)) return false;
    if (predicated_out()) return true;
    ++image_draws;
    last_image_mask = st.custom_blend ? st.color_mask : 15;
    AccelState scaled = st;
    if (s.samples > 1) {
      scaled.multisample = true;
      scaled.vp_x *= 2; scaled.vp_y *= 2; scaled.vp_w *= 2; scaled.vp_h *= 2;
      if (scaled.scissor) { scaled.sc_x *= 2; scaled.sc_y *= 2; scaled.sc_w *= 2; scaled.sc_h *= 2; }
    }
    return render(s, program, scaled, vertices, count, constants);
  }
  uint32_t create_texture(uint32_t w, uint32_t h) override {
    texs.push_back(Tex{w, h, std::vector<uint8_t>(uint64_t{w} * h * 4)});
    return static_cast<uint32_t>(texs.size());
  }
  bool write_texture(uint32_t t, ConstByteView rgba) override {
    Tex& x = texs.at(t - 1);
    if (x.floats || rgba.size() != x.rgba.size()) return false;
    memcpy(x.rgba.data(), rgba.data(), rgba.size());
    return true;
  }
  uint32_t create_texture_float(uint32_t w, uint32_t h) override {
    Tex t{w, h, {}, std::vector<float>(uint64_t{w} * h * 4), true};
    texs.push_back(t);
    return static_cast<uint32_t>(texs.size());
  }
  bool write_texture_float(uint32_t t, ConstByteView v) override {
    Tex& x = texs.at(t - 1);
    if (!x.floats || v.size() != x.f.size() * 4) return false;
    memcpy(x.f.data(), v.data(), v.size());
    return true;
  }
  uint32_t create_buffer(uint64_t size, uint32_t flags) override {
    if (!size || !flags || size > 0xFFFFFFFFu) return 0;
    Buf b;
    b.bytes.assign(size, 0);
    b.flags = flags;
    b.alive = true;
    bufs.push_back(std::move(b));
    return static_cast<uint32_t>(bufs.size());
  }
  bool write_buffer(uint32_t handle, uint64_t offset, ConstByteView data) override {
    if (!handle || handle > bufs.size() || !bufs[handle - 1].alive) return false;
    Buf& b = bufs[handle - 1];
    if (offset > b.bytes.size() || data.size() > b.bytes.size() - offset) return false;
    if (data.size()) memcpy(b.bytes.data() + offset, data.data(), data.size());
    return true;
  }
  bool read_buffer(uint32_t handle, uint64_t offset, ByteView data) override {
    if (!handle || handle > bufs.size() || !bufs[handle - 1].alive) return false;
    const Buf& b = bufs[handle - 1];
    if (offset > b.bytes.size() || data.size() > b.bytes.size() - offset) return false;
    if (data.size()) memcpy(data.data(), b.bytes.data() + offset, data.size());
    return true;
  }
  void destroy_buffer(uint32_t handle) override {
    if (!handle || handle > bufs.size()) return;
    bufs[handle - 1].alive = false;
    bufs[handle - 1].bytes.clear();
  }
  uint32_t create_target(uint32_t w, uint32_t h) override {
    tgts.push_back(Tgt{w, h, std::vector<uint8_t>(uint64_t{w} * h * 4), std::vector<float>(uint64_t{w} * h, 1.0f), std::vector<uint8_t>(uint64_t{w} * h)});
    return static_cast<uint32_t>(tgts.size());
  }
  void destroy_target(uint32_t) override {}
  bool clear(uint32_t t, bool color, const float rgba[4], bool depth, float d) override {
    if (predicated_out()) return true;
    Tgt& g = tgts.at(t - 1);
    for (uint64_t i = 0; i < uint64_t{g.w} * g.h; ++i) {
      if (color)
        for (int k = 0; k < 4; ++k) g.rgba[i * 4 + k] = to8(rgba[k]);
      if (depth) g.depth[i] = d;
    }
    return true;
  }
  static uint8_t to8(float v) { return !(v > 0) ? 0 : (v >= 1 ? 255 : static_cast<uint8_t>(v * 255.0f + 0.5f)); }
  struct Storage final : graphics::IStorageImages {
    const TgsiAccel* acc = nullptr;
    const AccelState* st = nullptr;
    bool view(uint32_t slot, const AccelTexelBuffer** out, const Buf** buf, graphics::TexelFormat* format, uint32_t* bytes) const {
      if (!st || slot < graphics::kTexelBufferSlotBase) return false;
      const uint32_t unit = slot - graphics::kTexelBufferSlotBase;
      if (unit >= kAccelMaxTextures || !((st->texture_buffer_mask >> unit) & 1)) return false;
      const AccelTexelBuffer& tb = st->texel_buffers[unit];
      if (!tb.buffer || tb.buffer > acc->bufs.size() || !acc->bufs[tb.buffer - 1].alive) return false;
      const graphics::TexelFormat f = static_cast<graphics::TexelFormat>(tb.format);
      const uint32_t n = graphics::texel_bytes(f);
      if (!graphics::texel_format_valid(f) || !n) return false;
      if (out) *out = &tb;
      if (buf) *buf = &acc->bufs[tb.buffer - 1];
      if (format) *format = f;
      if (bytes) *bytes = n;
      return true;
    }
    bool size(uint32_t slot, uint32_t* width, uint32_t* height, uint32_t* layers) const override {
      const AccelTexelBuffer* tb = nullptr;
      if (!view(slot, &tb, nullptr, nullptr, nullptr)) return false;
      if (width) *width = tb->elements;
      if (height) *height = 1;
      if (layers) *layers = 1;
      return true;
    }
    graphics::Vec4 load(uint32_t slot, uint32_t x, uint32_t, uint32_t) const override {
      const AccelTexelBuffer* tb = nullptr;
      const Buf* b = nullptr;
      graphics::TexelFormat f = graphics::TexelFormat::Undefined;
      uint32_t bytes = 0;
      if (!view(slot, &tb, &b, &f, &bytes) || x >= tb->elements) return {0, 0, 0, 0};
      const uint64_t at = tb->offset + uint64_t{x} * bytes;
      if (at > b->bytes.size() || bytes > b->bytes.size() - at) return {0, 0, 0, 0};
      return graphics::decode_texel(f, ConstByteView(b->bytes.data() + at, bytes));
    }
    void store(uint32_t, uint32_t, uint32_t, uint32_t, graphics::Vec4) const override {}
    bool atomic(uint32_t, uint32_t, uint32_t, uint32_t, graphics::ImageAtomic, uint32_t, uint32_t, uint32_t* old) const override {
      if (old) *old = 0;
      return false;
    }
  };
  struct Sampling final : graphics::ITextureSet {
    const TgsiAccel* acc = nullptr;
    const AccelState* st = nullptr;
    // 3D: the slice nearest w (linear: blended with the next), a cube: the face of the major axis (GL's table), an array: the layer nearest w.
    graphics::Vec4 sample_volume(uint32_t unit, float u, float v, float w) const override {
      const Tex& t = acc->texs.at(st->textures[unit] - 1);
      if (!t.layers) return sample(unit, u, v);
      if (t.kind == AccelKind::Cube) {
        const float ax = fabsf(u), ay = fabsf(v), az = fabsf(w);
        uint32_t face;
        float sc, tc, ma;
        if (ax >= ay && ax >= az) { face = u >= 0 ? 0 : 1; sc = u >= 0 ? -w : w; tc = -v; ma = ax; }
        else if (ay >= az) { face = v >= 0 ? 2 : 3; sc = u; tc = v >= 0 ? w : -w; ma = ay; }
        else { face = w >= 0 ? 4 : 5; sc = w >= 0 ? u : -u; tc = -v; ma = az; }
        return sample_layer(unit, face, (sc / ma + 1) * 0.5f, (tc / ma + 1) * 0.5f);
      }
      if (t.kind == AccelKind::Array) {
        const float l = floorf(w + 0.5f);
        return sample_layer(unit, static_cast<uint32_t>(l < 0 ? 0 : (l > static_cast<float>(t.layers - 1) ? static_cast<float>(t.layers - 1) : l)), u, v);
      }
      const float z = (w < 0 ? 0 : (w > 1 ? 1 : w)) * static_cast<float>(t.layers);
      if (!st->samplers[unit].linear) {
        const float sl = floorf(z);
        return sample_layer(unit, static_cast<uint32_t>(sl >= static_cast<float>(t.layers) ? static_cast<float>(t.layers - 1) : sl), u, v);
      }
      const float zc = z - 0.5f, z0 = floorf(zc), a = zc - z0;
      const auto clampl = [&](float l) { return static_cast<uint32_t>(l < 0 ? 0 : (l > static_cast<float>(t.layers - 1) ? static_cast<float>(t.layers - 1) : l)); };
      const graphics::Vec4 p = sample_layer(unit, clampl(z0), u, v), q = sample_layer(unit, clampl(z0 + 1), u, v);
      return {p.x * (1 - a) + q.x * a, p.y * (1 - a) + q.y * a, p.z * (1 - a) + q.z * a, p.w * (1 - a) + q.w * a};
    }
    graphics::Vec4 sample_lod_volume(uint32_t unit, float u, float v, float w, float) const override { return sample_volume(unit, u, v, w); }
    mutable uint32_t layer_ = 0;
    graphics::Vec4 sample_layer(uint32_t unit, uint32_t layer, float u, float v) const {
      layer_ = layer;
      const graphics::Vec4 r = sample(unit, u, v);
      layer_ = 0;
      return r;
    }
    bool size(uint32_t unit, uint32_t level, uint32_t* width, uint32_t* height, uint32_t* levels) const override {
      if (st && unit < kAccelMaxTextures && ((st->texture_buffer_mask >> unit) & 1)) {
        if (level != 0) return false;
        const AccelTexelBuffer& tb = st->texel_buffers[unit];
        if (width) *width = tb.elements;
        if (height) *height = 1;
        if (levels) *levels = 1;
        return true;
      }
      const Tex& t = acc->texs.at(st->textures[unit] - 1);
      if (level >= t.levels) return false;
      *width = t.w / (t.samples > 1 ? 2u : 1u);
      *height = t.h / (t.samples > 1 ? 2u : 1u);
      *levels = t.levels;
      return true;
    }
    uint32_t sample_count(uint32_t unit) const override {
      const Tex& t = acc->texs.at(st->textures[unit] - 1);
      return t.samples;
    }
    graphics::Vec4 fetch_sample(uint32_t unit, int32_t x, int32_t y, uint32_t layer, uint32_t sample) const override {
      const Tex& t = acc->texs.at(st->textures[unit] - 1);
      if (t.samples <= 1 || sample >= t.samples || layer >= (t.layers ? t.layers : 1u)) return {0, 0, 0, 0};
      if (x < 0 || y < 0 || x >= static_cast<int32_t>(t.w / 2) || y >= static_cast<int32_t>(t.h / 2)) return {0, 0, 0, 0};
      const int32_t sx = x * 2 + static_cast<int32_t>(sample & 1), sy = y * 2 + static_cast<int32_t>(sample >> 1);
      const uint64_t at = (uint64_t{layer} * t.h + uint64_t(sy)) * t.w + uint64_t(sx);
      if (t.depth) return {t.f[at], 0.0f, 0.0f, 1.0f};
      float r[4];
      for (int k = 0; k < 4; ++k) r[k] = t.floats ? t.f[at * 4 + k] : t.rgba[at * 4 + k] / 255.0f;
      return {r[0], r[1], r[2], r[3]};
    }
    // (TXF: a texel of level 0 - the one level kept here -; outside it, or another level, transparent black)
    graphics::Vec4 fetch(uint32_t unit, int32_t x, int32_t y, uint32_t level) const override {
      if (st && unit < kAccelMaxTextures && ((st->texture_buffer_mask >> unit) & 1)) {
        const AccelTexelBuffer& tb = st->texel_buffers[unit];
        if (y != 0 || level != 0 || x < 0 || static_cast<uint32_t>(x) >= tb.elements) return {0, 0, 0, 0};
        if (!tb.buffer || tb.buffer > acc->bufs.size() || !acc->bufs[tb.buffer - 1].alive) return {0, 0, 0, 0};
        const graphics::TexelFormat f = static_cast<graphics::TexelFormat>(tb.format);
        const uint32_t bytes = graphics::texel_bytes(f);
        const Buf& b = acc->bufs[tb.buffer - 1];
        const uint64_t at = tb.offset + static_cast<uint64_t>(x) * bytes;
        if (!graphics::texel_format_valid(f) || !bytes || at > b.bytes.size() || bytes > b.bytes.size() - at) return {0, 0, 0, 0};
        return graphics::decode_texel(f, ConstByteView(b.bytes.data() + at, bytes));
      }
      const Tex& t = acc->texs.at(st->textures[unit] - 1);
      if (level != 0 || x < 0 || y < 0 || x >= static_cast<int32_t>(t.w) || y >= static_cast<int32_t>(t.h)) return {0, 0, 0, 0};
      float r[4];
      for (int k = 0; k < 4; ++k) {
        const uint64_t at = (uint64_t(y) * t.w + uint64_t(x)) * 4 + k;
        r[k] = t.depth ? (k == 0 ? t.f[uint64_t(y) * t.w + uint64_t(x)] : (k == 3 ? 1.0f : 0.0f)) : t.floats ? t.f[at] : t.rgba[at] / 255.0f;
      }
      return {r[0], r[1], r[2], r[3]};
    }
    graphics::Vec4 sample(uint32_t unit, float u, float v) const override {
      const Tex& t = acc->texs.at(st->textures[unit] - 1);
      const AccelSampler& sm = st->samplers[unit];
      auto texel = [&](int x, int y, int k) {
        const auto wrap = [](int i, int n, bool repeat) { return repeat ? ((i % n) + n) % n : (i < 0 ? 0 : (i >= n ? n - 1 : i)); };
        x = wrap(x, static_cast<int>(t.w), sm.repeat_s);
        y = wrap(y, static_cast<int>(t.h), sm.repeat_t);
        if (t.depth) return k == 0 ? t.f[(uint64_t{layer_} * t.h + uint64_t(y)) * t.w + uint64_t(x)] : (k == 3 ? 1.0f : 0.0f);      // (a depth array: its layer)
        const uint64_t at = ((uint64_t{layer_} * t.h + uint64_t(y)) * t.w + uint64_t(x)) * 4 + k;
        return t.floats ? t.f[at] : t.rgba[at] / 255.0f;
      };
      float r[4];
      const float fx = u * static_cast<float>(t.w), fy = v * static_cast<float>(t.h);
      for (int k = 0; k < 4; ++k) {
        if (!sm.linear) {
          r[k] = texel(static_cast<int>(floorf(fx)), static_cast<int>(floorf(fy)), k);
        } else {
          const float x = fx - 0.5f, y = fy - 0.5f, x0 = floorf(x), y0 = floorf(y), ax = x - x0, ay = y - y0;
          const int ix = static_cast<int>(x0), iy = static_cast<int>(y0);
          r[k] = (texel(ix, iy, k) * (1 - ax) + texel(ix + 1, iy, k) * ax) * (1 - ay) + (texel(ix, iy + 1, k) * (1 - ax) + texel(ix + 1, iy + 1, k) * ax) * ay;
        }
      }
      return {r[0], r[1], r[2], r[3]};
    }
  };
  // What a draw writes: colour images (8-bit or floats) and a depth.
  struct Surfaces {
    uint32_t w = 0, h = 0, n = 0, samples = 1;
    Tex* colors[8] = {};
    uint8_t* rgba8 = nullptr;   // (the default target's single colour image)
    float* depth = nullptr;
    uint8_t* stencil = nullptr;
  };
  struct Pixels final : gpu::IFragmentSink {
    TgsiAccel* acc;
    Surfaces* t;
    const Prog* p;
    const AccelState* st;
    const float* constants;
    uint32_t const_rows;
    uint32_t primitive_id = 0;
    Sampling sampling;
    bool ok = true;
    Storage storage;
    float dxbc_colors[8][4] = {};
    float dxbc_depth = 0.0f;
    struct QuadUser { Pixels* self; const gpu::Fragment* f; uint32_t own; };
    static void quad_fn(const void* u, uint32_t corner, graphics::Vec4* varyings, graphics::Vec4* position) {
      const QuadUser* q = static_cast<const QuadUser*>(u);
      const gpu::Fragment* f = q->f;
      const int32_t px = f->x + static_cast<int32_t>(corner & 1) - static_cast<int32_t>(q->own & 1);
      const int32_t py = f->y - static_cast<int32_t>((corner >> 1) & 1) + static_cast<int32_t>((q->own >> 1) & 1);   // (the CPU takes DDY down the window: the opposite of the quad's y)
      const uint32_t n = q->self->p->varyings;
      std::vector<float> tmp(n * 4 + 8);
      f->varyings_at(px, py, tmp.data(), static_cast<uint32_t>(tmp.size()));
      for (uint32_t i = 0; i < n; ++i) varyings[i] = {tmp[i * 4], tmp[i * 4 + 1], tmp[i * 4 + 2], tmp[i * 4 + 3]};
      const float sden = q->self->t->samples > 1 ? 2.0f : 1.0f;
      *position = {(static_cast<float>(px) + 0.5f) / sden, (static_cast<float>(py) + 0.5f) / sden, f->coord[2], f->coord[3]};
    }
    bool dxbc_fragment(const gpu::Fragment& f) {
      graphics::Vec4 varyings[graphics::kMaxVaryings] = {};
      for (uint32_t i = 0; i < p->varyings && i < graphics::kMaxVaryings; ++i)
        varyings[i] = {f.varyings[i * 4], f.varyings[i * 4 + 1], f.varyings[i * 4 + 2], f.varyings[i * 4 + 3]};
      graphics::FragmentContext context;
      const float sden = t->samples > 1 ? 2.0f : 1.0f;
      context.position = {(static_cast<float>(f.x) + 0.5f) / sden, (static_cast<float>(f.y) + 0.5f) / sden, f.coord[2], f.coord[3]};
      context.front_facing = f.front;
      context.primitive_id = primitive_id;
      context.point_x = f.point_coord[0];
      context.point_y = st->point_lower_left ? 1.0f - f.point_coord[1] : f.point_coord[1];
      QuadUser user{this, &f, static_cast<uint32_t>((f.x & 1) | ((f.y & 1) << 1))};
      if (p->derivatives) {
        context.quad_fn = &quad_fn;
        context.quad_user = &user;
        context.quad_corner = user.own;
      }
      graphics::Vec4 color[graphics::kMaxColorTargets] = {};
      storage.acc = this->acc;
      storage.st = st;
      context.images = &storage;
      context.depth_out = &dxbc_depth;
      if (!p->fsProgram->run_fragment_ex(varyings, context, reinterpret_cast<const uint8_t*>(constants), &sampling, color)) return false;   // (discarded, or out of memory)
      for (uint32_t c = 0; c < graphics::kMaxColorTargets; ++c) {
        dxbc_colors[c][0] = color[c].x, dxbc_colors[c][1] = color[c].y, dxbc_colors[c][2] = color[c].z, dxbc_colors[c][3] = color[c].w;
      }
      return true;
    }
    void fragment(const gpu::Fragment& f) override {
      if (f.x < 0 || f.y < 0 || static_cast<uint32_t>(f.x) >= t->w || static_cast<uint32_t>(f.y) >= t->h) return;
      for (uint32_t i = 0; i < 8; ++i)      // (clip distances: interpolated after the varyings, a fragment where an enabled one is below zero is cut)
        if ((st->clip_mask >> i) & 1 && f.varyings[p->varyings * 4 + i] < 0) return;
      float z = f.z;
      if (p->fsProgram) {
        if (!dxbc_fragment(f)) return;
        if (p->depth_out) z = dxbc_depth < 0 ? 0 : (dxbc_depth > 1 ? 1 : dxbc_depth);
      } else {
      tgsi_test::TgsiMachine& m = machine();
      std::vector<float> vary(p->varyings * 4 + 8), log_x, log_y;
      // (the shader at pixel (px, py) with the fragment's varyings there; derivatives run it to the right and above first, as the CPU does)
      const auto run_at = [&](int32_t px, int32_t py, bool same, std::vector<float>* record) {
        m = tgsi_test::TgsiMachine();
        for (uint32_t r = 0; r < const_rows; ++r)
          for (int k = 0; k < 4; ++k) m.cst[r][k] = constants[r * 4 + k];
        if (same) for (uint64_t i = 0; i < vary.size(); ++i) vary[i] = f.varyings[i];
        else f.varyings_at(px, py, vary.data(), static_cast<uint32_t>(vary.size()));
        for (uint32_t i = 0; i < p->varyings; ++i)
          for (int k = 0; k < 4; ++k) m.in[i][k] = vary[i * 4 + k];
        if (p->position >= 0) {
          for (int k = 0; k < 4; ++k) m.in[p->position][k] = f.coord[k];
          m.in[p->position][0] = static_cast<float>(px) + 0.5f;
          m.in[p->position][1] = static_cast<float>(py) + 0.5f;
        }
        if (p->face >= 0) m.in[p->face][0] = m.in[p->face][1] = m.in[p->face][2] = m.in[p->face][3] = f.front ? 1.0f : -1.0f;
        if (p->pcoord >= 0) {
          m.in[p->pcoord][0] = f.point_coord[0];
          m.in[p->pcoord][1] = st->point_lower_left ? 1.0f - f.point_coord[1] : f.point_coord[1];
          m.in[p->pcoord][2] = 0.0f;
          m.in[p->pcoord][3] = 0.0f;
        }
        if (p->prim_id >= 0) m.in[p->prim_id][0] = __builtin_bit_cast(float, primitive_id);
        m.textures = &sampling;
        m.derivative_record = record;
        if (!same) return m.run(p->fs);
        m.derivative_x = &log_x;
        m.derivative_y = &log_y;
        return m.run(p->fs);
      };
      if (p->derivatives && (!run_at(f.x + 1, f.y, false, &log_x) || !run_at(f.x, f.y + 1, false, &log_y))) { ok = false; return; }
      if (!run_at(f.x, f.y, true, nullptr)) { ok = false; return; }
      if (m.killed) return;
      z = p->depth_out ? (m.out[p->depth_reg][2] < 0 ? 0 : (m.out[p->depth_reg][2] > 1 ? 1 : m.out[p->depth_reg][2])) : f.z;
      }
      if (st->depth_bias_modes & 1) z += st->depth_bias_units / 16777216.0f;      // (filled triangles: the units only - the scenes' triangles face the window)
      const uint64_t at = uint64_t(f.y) * t->w + uint64_t(f.x);
      const auto compare = [](uint8_t op, float a, float b) {
        return op == 0 ? false : op == 1 ? a < b : op == 2 ? a == b : op == 3 ? a <= b : op == 4 ? a > b : op == 5 ? a != b : op == 6 ? a >= b : true;
      };
      // the stencil test (one state for both faces), then the depth test; the stencil is updated by which of them failed
      const bool stencil_on = st->stencil_test && t->stencil;
      bool stencil_pass = true;
      if (stencil_on) {
        const uint8_t ref = st->stencil_reference & st->stencil_read_mask, cur = t->stencil[at] & st->stencil_read_mask;
        stencil_pass = compare(st->stencil_compare, ref, cur);
      }
      const auto update_stencil = [&](uint8_t op) {
        if (!stencil_on) return;
        const uint8_t cur = t->stencil[at];
        uint8_t v = cur;
        switch (op) {
          case 1: v = 0; break;
          case 2: v = st->stencil_reference; break;
          case 3: v = cur == 255 ? 255 : static_cast<uint8_t>(cur + 1); break;
          case 4: v = cur == 0 ? 0 : static_cast<uint8_t>(cur - 1); break;
          case 5: v = static_cast<uint8_t>(~cur); break;
          case 6: v = static_cast<uint8_t>(cur + 1); break;
          case 7: v = static_cast<uint8_t>(cur - 1); break;
          default: break;
        }
        t->stencil[at] = static_cast<uint8_t>((cur & ~st->stencil_write_mask) | (v & st->stencil_write_mask));
      };
      if (!stencil_pass) {
        update_stencil(st->stencil_fail);
        return;
      }
      if (st->depth_test && t->depth) {
        const float d = t->depth[at];
        const uint8_t op = st->custom_blend ? st->depth_compare : 3;
        if (!compare(op, z, d)) {
          update_stencil(st->stencil_depth_fail);
          return;
        }
      }
      update_stencil(st->stencil_pass);
      if (st->depth_write && t->depth) t->depth[at] = z;
      for (uint32_t c = 0; c < (t->rgba8 ? 1u : t->n); ++c)
        if (t->rgba8 || t->colors[c]) color(c, at);
      if (acc) acc->sample_passed();
    }
    void color(uint32_t c, uint64_t at) {
      static tgsi_test::TgsiMachine& m = machine();
      const bool floats = !t->rgba8 && t->colors[c]->floats;
      uint8_t* bytes = t->rgba8 ? t->rgba8 : (floats ? nullptr : t->colors[c]->rgba.data());
      float src[4], dst[4];
      for (int k = 0; k < 4; ++k) {
        const float raw = p->fsProgram ? dxbc_colors[c][k] : m.out[c][k];
        src[k] = floats ? raw : (raw < 0 ? 0 : (raw > 1 ? 1 : raw));
        dst[k] = floats ? t->colors[c]->f[at * 4 + k] : bytes[at * 4 + k] / 255.0f;
      }
      float res[4] = {src[0], src[1], src[2], src[3]};
      if (st->logic_op_enable) {
        const graphics::LogicOp op = static_cast<graphics::LogicOp>(st->logic_op);   // (a logic operation in place of blending)
        for (int k = 0; k < 4; ++k) {
          if (floats) {
            const uint32_t r = graphics::apply_logic_op(op, __builtin_bit_cast(uint32_t, src[k]), __builtin_bit_cast(uint32_t, dst[k]));
            res[k] = __builtin_bit_cast(float, r);
          } else {
            const uint8_t r = static_cast<uint8_t>(graphics::apply_logic_op(op, to8(src[k]), to8(dst[k])) & 0xFFu);
            res[k] = r / 255.0f;
          }
        }
      }
      // (per target: its own blending and mask, as AccelState::per_target says)
      AccelState::TargetBlend own;
      own.blend = st->blend;
      own.src_rgb = st->custom_blend ? st->src_rgb : 4;
      own.dst_rgb = st->custom_blend ? st->dst_rgb : 5;
      own.src_alpha = st->custom_blend ? st->src_alpha : 4;
      own.dst_alpha = st->custom_blend ? st->dst_alpha : 5;
      own.op_rgb = st->custom_blend ? st->op_rgb : 0;
      own.op_alpha = st->custom_blend ? st->op_alpha : 0;
      own.color_mask = st->custom_blend ? st->color_mask : 15;
      const AccelState::TargetBlend& tb = st->per_target && c < kAccelMaxColors ? st->targets[c] : own;
      if (tb.blend && !st->logic_op_enable) {
        const auto factor = [&](uint8_t fct, int k) {
          switch (fct) {
            case 0: return 0.0f;
            case 1: return 1.0f;
            case 2: return src[k];
            case 3: return 1 - src[k];
            case 4: return src[3];
            case 5: return 1 - src[3];
            case 6: return dst[k];
            case 7: return 1 - dst[k];
            case 8: return dst[3];
            case 9: return 1 - dst[3];
            case 10: return k == 3 ? 1.0f : (src[3] < 1 - dst[3] ? src[3] : 1 - dst[3]);
            case 11: return st->blend_constant[k == 3 ? 3 : k];
            case 12: return 1 - st->blend_constant[k == 3 ? 3 : k];
            case 13: return st->blend_constant[3];
            case 14: return 1 - st->blend_constant[3];
            default: return 1.0f;
          }
        };
        for (int k = 0; k < 4; ++k) {
          const bool alpha = k == 3;
          const uint8_t sf = alpha ? tb.src_alpha : tb.src_rgb, df = alpha ? tb.dst_alpha : tb.dst_rgb;
          const uint8_t op = alpha ? tb.op_alpha : tb.op_rgb;
          const float s = src[k] * factor(sf, k), d = dst[k] * factor(df, k);
          res[k] = op == 0 ? s + d : op == 1 ? s - d : op == 2 ? d - s : op == 3 ? (src[k] < dst[k] ? src[k] : dst[k]) : (src[k] > dst[k] ? src[k] : dst[k]);
        }
      }
      const uint8_t mask = tb.color_mask;
      for (int k = 0; k < 4; ++k) {
        if (!(mask & (1 << k))) continue;
        if (floats) t->colors[c]->f[at * 4 + k] = res[k];
        else bytes[at * 4 + k] = to8(res[k]);
      }
    }
    static tgsi_test::TgsiMachine& machine() {
      static tgsi_test::TgsiMachine m;
      return m;
    }
  };
  Sampling stage_textures;   // (the draw's textures for the stages before the fragment one: draw() sets it)
  // A vertex as a stage put it out: all its OUT registers (0 the position, 1 + n GENERIC[n] by the translator's numbering; the next stage's IN[v][r] is OUT[r]).
  struct Vtx { float r[tgsi_test::TgsiMachine::kRegs][4]; };
  using Machine = tgsi_test::TgsiMachine;
  // The register a declaration gives a semantic in a stage's text (DCL FILE[...][n], SEMANTIC or DCL FILE[n], SEMANTIC), or -1.
  static int declared(const std::string& text, const char* file, const char* semantic) {
    const std::string want = std::string("DCL ") + file + "[";
    const size_t sl = strlen(semantic);
    size_t at = 0;
    while ((at = text.find(want, at)) != std::string::npos) {
      const size_t eol = text.find('\n', at);
      const std::string line = text.substr(at, eol == std::string::npos ? std::string::npos : eol - at);
      at = eol == std::string::npos ? text.size() : eol;
      const size_t comma = line.find(", ");
      if (comma == std::string::npos || line.compare(comma + 2, sl, semantic) != 0) continue;
      const char next = comma + 2 + sl < line.size() ? line[comma + 2 + sl] : 0;
      if (next && next != ',' && next != '[') continue;
      size_t b = want.size();
      if (line.compare(b, 2, "][") == 0) b += 2;
      return atoi(line.c_str() + b);
    }
    return -1;
  }
  static int property(const std::string& text, const char* name) {
    const size_t at = text.find(std::string("PROPERTY ") + name + " ");
    return at == std::string::npos ? -1 : atoi(text.c_str() + at + 10 + strlen(name));
  }
  static int named_property(const std::string& text, const char* name, const char* const* names, int count) {
    const size_t at = text.find(std::string("PROPERTY ") + name + " ");
    if (at == std::string::npos) return -1;
    const std::string rest = text.substr(at + 10 + strlen(name), text.find('\n', at) - at - 10 - strlen(name));
    for (int i = 0; i < count; ++i) if (rest == names[i]) return i;
    return -1;
  }
  bool stage_machine(Machine& m, const float* cf, uint32_t rows) {
    for (uint32_t r = 0; r < rows; ++r)
      for (int k = 0; k < 4; ++k) m.cst[r][k] = cf[r * 4 + k];
    m.textures = &stage_textures;
    return true;
  }
  static void set_sv(Machine& m, const std::string& text, const char* semantic, uint32_t value) {
    const int i = declared(text, "SV", semantic);
    if (i >= 0 && i < 8) m.sv[i][0] = m.sv[i][1] = m.sv[i][2] = m.sv[i][3] = __builtin_bit_cast(float, value);
  }
  bool fail_stage(const std::string& text) {
    if (getenv("TGSI_TRACE")) printf("%s\n", text.c_str());
    ++refused;
    return false;
  }
  // The same two stages run as the DXBC programs through D3d9Program.
  bool geometry_dxbc(const Prog& p, const float* cf, const uint32_t rows, const Vtx* const* in, uint32_t n, uint32_t primitive_id, std::vector<std::vector<Vtx>>* out) {
    (void)rows;
    graphics::GeometryInputData input;
    input.primitive_id = primitive_id;
    for (uint32_t v = 0; v < n && v < graphics::kMaxGeometryInputVertices; ++v) {
      input.position[v] = {in[v]->r[0][0], -in[v]->r[0][1], in[v]->r[0][2], in[v]->r[0][3]};
      for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i)
        input.varying[v][i] = {in[v]->r[1 + i][0], in[v]->r[1 + i][1], in[v]->r[1 + i][2], in[v]->r[1 + i][3]};
    }
    const uint32_t inst = p.gsProgram->geometry_instances() ? p.gsProgram->geometry_instances() : 1;
    for (uint32_t k = 0; k < inst; ++k) {
      input.instance_id = k;
      graphics::GeometryOutputData go;
      p.gsProgram->run_geometry(input, reinterpret_cast<const uint8_t*>(cf), &go);
      std::vector<Vtx> strip;
      for (uint32_t e = 0; e < go.count; ++e) {
        if (go.restart[e]) strip.clear();
        Vtx v;
        v.r[0][0] = go.vertex[e].position.x; v.r[0][1] = -go.vertex[e].position.y; v.r[0][2] = go.vertex[e].position.z; v.r[0][3] = go.vertex[e].position.w;
        if (p.psize >= 0) v.r[p.psize][0] = go.vertex[e].point_size;
        for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) {
          const graphics::Vec4 a = go.vertex[e].varying[i];
          v.r[1 + i][0] = a.x; v.r[1 + i][1] = a.y; v.r[1 + i][2] = a.z; v.r[1 + i][3] = a.w;
        }
        strip.push_back(v);
        const size_t c = strip.size();
        switch (p.gsProgram->geometry_output()) {
          case graphics::GeometryTopology::PointList: out->push_back({v}); break;
          case graphics::GeometryTopology::LineStrip: if (c >= 2) out->push_back({strip[c - 2], v}); break;
          default:
            if (c >= 3) {
              if ((c - 3) % 2 == 0) out->push_back({strip[c - 3], strip[c - 2], v});
              else out->push_back({strip[c - 2], strip[c - 3], v});
            }
            break;
        }
      }
    }
    return true;
  }
  bool tessellation_dxbc(allocators::IAllocator& alloc, const Prog& p, const float* cf, uint32_t rows, const Vtx* const* in, uint32_t n, uint32_t primitive_id,
                         std::vector<std::vector<Vtx>>* out) {
    (void)rows;
    graphics::HullInputData hin;
    hin.control_points = n;
    hin.primitive_id = primitive_id;
    for (uint32_t v = 0; v < n && v < graphics::kMaxPatchControlPoints; ++v) {
      hin.position[v] = {in[v]->r[0][0], -in[v]->r[0][1], in[v]->r[0][2], in[v]->r[0][3]};
      for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i)
        hin.varying[v][i] = {in[v]->r[1 + i][0], in[v]->r[1 + i][1], in[v]->r[1 + i][2], in[v]->r[1 + i][3]};
    }
    graphics::HullOutputData hout;
    p.tcsProgram->run_hull(hin, reinterpret_cast<const uint8_t*>(cf), &hout);
    graphics::Tessellator tess(alloc);
    if (!tess.tessellate(p.tcsProgram->tess_domain(), p.tcsProgram->tess_partitioning(), p.tcsProgram->tess_output(), hout.outer, hout.inner)) return true;
    std::vector<Vtx> made;
    const auto domain = p.tcsProgram->tess_domain();
    for (const graphics::Tessellator::Point& pt : tess.points()) {
      const float w = domain == graphics::TessDomain::Triangle ? 1.0f - pt.u - pt.v : 0.0f;
      graphics::ShaderIo io = {};
      p.tesProgram->run_domain(hout, pt.u, pt.v, w < 0 ? 0.0f : w, reinterpret_cast<const uint8_t*>(cf), &io);
      Vtx v;
      v.r[0][0] = io.position.x; v.r[0][1] = -io.position.y; v.r[0][2] = io.position.z; v.r[0][3] = io.position.w;
      for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) {
        const graphics::Vec4 a = io.varying[i];
        v.r[1 + i][0] = a.x; v.r[1 + i][1] = a.y; v.r[1 + i][2] = a.z; v.r[1 + i][3] = a.w;
      }
      if (p.psize >= 0) v.r[p.psize][0] = io.point_size;
      made.push_back(v);
    }
    const uint32_t per = p.tcsProgram->tess_output() == graphics::TessOutput::Point ? 1 : p.tcsProgram->tess_output() == graphics::TessOutput::Line ? 2 : 3;
    const ArrayView<const uint16_t> ix = tess.indices();
    for (uint64_t i = 0; i + per <= ix.size(); i += per) {
      std::vector<Vtx> prim;
      for (uint32_t k = 0; k < per; ++k) prim.push_back(made.at(ix[i + k]));
      out->push_back(prim);
    }
    return true;
  }
  // The geometry stage over one primitive: the primitives it makes (vertex lists of 1, 2 or 3).
  bool geometry(const Prog& p, const float* cf, uint32_t rows, const Vtx* const* in, uint32_t n, uint32_t primitive_id, std::vector<std::vector<Vtx>>* out) {
    static const char* const kOut[] = {"POINTS", "LINE_STRIP", "TRIANGLE_STRIP"};
    const int topology = named_property(p.gs, "GS_OUTPUT_PRIMITIVE", kOut, 3);
    const int invocations = property(p.gs, "GS_INVOCATIONS");
    const int max_vertices = property(p.gs, "GS_MAX_OUTPUT_VERTICES");
    for (int inv = 0; inv < (invocations > 0 ? invocations : 1); ++inv) {
      static Machine m;
      m = Machine();
      stage_machine(m, cf, rows);
      for (uint32_t v = 0; v < n; ++v) memcpy(m.in2[v], in[v]->r, sizeof in[v]->r);
      set_sv(m, p.gs, "INVOCATIONID", static_cast<uint32_t>(inv));
      const int pin = declared(p.gs, "IN", "PRIM_ID");      // (an input in the geometry stage)
      if (pin >= 0) m.in[pin][0] = __builtin_bit_cast(float, primitive_id);
      if (!m.run(p.gs)) return fail_stage(p.gs);
      std::vector<Vtx> strip;
      for (size_t e = 0; e < m.emitted.size() && static_cast<int>(e) < max_vertices; ++e) {
        if (m.emitted[e].cut) strip.clear();
        Vtx v;
        memcpy(v.r, m.emitted[e].out, sizeof v.r);
        strip.push_back(v);
        const size_t k = strip.size();
        if (topology == 0) out->push_back({v});
        else if (topology == 1 && k >= 2) out->push_back({strip[k - 2], v});
        else if (topology == 2 && k >= 3) {
          if ((k - 3) % 2 == 0) out->push_back({strip[k - 3], strip[k - 2], v});
          else out->push_back({strip[k - 2], strip[k - 3], v});
        }
      }
    }
    return true;
  }
  // The tessellation stages over one patch: the primitives the evaluation stage's vertices make.
  bool tessellation(allocators::IAllocator& alloc, const Prog& p, const float* cf, uint32_t rows, const Vtx* const* in, uint32_t n, uint32_t primitive_id, std::vector<std::vector<Vtx>>* out) {
    const int cps = property(p.tcs, "TCS_VERTICES_OUT");
    if (cps < 1 || cps > 32) return fail_stage(p.tcs);
    // the control stage: the invocations side by side, each to its next BARRIER in turn, with the outputs (OUT[v][r] and the patch registers) shared
    static Machine acc;
    acc = Machine();
    static std::vector<Machine> ms;
    ms.resize(static_cast<size_t>(cps));
    for (int inv = 0; inv < cps; ++inv) {
      Machine& m = ms[static_cast<size_t>(inv)];
      m = Machine();
      m.stop_at_barrier = true;
      stage_machine(m, cf, rows);
      for (uint32_t v = 0; v < n; ++v) memcpy(m.in2[v], in[v]->r, sizeof in[v]->r);
      set_sv(m, p.tcs, "INVOCATIONID", static_cast<uint32_t>(inv));
      set_sv(m, p.tcs, "PRIM_ID", primitive_id);
    }
    for (int round = 0; round < 64; ++round) {
      bool waiting = false;
      for (int inv = 0; inv < cps; ++inv) {
        Machine& m = ms[static_cast<size_t>(inv)];
        if (round > 0 && !m.at_barrier) continue;
        memcpy(m.out2, acc.out2, sizeof m.out2);
        memcpy(m.out, acc.out, sizeof m.out);
        if (!(round == 0 ? m.run(p.tcs) : m.resume())) return fail_stage(p.tcs);
        memcpy(acc.out2, m.out2, sizeof m.out2);
        memcpy(acc.out, m.out, sizeof m.out);
        waiting = waiting || m.at_barrier;
      }
      if (!waiting) break;
    }
    const int outer_reg = declared(p.tcs, "OUT", "TESSOUTER"), inner_reg = declared(p.tcs, "OUT", "TESSINNER");
    if (outer_reg < 0 || inner_reg < 0) return fail_stage(p.tcs);
    float outer[4], inner[2];
    for (int k = 0; k < 4; ++k) outer[k] = acc.out[outer_reg][k];
    for (int k = 0; k < 2; ++k) inner[k] = acc.out[inner_reg][k];
    const int mode = property(p.tes, "TES_PRIM_MODE"), spacing = property(p.tes, "TES_SPACING"), cw = property(p.tes, "TES_VERTEX_ORDER_CW"), points = property(p.tes, "TES_POINT_MODE");
    const graphics::TessDomain domain = mode == 1 ? graphics::TessDomain::Isoline : mode == 7 ? graphics::TessDomain::Quad : graphics::TessDomain::Triangle;
    const graphics::TessPartitioning part = spacing == 0 ? graphics::TessPartitioning::FractionalOdd : spacing == 1 ? graphics::TessPartitioning::FractionalEven : graphics::TessPartitioning::Integer;
    const graphics::TessOutput output = points == 1 ? graphics::TessOutput::Point : domain == graphics::TessDomain::Isoline ? graphics::TessOutput::Line : cw == 1 ? graphics::TessOutput::TriangleCw : graphics::TessOutput::TriangleCcw;
    graphics::Tessellator tess(alloc);
    if (!tess.tessellate(domain, part, output, outer, inner)) return true;      // (culled)
    std::vector<Vtx> made;
    for (const graphics::Tessellator::Point& pt : tess.points()) {
      static Machine m;
      m = Machine();
      stage_machine(m, cf, rows);
      for (int v = 0; v < cps; ++v) memcpy(m.in2[v], acc.out2[v], sizeof acc.out2[v]);
      memcpy(m.in, acc.out, sizeof m.in);      // (the patch registers: the same numbers in both stages)
      const float w = domain == graphics::TessDomain::Triangle ? 1.0f - pt.u - pt.v : 0.0f;
      const int c = declared(p.tes, "SV", "TESSCOORD");
      if (c >= 0) { m.sv[c][0] = pt.u; m.sv[c][1] = pt.v; m.sv[c][2] = w < 0 ? 0.0f : w; m.sv[c][3] = 0; }
      set_sv(m, p.tes, "PRIM_ID", primitive_id);
      if (!m.run(p.tes)) return fail_stage(p.tes);
      Vtx v;
      memcpy(v.r, m.out, sizeof v.r);
      made.push_back(v);
    }
    const uint32_t per = output == graphics::TessOutput::Point ? 1 : output == graphics::TessOutput::Line ? 2 : 3;
    const ArrayView<const uint16_t> ix = tess.indices();
    for (uint64_t i = 0; i + per <= ix.size(); i += per) {
      std::vector<Vtx> prim;
      for (uint32_t k = 0; k < per; ++k) prim.push_back(made.at(ix[i + k]));
      out->push_back(prim);
    }
    return true;
  }
  bool predicated_out() const { return conditional_active && (conditional_inverted ? conditional_pass : !conditional_pass); }
  bool begin_conditional_render(uint32_t query, bool inverted) override {
    if (!query_support || !query || query > queries.size() || queries[query - 1].open) return false;
    conditional_active = true;
    conditional_inverted = inverted;
    conditional_pass = queries[query - 1].result != 0;
    return true;
  }
  void end_conditional_render() override { conditional_active = false; }
  bool draw(uint32_t target, uint32_t program, const AccelState& st, ConstByteView vertices, uint32_t count, ConstByteView constants) override {
    if (predicated_out()) return true;
    Tgt& tg = tgts.at(target - 1);
    Surfaces s;
    s.w = tg.w;
    s.h = tg.h;
    s.n = 1;
    s.rgba8 = tg.rgba.data();
    s.depth = tg.depth.data();
    s.stencil = tg.stencil.data();
    return render(s, program, st, vertices, count, constants);
  }
  bool render(Surfaces& t, uint32_t program, const AccelState& st, ConstByteView vertices, uint32_t count, ConstByteView constants) {
    ++draws;
    const Prog& p = progs.at(program - 1);
    const float* vf = reinterpret_cast<const float*>(vertices.data());
    const float* cf = reinterpret_cast<const float*>(constants.data());
    const uint32_t rows = static_cast<uint32_t>(constants.size() / 16);
    // (instancing: the vertices again for each instance, the per-instance attributes from after the vertices, INSTANCEID the instance)
    const uint32_t instances = st.instances ? st.instances : 1;
    uint32_t per_vertex = 0, per_instance = 0;
    for (uint32_t a = 0; a < p.attributes; ++a) ((st.instanced >> a) & 1 ? per_instance : per_vertex)++;
    const uint32_t vertices_once = count;
    count *= instances;
    std::vector<gpu::RVertex> vs(count);
    std::vector<Vtx> vouts(count);
    stage_textures.acc = this;
    stage_textures.st = &st;
    for (uint32_t v = 0; v < count; ++v) {
      const uint32_t vertex = v % vertices_once, instance = v / vertices_once;
      if (p.vsProgram) {
        graphics::Vec4 attrs[graphics::kMaxVertexAttributes] = {};
        uint32_t pv = 0, pi = 0;
        for (uint32_t a = 0; a < p.attributes && a < graphics::kMaxVertexAttributes; ++a) {
          const bool inst = (st.instanced >> a) & 1;
          const uint64_t at = inst ? (uint64_t{vertices_once} * per_vertex + uint64_t{instance} * per_instance + pi++) * 4 : (uint64_t{vertex} * per_vertex + pv++) * 4;
          attrs[a] = {vf[at], vf[at + 1], vf[at + 2], vf[at + 3]};
        }
        graphics::VertexContext vc;
        vc.vertex_id = vertex;
        vc.instance_id = instance;
        graphics::ShaderIo io = {};
        p.vsProgram->run_vertex_ex(attrs, reinterpret_cast<const uint8_t*>(cf), vc, &io);
        vs[v].point_size = p.psize >= 0 ? io.point_size : (st.points ? st.point_size : 1.0f);
        vs[v].pos[0] = io.position.x, vs[v].pos[1] = -io.position.y, vs[v].pos[2] = io.position.z, vs[v].pos[3] = io.position.w;
        for (uint32_t i = 0; i < p.varyings && i < graphics::kMaxVaryings; ++i) {
          const graphics::Vec4 a = io.varying[i];
          vs[v].var[i * 4 + 0] = a.x, vs[v].var[i * 4 + 1] = a.y, vs[v].var[i * 4 + 2] = a.z, vs[v].var[i * 4 + 3] = a.w;
        }
        for (uint32_t j = 0; j < 8; ++j) vs[v].var[p.varyings * 4 + j] = io.distance[j];
        memcpy(vouts[v].r[0], vs[v].pos, 16);
        for (uint32_t i = 0; i < p.varyings + 2; ++i) memcpy(vouts[v].r[1 + i], &vs[v].var[i * 4], 16);
        if (p.psize >= 0) vouts[v].r[p.psize][0] = io.point_size;
        continue;
      }
      static Machine m;
      m = Machine();
      stage_machine(m, cf, rows);
      uint32_t pv = 0, pi = 0;
      for (uint32_t a = 0; a < p.attributes; ++a) {
        const bool inst = (st.instanced >> a) & 1;
        const uint64_t at = inst ? (uint64_t{vertices_once} * per_vertex + uint64_t{instance} * per_instance + pi++) * 4 : (uint64_t{vertex} * per_vertex + pv++) * 4;
        for (int k = 0; k < 4; ++k) m.in[a][k] = vf[at + k];
      }
      set_sv(m, p.vs, "INSTANCEID", instance);
      if (!m.run(p.vs)) { if (getenv("TGSI_TRACE")) printf("%s\n", p.vs.c_str()); ++refused; return false; }
      memcpy(vouts[v].r, m.out, sizeof vouts[v].r);
      vs[v].point_size = p.psize >= 0 ? m.out[p.psize][0] : (st.points ? st.point_size : 1.0f);
      for (int k = 0; k < 4; ++k) vs[v].pos[k] = m.out[0][k];
      for (uint32_t i = 0; i < p.varyings + 2; ++i)      // (and the clip distances after them)
        for (int k = 0; k < 4; ++k) vs[v].var[i * 4 + k] = m.out[1 + i][k];
    }
    // the geometry and tessellation stages: the primitives the rasterizer gets
    std::vector<std::vector<Vtx>> prims;
    const bool staged = !p.gs.empty() || !p.tes.empty();
    if (staged) {
      static const uint32_t kPer[6] = {3, 2, 1, 0, 4, 6};
      const uint32_t per = st.topology == 3 ? st.patch_vertices : kPer[st.topology];
      if (per == 0 || per > 32) { ++refused; return false; }
      Allocator alloc;
      uint32_t id = 0;
      uint32_t gs_id = 0;      // (after tessellation the geometry stage counts the primitives of the whole draw, not of each patch)
      for (uint32_t first = 0; first + per <= count; first += per, ++id) {
        const Vtx* in[32];
        for (uint32_t k = 0; k < per; ++k) in[k] = &vouts[first + k];
        std::vector<std::vector<Vtx>> mid;
        if (!p.tes.empty()) {
          if (!(p.tesProgram ? tessellation_dxbc(alloc, p, cf, rows, in, per, id, &mid) : tessellation(alloc, p, cf, rows, in, per, id, &mid))) return false;
        } else {
          std::vector<Vtx> prim;
          for (uint32_t k = 0; k < per; ++k) prim.push_back(*in[k]);
          mid.push_back(prim);
        }
        if (p.gs.empty()) {
          for (auto& m : mid) prims.push_back(m);
          continue;
        }
        for (size_t q = 0; q < mid.size(); ++q) {
          const Vtx* gin[6];
          for (size_t k = 0; k < mid[q].size() && k < 6; ++k) gin[k] = &mid[q][k];
          if (!(p.gsProgram ? geometry_dxbc(p, cf, rows, gin, static_cast<uint32_t>(mid[q].size()), p.tes.empty() ? id : gs_id++, &prims)
                            : geometry(p, cf, rows, gin, static_cast<uint32_t>(mid[q].size()), p.tes.empty() ? id : gs_id++, &prims)))
            return false;
        }
      }
    }
    gpu::RasterState rs;
    rs.vp_x = static_cast<int32_t>(st.vp_x);
    rs.vp_y = static_cast<int32_t>(st.vp_y);
    rs.vp_w = static_cast<int32_t>(st.vp_w);
    rs.vp_h = static_cast<int32_t>(st.vp_h);
    rs.depth_near = st.depth_near;
    rs.depth_far = st.depth_far;
    rs.target_w = static_cast<int32_t>(t.w);
    rs.target_h = static_cast<int32_t>(t.h);
    if (st.scissor) { rs.sc_x = st.sc_x; rs.sc_y = st.sc_y; rs.sc_w = static_cast<int32_t>(st.sc_w); rs.sc_h = static_cast<int32_t>(st.sc_h); }
    else { rs.sc_x = rs.sc_y = 0; rs.sc_w = static_cast<int32_t>(t.w); rs.sc_h = static_cast<int32_t>(t.h); }
    rs.cull = st.cull;
    rs.front_ccw = st.front_ccw;
    rs.depth_clip = !st.depth_clamp;
    rs.nvar = (p.varyings + 2) * 4;
    rs.clip_z_zero_to_one = true;
    rs.flat_first = !st.provoking_last;
    rs.max_point_size = st.point_max > 1.0f ? st.point_max : 1.0f;
    rs.line_width = st.line_mode == 2 ? 1.4f : 1.0f;
    for (uint32_t i = 0; i < p.varyings && i < 16; ++i)
      for (int k = 0; k < 4; ++k) rs.flat[i * 4 + k] = p.flat[i];
    Pixels px;
    px.acc = this;
    px.t = &t;
    px.p = &p;
    px.st = &st;
    px.constants = cf;
    px.const_rows = rows;
    px.sampling.acc = this;
    px.sampling.st = &st;
    uint32_t prim_id = 0;
    const auto draw_triangle_fill = [&](const gpu::RVertex& a, const gpu::RVertex& b, const gpu::RVertex& c) {
      const auto front_of = [&]() {
        const float iwa = a.pos[3] != 0 ? 1 / a.pos[3] : 0, iwb = b.pos[3] != 0 ? 1 / b.pos[3] : 0, iwc = c.pos[3] != 0 ? 1 / c.pos[3] : 0;
        const float ax = a.pos[0] * iwa * rs.vp_w, ay = a.pos[1] * iwa * rs.vp_h, bx = b.pos[0] * iwb * rs.vp_w, by = b.pos[1] * iwb * rs.vp_h,
                    cx = c.pos[0] * iwc * rs.vp_w, cy = c.pos[1] * iwc * rs.vp_h;
        const float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        return rs.front_ccw ? area > 0 : area < 0;
      };
      const bool front = front_of();
      const uint8_t mode = st.separate_fill && !front ? st.back_fill_mode : st.fill_mode;
      if (mode == 0) {
        gpu::draw_triangle(rs, a, b, c, px);
        return;
      }
      if ((rs.cull & 1) && front) return;
      if ((rs.cull & 2) && !front) return;
      if (mode == 1) {
        if (a.edge) gpu::draw_line(rs, a, b, px);
        if (b.edge) gpu::draw_line(rs, b, c, px);
        if (c.edge) gpu::draw_line(rs, c, a, px);
      } else {
        if (a.edge) gpu::draw_point(rs, a, px);
        if (b.edge) gpu::draw_point(rs, b, px);
        if (c.edge) gpu::draw_point(rs, c, px);
      }
    };
    if (staged) {
      for (const std::vector<Vtx>& prim : prims) {
        gpu::RVertex rv[3];
        for (size_t k = 0; k < prim.size() && k < 3; ++k) {
          for (int c = 0; c < 4; ++c) rv[k].pos[c] = prim[k].r[0][c];
          rv[k].point_size = p.psize >= 0 ? prim[k].r[p.psize][0] : (st.points ? st.point_size : 1.0f);
          for (uint32_t i = 0; i < p.varyings + 2; ++i)
            for (int c = 0; c < 4; ++c) rv[k].var[i * 4 + c] = prim[k].r[1 + i][c];
        }
        px.primitive_id = prim_id++;
        if (prim.size() == 3) draw_triangle_fill(rv[0], rv[1], rv[2]);
        else if (prim.size() == 2) gpu::draw_line(rs, rv[0], rv[1], px);
        else if (prim.size() == 1) gpu::draw_point(rs, rv[0], px);
      }
    } else if (st.topology == 0) for (uint32_t v = 0; v + 2 < count; v += 3) { px.primitive_id = prim_id++; draw_triangle_fill(vs[v], vs[v + 1], vs[v + 2]); }
    else if (st.topology == 1) for (uint32_t v = 0; v + 1 < count; v += 2) { px.primitive_id = prim_id++; gpu::draw_line(rs, vs[v], vs[v + 1], px); }
    else for (uint32_t v = 0; v < count; ++v) { px.primitive_id = prim_id++; gpu::draw_point(rs, vs[v], px); }
    if (!px.ok) { if (getenv("TGSI_TRACE")) printf("%s\n", p.fs.c_str()); ++refused; }
    return px.ok;
  }
  bool read_color(uint32_t target, ByteView rgba) override {
    Tgt& t = tgts.at(target - 1);
    if (rgba.size() != t.rgba.size()) return false;
    memcpy(rgba.data(), t.rgba.data(), t.rgba.size());
    return true;
  }
  uint32_t begin_query(bool predicate) override {
    if (!query_support) return 0;
    Query q;
    q.predicate = predicate;
    q.open = true;
    queries.push_back(q);
    const uint32_t handle = static_cast<uint32_t>(queries.size());
    open_queries.push_back(handle);
    return handle;
  }
  bool end_query(uint32_t query) override {
    if (!query || query > queries.size() || !queries[query - 1].open) return false;
    Query& q = queries[query - 1];
    q.open = false;
    q.result = q.predicate ? (q.samples ? 1 : 0) : q.samples;
    for (uint64_t i = 0; i < open_queries.size(); ++i)
      if (open_queries[i] == query) {
        open_queries.erase(open_queries.begin() + static_cast<std::ptrdiff_t>(i));
        break;
      }
    return true;
  }
  bool query_result(uint32_t query, uint64_t* value) override {
    if (!query || query > queries.size() || queries[query - 1].open || !value) return false;
    *value = queries[query - 1].result;
    return true;
  }
  void destroy_query(uint32_t query) override {
    if (!query || query > queries.size()) return;
    queries[query - 1].open = false;
    for (uint64_t i = 0; i < open_queries.size(); ++i)
      if (open_queries[i] == query) {
        open_queries.erase(open_queries.begin() + static_cast<std::ptrdiff_t>(i));
        break;
      }
  }
  void sample_passed() {
    for (uint32_t h : open_queries)
      if (h && h <= queries.size() && queries[h - 1].open) ++queries[h - 1].samples;
  }
};

}  // namespace webgl
