// OpenGL on Dxgkrnl, phase 3: an IAccelerator over a Dxgkrnl adapter (docs/OpenGLOnDxgkrnl.md).
#pragma once

#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Kernel/Dxgkrnl/DxgKernel.hpp"
#include "Kernel/Dxgkrnl/CommandStream.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"
#include "WebGl/Accelerator.hpp"
#include <type_traits>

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
  bool adapter_caps(webgl::AccelCaps* out) const override;
  bool same_device(const webgl::IAccelerator* other) const override;
  webgl::IAccelerator* bind_transport_context(uint64_t pid, uint64_t device, uint64_t context) override;
  webgl::IAccelerator* bind_kernel_client(uint64_t pid) override;
  void release_process(uint64_t pid) override;
  bool ensure_fallback(const char* reason) override { return ensure_fallback_for(active_, reason); }
  const char* fallback_reason() const override { return fallback_reason_; }
  uint32_t begin_query(bool predicate) override;
  uint32_t begin_stream_query(bool written, uint32_t stream) override;
  uint32_t begin_time_query(bool elapsed) override;
  bool end_query(uint32_t query) override;
  bool query_result(uint32_t query, uint64_t* value) override;
  void destroy_query(uint32_t query) override;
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
  uint32_t create_surface(const webgl::AccelSurfaceDesc& desc) override;
  void destroy_surface(uint32_t surface) override;
  void swap_surface(uint32_t surface) override;
  bool surface_buffers(uint32_t surface, webgl::AccelSurfaceBuffers* out) override;
  bool present_surface(uint32_t surface, uint64_t window) override;
  bool read_front(uint32_t surface, ByteView rgba) override;
  uint32_t create_fence() override;
  void destroy_fence(uint32_t fence) override;
  bool signal_fence(uint32_t fence) override;
  bool query_fence(uint32_t fence, uint64_t* value) const override;
  bool wait_fence(uint32_t fence, uint64_t timeout_ns) override;
  bool wait_fence_gpu(uint32_t fence) override;
  bool clear(uint32_t target, bool color, const float rgba[4], bool depth, float depth_value) override;
  bool clear_stencil(uint32_t target, int32_t value, uint8_t write_mask) override;
  bool write_stencil(uint32_t target, ConstByteView stencil) override;
  bool read_stencil(uint32_t target, ByteView stencil) override;
  bool draw(uint32_t target, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) override;
  bool read_color(uint32_t target, ByteView rgba) override;
  bool write_color(uint32_t target, ConstByteView rgba) override;
  bool write_depth(uint32_t target, ConstByteView depth) override;
  bool read_depth(uint32_t target, ByteView depth) override;
  uint32_t create_image(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t levels) override;
  uint32_t create_image_layers(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelFormat format) override;
  bool write_image(uint32_t image, uint32_t level, ConstByteView pixels) override;
  bool read_image(uint32_t image, ByteView pixels) override;
  bool write_image_layer(uint32_t image, uint32_t layer, ConstByteView pixels) override;
  bool read_image_layer(uint32_t image, uint32_t layer, ByteView pixels) override;
  uint32_t create_layered(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind) override;
  bool write_layer(uint32_t texture, uint32_t layer, ConstByteView rgba) override;
  uint32_t create_texture_levels(const webgl::AccelTextureDesc& desc) override;
  bool write_level(uint32_t texture, uint32_t level, uint32_t layer, ConstByteView data) override;
  bool clear_images(const webgl::AccelAttachments& a, bool color, const float rgba[4], bool depth, float depth_value) override;
  bool draw_images(const webgl::AccelAttachments& a, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) override;
  const char* last_failure() const override { return failure_; }
  uint32_t last_failure_stage() const override { return failure_stage_; }
  void flush() override;
  uint32_t create_buffer(uint64_t size, uint32_t flags) override;
  bool write_buffer(uint32_t buffer, uint64_t offset, ConstByteView data) override;
  bool read_buffer(uint32_t buffer, uint64_t offset, ByteView data) override;
  bool stream_output_position(uint32_t buffer, uint64_t* offset) override;
  void destroy_buffer(uint32_t buffer) override;

 private:
  struct Binding {
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0, context = 0;
  };
  struct Owner {
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
  };
  struct Texture {
    dxgk::Handle alloc = 0;
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
    uint32_t width = 0, height = 0;
    uint32_t layers = 1, levels = 1;
    graphics::TextureKind kind = graphics::TextureKind::Texture2D;
    webgl::AccelKind accel_kind = webgl::AccelKind::Plain;
    webgl::AccelFormat format = webgl::AccelFormat::Rgba8;
    bool renderable = false;
    bool sampled_levels = false;
    uint32_t samples = 1;
  };
  struct Target {
    dxgk::Handle color = 0, depth = 0;
    dxgk::Handle front = 0, back = 0, accum = 0;   // a surface's named images (color is its current draw buffer: back, or front when single-buffered)
    dxgk::Handle fence = 0, picture = 0, picture_fence = 0;   // (surface swap fence; window picture render target + texture; picture fence)
    dxgk::AllocationDesc color_desc{}, depth_desc{}, accum_desc{}, picture_desc{};
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
    uint32_t width = 0, height = 0;
    uint32_t picture_width = 0, picture_height = 0;
    uint64_t fence_value = 0, picture_value = 0;
    bool surface = false, double_buffered = false;
  };
  struct Variant {
    uint64_t key = 0, key2 = 0, key3 = 0, layout = 0;
    float bias_slope = 0, bias_units = 0;
    bool per_target = false;
    webgl::AccelState::TargetBlend targets[webgl::kAccelMaxColors] = {};
    dxgk::Handle pipeline = 0;
  };
  struct Program {
    dxgk::Handle vs = 0, fs = 0, gs = 0, hs = 0, ds = 0;
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
    uint32_t attributes = 0, varyings = 0, textures = 0;
    uint32_t patch_vertices = 0, control_points = 0;
    uint32_t gs_max_vertices = 0, gs_invocations = 1;
    uint8_t gs_input = 2, gs_output = 2;
    uint8_t tess_domain = 1, tess_partitioning = 0, tess_output = 1;
    uint32_t stream_output_count = 0;
    webgl::AccelStreamOutputEntry stream_output[webgl::kAccelMaxStreamOutputEntries];
    uint32_t stream_output_stride[webgl::kAccelMaxStreamOutputBuffers] = {};
    String vs_tgsi, fs_tgsi, gs_tgsi, tcs_tgsi, tes_tgsi;   // (the source, to compile again on the CPU-renderer adapter)
    List<Variant> variants;
    explicit Program(allocators::IAllocator& a) : vs_tgsi(a), fs_tgsi(a), gs_tgsi(a), tcs_tgsi(a), tes_tgsi(a), variants(a) {}
  };
  struct Blank {
    dxgk::Handle alloc = 0;
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
    uint32_t width = 0, height = 0, samples = 1;
  };
  struct Buffer {
    dxgk::Handle alloc = 0;
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
    uint64_t size = 0;
    uint32_t flags = 0;
  };
  struct Fence {
    dxgk::Handle sync = 0;
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0;
  };
  struct Query {
    dxgk::Handle alloc = 0;
    dxgk::Handle end_alloc = 0;      // (a time query's end timestamp: elapsed only)
    dxgk::ProcessId pid = 0;
    dxgk::Handle device = 0, context = 0;
    uint32_t stream_slot = 0xFFFFFFFFu;
    uint32_t kind = 0, stream = 0;      // (the device query's kind word: occlusion count or predicate, or a stream output statistic)
    bool open = false, in_stream = false, started = false;
    bool time = false, elapsed = false;      // (a timestamp query: one marker at end, or at begin and end)
  };
  // A reusable vertex buffer for one binding: draws that send their vertices (client-memory arrays, quads and polygons laid out on the CPU) write
  // them into it at `head`, then bind it at that byte offset. When the next slice does not fit, the recorded stream is flushed and the ring starts
  // again at 0; a slice larger than the ring replaces it with a larger allocation. Writes go through Kernel::write_buffers, so a wrap is queued
  // behind the streams that already read the ring.
  struct VertexRing {
    Binding binding;
    dxgk::Handle alloc = 0;
    uint64_t capacity = 0, head = 0;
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

  class Bound;
  friend class Bound;
  struct BindingFallback {
    Binding from;
    Binding to;
    dxgk::AdapterCaps caps{};
  };

  static webgl::AccelLimits limits_of(const dxgk::AdapterCaps& caps);
  bool failed(const char* why, uint32_t stage = ~0u);
  Program* program_at(uint32_t handle);
  Texture* texture_at(uint32_t handle);
  Target* target_at(uint32_t handle);
  Buffer* buffer_at(uint32_t handle);
  Fence* fence_at(uint32_t handle);
  Query* query_at(uint32_t handle);
  bool begin_conditional_render(uint32_t query, bool inverted);
  void end_conditional_render();
  bool apply_predicate();
  void set_operation_predicate(uint32_t query, bool inverted) { operation_predicate_ = query; operation_predicate_inverted_ = inverted; }
  uint32_t add_buffer(UniquePointer<Buffer>&& b);
  uint32_t add_fence(UniquePointer<Fence>&& f);
  uint32_t add_query(UniquePointer<Query>&& q);
  dxgk::Handle create_allocation(const dxgk::AllocationDesc& desc);
  dxgk::Handle blank_for(uint32_t w, uint32_t h, uint32_t samples = 1);
  void release_program(Program& p);
  bool draw_checks(const Program& p, const webgl::AccelState& s, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) const;
  bool draw_pass(dxgk::Handle color0, const dxgk::Handle* extra_colors, uint32_t color_count, dxgk::Handle depth, uint32_t width, uint32_t height, uint32_t program,
                 const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants, uint32_t samples = 1, uint32_t depth_layer = 0,
                 uint32_t depth_layer_count = 1, const uint32_t* color_layers = nullptr, const uint32_t* color_layer_counts = nullptr);
  dxgk::Handle pipeline_for(Program& p, const webgl::AccelState& s, uint32_t color_count);
  bool upload_level(Texture& t, uint32_t level, uint32_t layer, ConstByteView data, bool discard);
  bool download_level(Texture& t, uint32_t level, uint32_t layer, ByteView out);
  bool download_color(dxgk::Handle alloc, uint32_t w, uint32_t h, ByteView rgba);
  bool upload_color(dxgk::Handle alloc, uint32_t w, uint32_t h, ConstByteView rgba, bool discard);
  dxgk::Handle make_image(webgl::AccelFormat format, uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind, uint32_t levels, uint64_t flags, uint32_t samples = 1);
  uint32_t create_image_samples(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t samples, uint32_t layers);
  bool resolve_image(uint32_t destination, uint32_t source, uint32_t source_layer);
  bool flush_stream();
  bool ensure_stream_room(uint32_t allocations, uint64_t bytes);
  VertexRing* vertex_ring_for(const Binding& b);
  bool stage_vertices(ConstByteView vertices, dxgk::Handle* alloc, uint32_t* offset);
  void destroy_vertex_rings(dxgk::ProcessId pid, dxgk::Handle device = 0);
  void reset_stream_predicate() { stream_predicate_ = 0; stream_predicate_inverted_ = false; stream_predicate_written_ = false; }
  bool present_surface_locked(uint32_t surface, uint64_t window, dxgk::ProcessId* out_pid, dxgk::Handle* out_source, dxgk::Handle* out_fence);
  void signal_target_fence(Target& t);
  uint32_t add_texture(UniquePointer<Texture>&& t);
  uint32_t add_program(UniquePointer<Program>&& p);
  bool owned(const dxgk::ProcessId pid, const dxgk::Handle device) const { return active_.pid == pid && active_.device == device; }
  bool bound_same_device(const Binding& b, const webgl::IAccelerator* other) const;
  Binding resolve_binding(const Binding& b) const;
  bool ensure_fallback_for(const Binding& requested, const char* reason);
  bool migrate_binding(const Binding& old, const Binding& now, const dxgk::AdapterCaps& cpu_caps);
  dxgk::Handle migrate_alloc(dxgk::ProcessId pid, dxgk::Handle old, const dxgk::AllocationDesc& desc);
  bool copy_depth_plane(dxgk::Handle image, uint32_t level, uint32_t layer, uint32_t w, uint32_t h, bool to_image, uint32_t pixel_stride, uint32_t plane_offset,
                        ConstByteView in, ByteView out, dxgk::NarrowLayout layout);
  bool compile_program(Program& p, const char* vs, const char* fs, const char* gs, const char* tcs, const char* tes);

  template <class F>
  auto with_binding(const Binding& b, F&& f) -> decltype(f(*this)) {
    kernel::ScopedRecursiveMutex guard(lock_);
    const Binding saved = active_;
    active_ = resolve_binding(b);
    using R = decltype(f(*this));
    if constexpr (std::is_void_v<R>) {
      f(*this);
      active_ = saved;
    } else {
      R result = f(*this);
      active_ = saved;
      return result;
    }
  }

  dxgk::Kernel& kernel_;
  allocators::IAllocator& allocator_;
  dxgk::ProcessId pid_ = 0;
  dxgk::Handle adapter_ = 0, device_ = 0, context_ = 0;
  uint32_t adapter_index_ = dxgk::kInvalidIndex, fallback_index_ = dxgk::kInvalidIndex;
  Binding active_;
  const char* fallback_reason_ = nullptr;
  Binding stream_binding_;      // (the binding whose context and process the recorded stream_ belongs to)
  dxgk::AdapterCaps caps_{};
  webgl::AccelLimits limits_{};
  kernel::RecursiveMutex lock_;
  List<UniquePointer<Bound>> bound_;
  List<BindingFallback> fallbacks_;
  List<UniquePointer<Program>> programs_;
  List<UniquePointer<Target>> targets_;
  List<UniquePointer<Texture>> textures_;
  List<Blank> blanks_;
  List<UniquePointer<Buffer>> buffers_;
  List<UniquePointer<Fence>> fences_;
  List<UniquePointer<Query>> queries_;
  List<VertexRing> vertex_rings_;
  dxgk::CommandWriter stream_;
  uint32_t operation_predicate_ = 0;   // (the query whose result predicates the operation being recorded)
  bool operation_predicate_inverted_ = false;
  uint32_t stream_predicate_ = 0;      // (the predicate last written into stream_)
  bool stream_predicate_inverted_ = false, stream_predicate_written_ = false;
  AllocList stream_allocs_;
  dxgk::Handle stream_owned_[40] = {};
  uint32_t stream_owned_count_ = 0;
  const char* failure_ = nullptr;
  uint32_t failure_stage_ = ~0u;
  bool ok_ = false;
  bool hardware_adapter_ = false;
};

}  // namespace graphics
