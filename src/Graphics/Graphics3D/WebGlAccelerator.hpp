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

// Runs the draws of WebGL (and WebGPU) on the machine's 3D device: an webgl::IAccelerator over a graphics::IGraphicsDevice. The browser's canvas contexts keep
// their picture in a device color/depth image pair between draws and read it back only when the CPU needs it (see WebGl/Accelerator.hpp).
//
// A device that cannot take TGSI shaders (the VMware SVGA3D device wants Direct3D bytecode, the Raspberry Pi's V3D has fixed QPU programs) refuses every program,
// and the contexts then draw on the CPU: the choice is made per draw by whether the device accepted the shaders, never by a list of device names.
#pragma once
#include "Utility/RangeAllocator.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"
#include "WebGl/Accelerator.hpp"

namespace graphics {

class WebGlAccelerator final : public webgl::IAccelerator {
 public:
  // `device` must be an accelerated one (SystemGraphics::accelerated()) and outlive this object, and nothing else may use it while a canvas draws.
  WebGlAccelerator(IGraphicsDevice& device, allocators::IAllocator& allocator);
  ~WebGlAccelerator();

  const char* name() const override { return device_.info().name; }
  webgl::AccelLimits limits() const override;
  uint32_t create_program(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures) override;
  uint32_t create_program_stages(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures, const webgl::AccelStages& stages) override;
  void destroy_program(uint32_t program) override;
  uint32_t create_texture(uint32_t w, uint32_t h) override;
  uint32_t create_texture_float(uint32_t w, uint32_t h) override;
  bool write_texture_float(uint32_t texture, ConstByteView rgba32f) override;
  void destroy_texture(uint32_t texture) override;
  bool write_texture(uint32_t texture, ConstByteView rgba) override;
  uint32_t create_target(uint32_t w, uint32_t h) override;
  void destroy_target(uint32_t target) override;
  bool clear(uint32_t target, bool color, const float rgba[4], bool depth, float depth_value) override;
  bool draw(uint32_t target, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) override;
  uint32_t keep_vertices(ConstByteView vertices) override;
  void release_vertices(uint32_t kept) override;
  SharedPointer<ShownPicture> show_target(uint32_t target, const SharedPointer<ShownPicture>& into) override;
  bool read_color(uint32_t target, ByteView rgba) override;
  bool write_color(uint32_t target, ConstByteView rgba) override;
  bool write_depth(uint32_t target, ConstByteView depth) override;
  bool read_depth(uint32_t target, ByteView depth) override;
  uint32_t create_image(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t levels) override;
  bool write_image(uint32_t image, uint32_t level, ConstByteView pixels) override;
  uint32_t create_layered(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind) override;
  uint32_t create_image_layers(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelFormat format) override;
  bool write_image_layer(uint32_t image, uint32_t layer, ConstByteView pixels) override;
  bool read_image_layer(uint32_t image, uint32_t layer, ByteView pixels) override;
  bool write_layer(uint32_t image, uint32_t layer, ConstByteView rgba) override;
  bool read_image(uint32_t image, ByteView pixels) override;
  bool takes_blocks(webgl::AccelBlocks blocks) const override;
  const char* last_failure() const override { return failure_; }
  uint32_t create_texture_levels(const webgl::AccelTextureDesc& desc) override;
  bool write_level(uint32_t texture, uint32_t level, uint32_t layer, ConstByteView data) override;
  bool clear_images(const webgl::AccelAttachments& a, bool color, const float rgba[4], bool depth, float depth_value) override;
  bool draw_images(const webgl::AccelAttachments& a, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) override;

