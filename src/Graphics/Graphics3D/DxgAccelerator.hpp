// OpenGL on Dxgkrnl, phase 3: an IAccelerator over a Dxgkrnl adapter (docs/OpenGLOnDxgkrnl.md).
#pragma once

#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
#include "Kernel/Dxgkrnl/CommandStream.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"
#include "WebGl/Accelerator.hpp"

namespace graphics {

class DxgAccelerator final : public webgl::IAccelerator {
 public:
  // Opens a WebGL kernel client, then the adapter at `adapter_index` in the kernel's list. False ok(): the adapter cannot be used.
  DxgAccelerator(dxgk::Kernel& kernel, uint32_t adapter_index, allocators::IAllocator& allocator);
  ~DxgAccelerator();
  DxgAccelerator(const DxgAccelerator&) = delete;
  DxgAccelerator& operator=(const DxgAccelerator&) = delete;

  bool ok() const { return ok_; }

  const char* name() const override { return caps_.name; }
  webgl::AccelLimits limits() const override { return limits_; }
  uint32_t create_program(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures) override;
  uint32_t create_program_stages(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures, const webgl::AccelStages& stages) override;
  void destroy_program(uint32_t program) override;
  uint32_t create_texture(uint32_t w, uint32_t h) override;
  uint32_t create_texture_float(uint32_t w, uint32_t h) override;
  void destroy_texture(uint32_t texture) override;
  bool write_texture(uint32_t texture, ConstByteView rgba) override;
  bool write_texture_float(uint32_t texture, ConstByteView rgba32f) override;
  uint32_t create_target(uint32_t w, uint32_t h) override;
  void destroy_target(uint32_t target) override;
  bool clear(uint32_t target, bool color, const float rgba[4], bool depth, float depth_value) override;
  bool draw(uint32_t target, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) override;
  bool read_color(uint32_t target, ByteView rgba) override;
  bool write_color(uint32_t target, ConstByteView rgba) override;
  bool write_depth(uint32_t target, ConstByteView depth) override;
  bool read_depth(uint32_t target, ByteView depth) override;
  uint32_t create_image(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t levels) override;
  bool write_image(uint32_t image, uint32_t level, ConstByteView pixels) override;
  bool read_image(uint32_t image, ByteView pixels) override;
  uint32_t create_layered(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind) override;
  bool write_layer(uint32_t texture, uint32_t layer, ConstByteView rgba) override;
  uint32_t create_texture_levels(const webgl::AccelTextureDesc& desc) override;
  bool write_level(uint32_t texture, uint32_t level, uint32_t layer, ConstByteView data) override;
  bool clear_images(const webgl::AccelAttachments& a, bool color, const float rgba[4], bool depth, float depth_value) override;
  bool draw_images(const webgl::AccelAttachments& a, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) override;
  const char* last_failure() const override { return failure_; }
  void flush() override;
  uint32_t create_buffer(uint64_t size, uint32_t flags) override;
  bool write_buffer(uint32_t buffer, uint64_t offset, ConstByteView data) override;
  void destroy_buffer(uint32_t buffer) override;

 private:
  struct Texture {
    dxgk::Handle alloc = 0;
    uint32_t width = 0, height = 0;
    uint32_t layers = 1, levels = 1;
    graphics::TextureKind kind = graphics::TextureKind::Texture2D;
    webgl::AccelKind accel_kind = webgl::AccelKind::Plain;
    webgl::AccelFormat format = webgl::AccelFormat::Rgba8;
    bool renderable = false;
    bool sampled_levels = false;
  };
  struct Target {
    dxgk::Handle color = 0, depth = 0;
    uint32_t width = 0, height = 0;
  };
  struct Variant {
    uint64_t key = 0, key2 = 0, layout = 0;
    float bias_slope = 0, bias_units = 0;
    bool per_target = false;
    webgl::AccelState::TargetBlend targets[webgl::kAccelMaxColors] = {};
    dxgk::Handle pipeline = 0;
  };
  struct Program {
    dxgk::Handle vs = 0, fs = 0;
    uint32_t attributes = 0, varyings = 0, textures = 0;
    List<Variant> variants;
    explicit Program(allocators::IAllocator& a) : variants(a) {}
  };
  struct Blank {
    dxgk::Handle alloc = 0;
    uint32_t width = 0, height = 0;
  };
  struct Buffer {
    dxgk::Handle alloc = 0;
    uint64_t size = 0;
    uint32_t flags = 0;
  };
  struct AllocList {
    dxgk::Handle handles[40] = {};
    uint32_t count = 0;
    uint32_t add(dxgk::Handle h) {
      for (uint32_t i = 0; i < count; ++i)
        if (handles[i] == h) return i;
      if (count >= 40) return 0xFFFFFFFFu;
      handles[count] = h;
      return count++;
    }
  };

  static webgl::AccelLimits limits_of(const dxgk::AdapterCaps& caps);
  bool failed(const char* why);
  Program* program_at(uint32_t handle);
  Texture* texture_at(uint32_t handle);
  Target* target_at(uint32_t handle);
  Buffer* buffer_at(uint32_t handle);
  uint32_t add_buffer(UniquePointer<Buffer>&& b);
  dxgk::Handle create_allocation(const dxgk::AllocationDesc& desc);
  dxgk::Handle blank_for(uint32_t w, uint32_t h);
  void release_program(Program& p);
  bool draw_checks(const Program& p, const webgl::AccelState& s, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) const;
  bool draw_pass(dxgk::Handle color0, const dxgk::Handle* extra_colors, uint32_t color_count, dxgk::Handle depth, uint32_t width, uint32_t height, uint32_t program,
                 const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants);
  dxgk::Handle pipeline_for(Program& p, const webgl::AccelState& s, uint32_t color_count);
  bool upload_level(Texture& t, uint32_t level, uint32_t layer, ConstByteView data, bool discard);
  bool download_level(Texture& t, uint32_t level, uint32_t layer, ByteView out);
  bool download_color(dxgk::Handle alloc, uint32_t w, uint32_t h, ByteView rgba);
  bool upload_color(dxgk::Handle alloc, uint32_t w, uint32_t h, ConstByteView rgba, bool discard);
  dxgk::Handle make_image(webgl::AccelFormat format, uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind, uint32_t levels, uint64_t flags);
  bool flush_stream();
  bool ensure_stream_room(uint32_t allocations, uint64_t bytes);
  uint32_t add_texture(UniquePointer<Texture>&& t);
  uint32_t add_program(UniquePointer<Program>&& p);

  dxgk::Kernel& kernel_;
  allocators::IAllocator& allocator_;
  dxgk::ProcessId pid_ = 0;
  dxgk::Handle adapter_ = 0, device_ = 0, context_ = 0;
  dxgk::AdapterCaps caps_{};
  webgl::AccelLimits limits_{};
  kernel::Mutex lock_;
  List<UniquePointer<Program>> programs_;
  List<UniquePointer<Target>> targets_;
  List<UniquePointer<Texture>> textures_;
  List<Blank> blanks_;
  List<UniquePointer<Buffer>> buffers_;
  dxgk::Handle vertex_handle_ = 0;
  uint64_t vertex_capacity_ = 0;
  dxgk::CommandWriter stream_;
  AllocList stream_allocs_;
  dxgk::Handle stream_owned_[40] = {};
  uint32_t stream_owned_count_ = 0;
  const char* failure_ = nullptr;
  bool ok_ = false;
};

}  // namespace graphics
