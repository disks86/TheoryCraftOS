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

// The 3D test's cube drawn the way an OpenGL program is: through the kernel's GL (src/OpenGl), with the calls opengl32.dll's D3DKMT services make - a context and a window surface
// of the renderer's own process in the GlService, the GL command stream (GlStream.hpp: the words the library's entry points write) run by GlService::execute, the frame
// shown with a swap and read with read_front (what the window gets). So the kernel side of OpenGL - the stream decoder, GlApi, the GLSL front end, the rasterizer and the
// surface - is what the frames exercise. The program's memory the stream points into is the renderer's own buffers, reached through ClientMemory (below), never raw addresses.
//
// The frame is always read back ("readback" is the swap and read_front); the GPU time comes from a GL_TIME_ELAPSED query (or the host clock on the CPU renderer).
#pragma once
#include "Desktop/CubeRenderer.hpp"
#include "Kernel/Dxgkrnl/KernelClients.hpp"
#include "OpenGl/GlService.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace desktop {

class GlCubeRenderer final : public ICubeRenderer {
 public:
  // `pid` is the process the GL knows this renderer as and the reserved Dxgkrnl kernel-client id it is to the kernel-mode driver;
  // everything it holds there goes when the renderer closes. `kernel` may be null when there is no Dxgkrnl kernel.
  GlCubeRenderer(allocators::IAllocator& allocator, opengl::GlService& service, uint64_t pid, dxgk::Kernel* kernel = nullptr);
  ~GlCubeRenderer();
  GlCubeRenderer(const GlCubeRenderer&) = delete;
  GlCubeRenderer& operator=(const GlCubeRenderer&) = delete;

  // The cube's transform for GL's clip space (+y up, the picture's top row last in GL's own buffer).
  static graphics::Mat4 transform(float angle, float aspect);

  // A context, a surface of this size, the programs, buffers and the logo texture. False (and nothing held) if the GL refuses anything essential; the logo is best effort.
  // GL's default framebuffer has one sample per pixel, so only samples == 1 is accepted.
  bool open(uint32_t width, uint32_t height, uint32_t samples = 1);
  void close();

  CubeApi api() const override { return CubeApi::OpenGL; }
  bool is_open() const override { return open_; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  // Whether the last frame's draws ran on the 3D hardware (the kernel GL's accelerator), and its name then.
  bool accelerated() const override { return accelerated_; }
  const char* device_name() const override { return accelerated_ && accelerator_ ? accelerator_ : "kernel GL (CPU renderer)"; }
  bool texture_available() const override { return texture_available_; }
  bool last_textured() const override { return last_textured_; }
  uint32_t supported_samples() const override { return 1; }
  void set_cube_count(uint32_t count) override;
  uint32_t cube_count() const override { return cube_count_; }
  void capabilities(CubeCapabilities* out) const override;
  bool render(float angle, bool textured, CubeFrameTimes* times, bool read_back) override;
  bool render(float angle, bool textured, CubeFrameTimes* times) { return render(angle, textured, times, true); }
  bool shareable() const override { return false; }
  bool acquire_target(graphics::IGraphicsDevice**, graphics::IImage**) override { return false; }
  void release_target() override {}
  bool fetch_picture() override { return open_ && read_front(); }
  const graphics::Surface& picture() const override { return picture_; }

  // The GL's own words about the last shader or program that failed to build (empty when none did).
  StringView build_log() const { return StringView(log_.view()); }

  // The memory of "the program" as the GL stream sees it: views registered with the renderer, each at an address of its own (a made-up one: the numbers only select a
  // view and an offset in it, and anything outside the views is refused, as an unmapped page would be).
  class ClientMemory final : public opengl::IClientMemory {
   public:
    static constexpr uint32_t kMaxRegions = 12;
    static constexpr uint64_t kAllocatedBytes = 4096;
    // The address the GL is to be given for the view (0 when no slot is free).
    uint64_t add(ConstByteView bytes);
    uint64_t add_writable(ByteView bytes);
    void clear() { count_ = 0; }
    // The GL's own strings (glGetString, glGetStringi) live in a buffer of their own, above the regions: it is kept across clear() (the GL's addresses stay valid) and
    // is reused after the context is gone (reset_allocations()).
    uint64_t allocate(uint64_t bytes) override;
    void release(uint64_t, uint64_t) override {}
    void reset_allocations() { allocated_used_ = 0; }
    bool read(uint64_t address, ByteView out) override;
    bool write(uint64_t address, ConstByteView data) override;

   private:
    struct Region {
      ConstByteView bytes;
      ByteView writable;   // empty: read only
    };
    static constexpr uint64_t kSpacing = uint64_t{1} << 32;   // region n starts at (n + 1) << 32
    static constexpr uint64_t kAllocatedBase = uint64_t{1} << 62;
    bool find(uint64_t address, uint64_t size, uint32_t* region, uint64_t* offset) const;
    Region regions_[kMaxRegions];
    uint32_t count_ = 0;
    uint8_t allocated_[kAllocatedBytes] = {};
    uint64_t allocated_used_ = 0;
  };

 private:
  class Commands;
  using C = Commands;   // (the argument makers read short: C::u, C::i, C::f, C::p)
  bool build_program(StringView vertex, StringView fragment, bool textured, uint32_t* program, int32_t* mvp_location);
  bool create_buffers();
  bool create_logo();
  void query_info();
  uint64_t submit(Commands& commands, bool* ok);
  bool read_front();

  allocators::IAllocator& allocator_;
  opengl::GlService& service_;
  dxgk::Kernel* kernel_ = nullptr;
  uint64_t pid_;
  dxgk::KernelClient client_;
  bool open_ = false;
  uint32_t context_ = 0;
  uint32_t width_ = 0, height_ = 0;
  uint32_t colored_program_ = 0, textured_program_ = 0;
  int32_t colored_mvp_ = -1, textured_mvp_ = -1;
  uint32_t colored_vertices_ = 0, textured_vertices_ = 0, indices_ = 0, logo_ = 0;
  uint32_t cube_count_ = 1;
  uint32_t time_query_ = 0;
  uint64_t time_result_ = 0;
  bool texture_available_ = false, last_textured_ = false;
  bool accelerated_ = false;
  const char* accelerator_ = nullptr;
  uint64_t gpu_draws_ = 0;
  uint32_t gl_major_ = 0, gl_minor_ = 0, gl_extensions_ = 0, gl_max_samples_ = 1;
  uint32_t max_texture_size_ = 0, max_texture_units_ = 0, max_draw_buffers_ = 0, max_vertex_attribs_ = 0;
  FixedString<96> gl_version_, gl_renderer_;
  ClientMemory memory_;
  ByteBuffer log_;
  graphics::Surface picture_;
  graphics::Mat4 cube_matrices_[kMaxCubes] = {};
};

}  // namespace desktop