 private:
  // A pipeline of a program for one state: the pipeline state of an AccelState packed into a key.
  struct Variant {
    uint64_t key = 0, key2 = 0;
    float bias_slope = 0, bias_units = 0;
    bool per_target = false;
    webgl::AccelState::TargetBlend targets[webgl::kAccelMaxColors] = {};
    IPipeline* pipeline = nullptr;
  };
  struct Program {
    explicit Program(allocators::IAllocator& a) : variants(a), gs_text(a), tcs_text(a), tes_text(a) {}
    IShaderModule* vs = nullptr;
    IShaderModule* fs = nullptr;
    IShaderModule* gs = nullptr;    // the geometry stage, or nullptr
    IShaderModule* hs = nullptr;    // the tessellation stages (both or neither)
    IShaderModule* ds = nullptr;
    List<Variant> variants;
    uint32_t attributes = 0, varyings = 0, textures = 0;
    uint8_t gs_input = 2;           // graphics::GeometryPrimitive the geometry stage takes
    uint32_t patch_vertices = 0;    // with tessellation: the vertices of a patch
    String gs_text, tcs_text, tes_text;   // (the device may read a module's text again when it makes a pipeline: these copies live as long as the modules)
  };
  // A texture (create_texture / create_texture_float, sampled only) or a device image (create_image, which draws may also render into).
  struct Texture {
    IImage* image = nullptr;
    uint32_t width = 0, height = 0;
    webgl::AccelFormat format = webgl::AccelFormat::Rgba8;
    uint32_t levels = 1;
    bool renderable = false;   // a colour or depth attachment as well
    uint32_t layers = 0;       // create_layered: its layers (0: a 2D texture)
    // create_texture_levels: a sampled texture of `kind` with levels (write_level), of `blocks` when not None
    bool sampled_levels = false;
    webgl::AccelKind kind = webgl::AccelKind::Plain;
    webgl::AccelBlocks blocks = webgl::AccelBlocks::None;
  };
  uint32_t make_texture(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t levels, bool renderable);
  uint32_t add_texture(UniquePointer<Texture>&& t);
  struct Target {
    IImage* color = nullptr;
    IImage* depth = nullptr;
    uint32_t width = 0, height = 0;
  };
  // The render pass of draw_images / clear_images: the images of `a`, which must exist, be renderable and have one size (a depth-only pass gets a colour image of
  // its own: the device's passes have one, see blank_color). False if not.
  bool images_pass(const webgl::AccelAttachments& a, RenderPassBegin* pass, uint32_t* width, uint32_t* height);
  IImage* blank_color(uint32_t w, uint32_t h);
  bool depth_planes(IImage& image, bool stencil, ConstByteView in, ByteView* out, uint32_t layer = 0);   // (see the .cpp)
  struct Blank {
    IImage* image = nullptr;
    uint32_t width = 0, height = 0;
  };
  List<Blank> blanks_;   // (the colour images of depth-only passes, one per size)

  void destroy_program_locked(Program& p);
  IPipeline* pipeline_for(Program& p, const webgl::AccelState& state, uint32_t color_count = 1);
  bool run_pass(Target& t, bool clear_color, const Vec4& color, bool clear_depth, float depth, Program* program, const webgl::AccelState* state, ConstByteView vertices,
                uint32_t vertex_count, ConstByteView constants);
  // One pass: `pass` (its clears as they are) and, with a program, one draw of `color_count` colour outputs into a width x height target.
  bool run_pass_on(const RenderPassBegin& pass, uint32_t width, uint32_t height, uint32_t color_count, Program* program, const webgl::AccelState* state, ConstByteView vertices,
                   uint32_t vertex_count, ConstByteView constants);
  bool draw_checks(Program& p, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants);
  Program* program_at(uint32_t handle) { return handle && handle <= programs_.count() ? programs_[handle - 1].get() : nullptr; }
  Texture* texture_at(uint32_t handle) { return handle && handle <= textures_.count() ? textures_[handle - 1].get() : nullptr; }
  Target* target_at(uint32_t handle) { return handle && handle <= targets_.count() ? targets_[handle - 1].get() : nullptr; }

  IGraphicsDevice& device_;
  allocators::IAllocator& allocator_;
  kernel::Mutex lock_;
  List<UniquePointer<Program>> programs_;
  List<UniquePointer<Target>> targets_;
  List<UniquePointer<Texture>> textures_;
  // The command buffer being recorded: one of command_pool_. A device that goes on with a submit after submit() returned (defer_completion) still has a
  // submitted buffer's recording when the next draw comes, and beginning that buffer again waits for it - the thread that records would then run one after the
  // other with the device's, not beside it. So after a submit the recording moves to a buffer the device is done with (take_commands), a new one while
  // there are fewer than kCommandBuffers; only with all of them still at the device does a begin wait, which bounds how far the recording runs ahead.
  ICommandBuffer* commands_ = nullptr;
  static constexpr uint32_t kCommandBuffers = 4;
  ICommandBuffer* command_pool_[kCommandBuffers] = {};
  uint32_t command_count_ = 0;
  bool take_commands();
  // Draws and clears go into one command buffer, pass after pass (run_pass_on), submitted by flush_pending - when a read, write or destroy of something they
  // use comes, when a frame is shown, or after kMaxBatchedDraws. Their vertex data is one after the other in vertex_buffer_ (vertex_used_ bytes of it so far).
  bool flush_pending();
  static constexpr uint32_t kMaxBatchedDraws = 1024;
  bool recording_ = false;      // commands_ has work not yet submitted
  // What the draws of the render pass being recorded have set so far. A device keeps its pipeline, vertex buffers, textures, viewport, scissor and
  // topology from one draw of a pass to the next, so a draw records only what differs from the draw before it: a scene's draws mostly share them, and
  // each command not recorded is one the device's thread does not replay either. Nothing is taken as set at the start of a pass (`known` false).
  struct Sent {
    bool known = false;
    const IPipeline* pipeline = nullptr;
    IBuffer* vertex[2] = {};
    uint64_t vertex_at[2] = {};
    uint32_t textures = 0;
    struct Unit {
      IImage* image = nullptr;
      SamplerDesc sampler;
    } units[webgl::kAccelMaxTextures];
    Viewport viewport;
    Rect2D scissor;
    uint8_t topology = 0xFF;
    uint32_t patch_points = 0;
  } sent_;
  bool pending_ = false;        // ... whose last render pass, into pending_pass_, is still open for more draws
  RenderPassBegin pending_pass_;
  uint32_t pending_draws_ = 0;
  uint64_t vertex_used_ = 0;
  // (why the last draw or clear failed: IAccelerator::last_failure)
  const char* failure_ = nullptr;
  bool failed(const char* why) {
    failure_ = why;
    return false;
  }
  IBuffer* vertex_buffer_ = nullptr;
  uint64_t vertex_capacity_ = 0;
  // The batch's vertex data, kept here until the batch is submitted (upload_batch writes it into vertex_buffer_ then): the device may still be drawing the batch
  // before with what the buffer holds, and laying out this one's vertices need not wait for that.
  ByteBuffer batch_vertices_;
  bool upload_batch(uint64_t used);
  // Kept vertex data (keep_vertices): ranges of a few large vertex buffers, written once and drawn from as often as the draw comes again. On a device whose
  // buffers are the memory the GPU reads (IGraphicsDevice::buffers_in_place) only: a write of one range then leaves the draws of the others alone.
  static constexpr uint64_t kKeptSlabBytes = 16ull * 1024 * 1024;
  static constexpr uint32_t kKeptSlabs = 12, kKeptRanges = 1024;
  struct KeptSlab {
    IBuffer* buffer = nullptr;
    RangeAllocator<kKeptRanges> ranges;
  };
  struct Kept {
    KeptSlab* slab = nullptr;      // (null: a free slot)
    uint64_t at = 0, size = 0;
  };
  List<UniquePointer<KeptSlab>> kept_slabs_;
  List<Kept> kept_;      // (keep_vertices' number - 1)
  // (the device's description and what it makes of the accelerator's limits, as they were when the accelerator was made: limits())
  static webgl::AccelLimits limits_of(const DeviceInfo& info);
  const DeviceInfo info_;
  const webgl::AccelLimits limits_;
  bool cannot_show_ = false;      // (show_target: the device does not copy between its images - asked once)
};

}  // namespace graphics
