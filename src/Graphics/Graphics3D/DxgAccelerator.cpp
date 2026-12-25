// OpenGL on Dxgkrnl, phase 3: an IAccelerator over a Dxgkrnl adapter (docs/OpenGLOnDxgkrnl.md).
#include <cstring>
#include "Graphics/Graphics3D/DxgAccelerator.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Graphics/Graphics3D/TexelBuffer.hpp"
#include "Graphics/WidePixels.hpp"
#include "Kernel/Dxgkrnl/CommandStream.hpp"
#include "Utility/ByteBuffer.hpp"
#include "WebGl/DxbcTranslator.hpp"

namespace graphics {

namespace {

bool finite_within(float v, float limit) { return v == v && v >= -limit && v <= limit; }

inline uint32_t read_le32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
inline void write_le32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

// RGBA bytes to the B, G, R, A memory order of A8R8G8B8 (0xAARRGGBB).
void copy_rgba_to_bgra(uint8_t* dst, const uint8_t* src, uint64_t texels) {
  for (uint64_t i = 0; i < texels; ++i) {
    dst[i * 4] = src[i * 4 + 2];
    dst[i * 4 + 1] = src[i * 4 + 1];
    dst[i * 4 + 2] = src[i * 4];
    dst[i * 4 + 3] = src[i * 4 + 3];
  }
}
void copy_bgra_to_rgba(uint8_t* dst, const uint8_t* src, uint64_t texels) {
  for (uint64_t i = 0; i < texels; ++i) {
    dst[i * 4] = src[i * 4 + 2];
    dst[i * 4 + 1] = src[i * 4 + 1];
    dst[i * 4 + 2] = src[i * 4];
    dst[i * 4 + 3] = src[i * 4 + 3];
  }
}

void begin_pass(dxgk::CommandWriter& w, uint32_t color, const uint32_t* extra, uint32_t color_count, uint32_t depth, uint32_t flags, graphics::Vec4 clear_color, float clear_depth,
                uint32_t clear_stencil, const uint32_t* color_layers, const uint32_t* color_layer_counts, uint32_t depth_layer, uint32_t depth_layer_count) {
  bool layered = depth_layer != 0 || depth_layer_count > 1;
  if (color_layers && color_layer_counts)
    for (uint32_t i = 0; i < color_count; ++i) layered = layered || color_layers[i] != 0 || color_layer_counts[i] > 1;
  if (!layered) {
    if (color_count <= 1) w.begin_pass(color, depth, flags, clear_color, clear_depth, clear_stencil);
    else w.begin_pass_targets(color, extra, color_count - 1, depth, flags, clear_color, clear_depth, clear_stencil);
    return;
  }
  // (layers of the targets: a layer of one image, or a run of layers for a layered pass)
  uint32_t layers[2 * (graphics::kMaxColorTargets + 1)] = {};
  for (uint32_t i = 0; i < color_count; ++i) {
    layers[2 * i] = color_layers ? color_layers[i] : 0;
    layers[2 * i + 1] = color_layer_counts ? (color_layer_counts[i] ? color_layer_counts[i] : 1u) : 1u;
  }
  layers[2 * color_count] = depth_layer;
  layers[2 * color_count + 1] = depth_layer_count ? depth_layer_count : 1u;
  w.begin_pass_layers(color, extra, color_count - 1, depth, flags, clear_color, clear_depth, clear_stencil, layers, 2 * (color_count + 1));
}

dxgk::Format dxg_format(webgl::AccelFormat f) {
  using webgl::AccelFormat;
  switch (f) {
    case AccelFormat::Rgba8: return dxgk::Format::A8R8G8B8;
    case AccelFormat::Rgba8Srgb: return dxgk::Format::A8R8G8B8Srgb;
    case AccelFormat::Rgba16F: return dxgk::Format::A16B16G16R16F;
    case AccelFormat::Rgba32F: return dxgk::Format::A32B32G32R32F;
    case AccelFormat::Depth: return dxgk::Format::D32Float;
    case AccelFormat::DepthStencil: return dxgk::Format::D24S8;
    case AccelFormat::R8Snorm: return dxgk::Format::R8Snorm;
    case AccelFormat::R8G8Snorm: return dxgk::Format::R8G8Snorm;
    case AccelFormat::Rgba8Snorm: return dxgk::Format::R8G8B8A8Snorm;
    case AccelFormat::R16Snorm: return dxgk::Format::R16Snorm;
    case AccelFormat::R16G16Snorm: return dxgk::Format::R16G16Snorm;
    case AccelFormat::Rgba16Snorm: return dxgk::Format::A16B16G16R16Snorm;
    case AccelFormat::R8Uint: return dxgk::Format::R8Uint;
    case AccelFormat::R8Sint: return dxgk::Format::R8Sint;
    case AccelFormat::R8G8Uint: return dxgk::Format::R8G8Uint;
    case AccelFormat::R8G8Sint: return dxgk::Format::R8G8Sint;
    case AccelFormat::Rgba8Uint: return dxgk::Format::A8B8G8R8Uint;
    case AccelFormat::Rgba8Sint: return dxgk::Format::R8G8B8A8Sint;
    case AccelFormat::R16Uint: return dxgk::Format::R16Uint;
    case AccelFormat::R16Sint: return dxgk::Format::R16Sint;
    case AccelFormat::R16G16Uint: return dxgk::Format::R16G16Uint;
    case AccelFormat::R16G16Sint: return dxgk::Format::R16G16Sint;
    case AccelFormat::Rgba16Uint: return dxgk::Format::A16B16G16R16Uint;
    case AccelFormat::Rgba16Sint: return dxgk::Format::A16B16G16R16Sint;
    case AccelFormat::R32Uint: return dxgk::Format::R32Uint;
    case AccelFormat::R32Sint: return dxgk::Format::R32Sint;
    case AccelFormat::R32G32Uint: return dxgk::Format::R32G32Uint;
    case AccelFormat::R32G32Sint: return dxgk::Format::R32G32Sint;
    case AccelFormat::Rgba32Uint: return dxgk::Format::A32B32G32R32Uint;
    case AccelFormat::Rgba32Sint: return dxgk::Format::A32B32G32R32Sint;
    case AccelFormat::R10G10B10A2Uint: return dxgk::Format::R10G10B10A2Uint;
  }
  return dxgk::Format::Unknown;
}
bool is_float_format(webgl::AccelFormat f) { return f == webgl::AccelFormat::Rgba16F || f == webgl::AccelFormat::Rgba32F; }
bool is_depth_format(webgl::AccelFormat f) { return f == webgl::AccelFormat::Depth || f == webgl::AccelFormat::DepthStencil; }
bool is_snorm_format(webgl::AccelFormat f) {
  using webgl::AccelFormat;
  return f == AccelFormat::R8Snorm || f == AccelFormat::R8G8Snorm || f == AccelFormat::Rgba8Snorm || f == AccelFormat::R16Snorm || f == AccelFormat::R16G16Snorm ||
         f == AccelFormat::Rgba16Snorm;
}
bool is_integer_format(webgl::AccelFormat f) { return dxgk::is_integer(dxg_format(f)); }
// The device's memory format of a wide store (the same format Graphics/WidePixels.hpp names).
graphics::Format store_format(webgl::AccelFormat f) {
  using webgl::AccelFormat;
  switch (f) {
    case AccelFormat::Rgba16F: return graphics::Format::R16G16B16A16Float;
    case AccelFormat::Rgba32F: return graphics::Format::R32G32B32A32Float;
    case AccelFormat::R8Snorm: return graphics::Format::R8Snorm;
    case AccelFormat::R8G8Snorm: return graphics::Format::R8G8Snorm;
    case AccelFormat::Rgba8Snorm: return graphics::Format::R8G8B8A8Snorm;
    case AccelFormat::R16Snorm: return graphics::Format::R16Snorm;
    case AccelFormat::R16G16Snorm: return graphics::Format::R16G16Snorm;
    case AccelFormat::Rgba16Snorm: return graphics::Format::R16G16B16A16Snorm;
    case AccelFormat::R8Uint: return graphics::Format::R8Uint;
    case AccelFormat::R8Sint: return graphics::Format::R8Sint;
    case AccelFormat::R8G8Uint: return graphics::Format::R8G8Uint;
    case AccelFormat::R8G8Sint: return graphics::Format::R8G8Sint;
    case AccelFormat::Rgba8Uint: return graphics::Format::R8G8B8A8Uint;
    case AccelFormat::Rgba8Sint: return graphics::Format::R8G8B8A8Sint;
    case AccelFormat::R16Uint: return graphics::Format::R16Uint;
    case AccelFormat::R16Sint: return graphics::Format::R16Sint;
    case AccelFormat::R16G16Uint: return graphics::Format::R16G16Uint;
    case AccelFormat::R16G16Sint: return graphics::Format::R16G16Sint;
    case AccelFormat::Rgba16Uint: return graphics::Format::R16G16B16A16Uint;
    case AccelFormat::Rgba16Sint: return graphics::Format::R16G16B16A16Sint;
    case AccelFormat::R32Uint: return graphics::Format::R32Uint;
    case AccelFormat::R32Sint: return graphics::Format::R32Sint;
    case AccelFormat::R32G32Uint: return graphics::Format::R32G32Uint;
    case AccelFormat::R32G32Sint: return graphics::Format::R32G32Sint;
    case AccelFormat::Rgba32Uint: return graphics::Format::R32G32B32A32Uint;
    case AccelFormat::Rgba32Sint: return graphics::Format::R32G32B32A32Sint;
    case AccelFormat::R10G10B10A2Uint: return graphics::Format::R10G10B10A2Uint;
    default: return graphics::Format::Undefined;
  }
}

graphics::TextureKind dxg_kind(webgl::AccelKind kind) {
  using webgl::AccelKind;
  switch (kind) {
    case AccelKind::Volume: return graphics::TextureKind::Texture3D;
    case AccelKind::Cube: return graphics::TextureKind::TextureCube;
    case AccelKind::Array: return graphics::TextureKind::Texture2DArray;
    case AccelKind::Plain: return graphics::TextureKind::Texture2D;
  }
  return graphics::TextureKind::Texture2D;
}

}  // namespace

// One GL context's view of a DxgAccelerator, bound to the transport's dxgk process, device and context. Every call runs under the core's recursive lock with
// that binding active, so concurrent processes keep their own kernel handles and submission contexts.
class DxgAccelerator::Bound final : public webgl::IAccelerator {
 public:
  Bound(DxgAccelerator& core, const Binding& binding) : core_(core), binding_(binding) {}
  const char* name() const override { return core_.name(); }
  webgl::AccelLimits limits() const override { return core_.limits(); }
  bool adapter_caps(webgl::AccelCaps* out) const override { return core_.adapter_caps(out); }
  bool same_device(const webgl::IAccelerator* other) const override {
    return other && (other == this || core_.bound_same_device(binding_, other));
  }
  bool ensure_fallback(const char* reason) override { return core_.ensure_fallback_for(binding_, reason); }
  const char* fallback_reason() const override { return core_.fallback_reason(); }
  uint32_t begin_query(bool predicate) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.begin_query(predicate); });
  }
  uint32_t begin_stream_query(bool written, uint32_t stream) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.begin_stream_query(written, stream); });
  }
  uint32_t begin_time_query(bool elapsed) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.begin_time_query(elapsed); });
  }
  bool end_query(uint32_t query) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.end_query(query); });
  }
  bool query_result(uint32_t query, uint64_t* value) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.query_result(query, value); });
  }
  void destroy_query(uint32_t query) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_query(query); }); }
  bool begin_conditional_render(uint32_t query, bool inverted) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) {
      if (!c.begin_conditional_render(query, inverted)) return false;
      conditional_query_ = query;
      conditional_inverted_ = inverted;
      return true;
    });
  }
  void end_conditional_render() override {
    core_.with_binding(binding_, [&](DxgAccelerator& c) {
      c.operation_predicate_ = 0;
    });
    conditional_query_ = 0;
    conditional_inverted_ = false;
  }
  uint32_t create_program(const char* vs, const char* fs, uint32_t a, uint32_t v, uint32_t t) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_program(vs, fs, a, v, t); });
  }
  uint32_t create_program_stages(const char* vs, const char* fs, uint32_t a, uint32_t v, uint32_t t, const webgl::AccelStages& s) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_program_stages(vs, fs, a, v, t, s); });
  }
  void destroy_program(uint32_t p) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_program(p); }); }
  uint32_t create_texture(uint32_t w, uint32_t h) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_texture(w, h); }); }
  uint32_t create_texture_float(uint32_t w, uint32_t h) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_texture_float(w, h); }); }
  void destroy_texture(uint32_t t) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_texture(t); }); }
  bool write_texture(uint32_t t, ConstByteView rgba) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_texture(t, rgba); }); }
  bool write_texture_float(uint32_t t, ConstByteView rgba) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_texture_float(t, rgba); }); }
  uint32_t create_target(uint32_t w, uint32_t h) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_target(w, h); }); }
  void destroy_target(uint32_t t) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_target(t); }); }
  uint32_t create_surface(const webgl::AccelSurfaceDesc& d) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_surface(d); }); }
  void destroy_surface(uint32_t s) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_surface(s); }); }
  void swap_surface(uint32_t s) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.swap_surface(s); }); }
  bool surface_buffers(uint32_t s, webgl::AccelSurfaceBuffers* o) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.surface_buffers(s, o); });
  }
  bool present_surface(uint32_t s, uint64_t window) override {
    dxgk::ProcessId pid = 0;
    dxgk::Handle source = 0, fence = 0;
    const bool ok = core_.with_binding(binding_, [&](DxgAccelerator& c) {
      kernel::ScopedRecursiveMutex guard(c.lock_);
      return c.present_surface_locked(s, window, &pid, &source, &fence);
    });
    if (!ok) return false;
    const webgl::WindowPicturePresent present = webgl::window_picture_present();
    return present && present(pid, window, source, fence);
  }
  bool read_front(uint32_t s, ByteView rgba) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.read_front(s, rgba); });
  }
  uint32_t create_fence() override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_fence(); }); }
  void destroy_fence(uint32_t f) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_fence(f); }); }
  bool signal_fence(uint32_t f) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.signal_fence(f); }); }
  bool query_fence(uint32_t f, uint64_t* v) const override {
    return const_cast<DxgAccelerator&>(core_).with_binding(binding_, [&](DxgAccelerator& c) { return c.query_fence(f, v); });
  }
  bool wait_fence(uint32_t f, uint64_t timeout_ns) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.wait_fence(f, timeout_ns); });
  }
  bool wait_fence_gpu(uint32_t f) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.wait_fence_gpu(f); }); }
  bool clear(uint32_t t, bool color, const float rgba[4], bool depth, float d) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) {
      c.set_operation_predicate(conditional_query_, conditional_inverted_);
      return c.clear(t, color, rgba, depth, d);
    });
  }
  bool draw(uint32_t t, uint32_t p, const webgl::AccelState& s, ConstByteView v, uint32_t n, ConstByteView k) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) {
      c.set_operation_predicate(conditional_query_, conditional_inverted_);
      return c.draw(t, p, s, v, n, k);
    });
  }
  bool read_color(uint32_t t, ByteView rgba) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.read_color(t, rgba); }); }
  bool write_color(uint32_t t, ConstByteView rgba) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_color(t, rgba); }); }
  bool write_depth(uint32_t t, ConstByteView d) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_depth(t, d); }); }
  bool read_depth(uint32_t t, ByteView d) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.read_depth(t, d); }); }
  uint32_t create_image(uint32_t w, uint32_t h, webgl::AccelFormat f, uint32_t l) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_image(w, h, f, l); });
  }
  uint32_t create_image_layers(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelFormat f) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_image_layers(w, h, layers, f); });
  }
  bool write_image(uint32_t i, uint32_t l, ConstByteView p) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_image(i, l, p); });
  }
  bool read_image(uint32_t i, ByteView p) override { return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.read_image(i, p); }); }
  bool write_image_layer(uint32_t i, uint32_t layer, ConstByteView p) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_image_layer(i, layer, p); });
  }
  bool read_image_layer(uint32_t i, uint32_t layer, ByteView p) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.read_image_layer(i, layer, p); });
  }
  uint32_t create_layered(uint32_t w, uint32_t h, uint32_t l, webgl::AccelKind k) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_layered(w, h, l, k); });
  }
  uint32_t create_image_samples(uint32_t w, uint32_t h, webgl::AccelFormat f, uint32_t s, uint32_t layers = 1) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_image_samples(w, h, f, s, layers); });
  }
  bool resolve_image(uint32_t destination, uint32_t source, uint32_t layer = 0) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.resolve_image(destination, source, layer); });
  }
  bool write_layer(uint32_t t, uint32_t l, ConstByteView rgba) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_layer(t, l, rgba); });
  }
  uint32_t create_texture_levels(const webgl::AccelTextureDesc& d) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_texture_levels(d); });
  }
  bool write_level(uint32_t t, uint32_t l, uint32_t layer, ConstByteView d) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_level(t, l, layer, d); });
  }
  bool clear_images(const webgl::AccelAttachments& a, bool color, const float rgba[4], bool depth, float d) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) {
      c.set_operation_predicate(conditional_query_, conditional_inverted_);
      return c.clear_images(a, color, rgba, depth, d);
    });
  }
  bool draw_images(const webgl::AccelAttachments& a, uint32_t p, const webgl::AccelState& s, ConstByteView v, uint32_t n, ConstByteView k) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) {
      c.set_operation_predicate(conditional_query_, conditional_inverted_);
      return c.draw_images(a, p, s, v, n, k);
    });
  }
  const char* last_failure() const override { return core_.last_failure(); }
  uint32_t last_failure_stage() const override { return core_.last_failure_stage(); }
  void flush() override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.flush(); }); }
  uint32_t create_buffer(uint64_t size, uint32_t flags) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.create_buffer(size, flags); });
  }
  bool write_buffer(uint32_t b, uint64_t o, ConstByteView d) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.write_buffer(b, o, d); });
  }
  bool read_buffer(uint32_t b, uint64_t o, ByteView d) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.read_buffer(b, o, d); });
  }
  bool stream_output_position(uint32_t b, uint64_t* o) override {
    return core_.with_binding(binding_, [&](DxgAccelerator& c) { return c.stream_output_position(b, o); });
  }
  void destroy_buffer(uint32_t b) override { core_.with_binding(binding_, [&](DxgAccelerator& c) { c.destroy_buffer(b); }); }

 private:
  friend class DxgAccelerator;
  DxgAccelerator& core_;
  Binding binding_;
  uint32_t conditional_query_ = 0;
  bool conditional_inverted_ = false;
};

DxgAccelerator::DxgAccelerator(dxgk::Kernel& kernel, uint32_t adapter_index, allocators::IAllocator& allocator)
    : kernel_(kernel), allocator_(allocator), bound_(allocator), fallbacks_(allocator), programs_(allocator), targets_(allocator), textures_(allocator), blanks_(allocator),
      buffers_(allocator), fences_(allocator), queries_(allocator), vertex_rings_(allocator), stream_(allocator) {
  if (kernel_.open_webgl_client(&pid_) != dxgk::status::kSuccess) {
    pid_ = 0;
    return;
  }
  adapter_index_ = adapter_index;
  if (kernel_.open_adapter_from_index(pid_, adapter_index, &adapter_) != dxgk::status::kSuccess ||
      kernel_.query_adapter_caps(pid_, adapter_, &caps_) != dxgk::status::kSuccess || kernel_.create_device(pid_, adapter_, &device_) != dxgk::status::kSuccess ||
      kernel_.create_context(pid_, device_, dxgk::ContextPriority::Normal, &context_) != dxgk::status::kSuccess) {
    kernel_.close_process(pid_);
    pid_ = 0;
    return;
  }
  active_ = Binding{pid_, device_, context_};
  limits_ = limits_of(caps_);
  hardware_adapter_ = caps_.accelerated;
  ok_ = true;
  // A hardware adapter's context can be re-created on the CPU-renderer adapter when a pipeline it refuses is needed (ensure_fallback).
  if (caps_.accelerated) {
    const uint32_t count = kernel_.adapter_count();
    for (uint32_t i = 0; i < count && fallback_index_ == dxgk::kInvalidIndex; ++i) {
      if (i == adapter_index) continue;
      dxgk::Handle probe = 0;
      dxgk::AdapterCaps probe_caps{};
      if (kernel_.open_adapter_from_index(pid_, i, &probe) == dxgk::status::kSuccess) {
        if (kernel_.query_adapter_caps(pid_, probe, &probe_caps) == dxgk::status::kSuccess && !probe_caps.accelerated) fallback_index_ = i;
        kernel_.close_adapter(pid_, probe);
      }
    }
  }
}

DxgAccelerator::~DxgAccelerator() {
  if (pid_) {
    flush_stream();
    for (const VertexRing& r : vertex_rings_)
      if (r.alloc) kernel_.destroy_allocation(r.binding.pid, r.alloc);
    vertex_rings_.clear();
    kernel_.close_process(pid_);
  }
}

bool DxgAccelerator::same_device(const webgl::IAccelerator* other) const {
  kernel::ScopedRecursiveMutex guard(const_cast<DxgAccelerator&>(*this).lock_);
  return other && (other == this || bound_same_device(Binding{pid_, device_, 0}, other));
}

bool DxgAccelerator::bound_same_device(const Binding& b, const webgl::IAccelerator* other) const {
  kernel::ScopedRecursiveMutex guard(const_cast<DxgAccelerator&>(*this).lock_);
  if (!other) return false;
  if (other == this) return b.pid == pid_ && b.device == device_;
  for (const UniquePointer<Bound>& bound : bound_)
    if (bound.get() == other) return b.pid == bound->binding_.pid && b.device == bound->binding_.device;
  return false;
}

webgl::IAccelerator* DxgAccelerator::bind_kernel_client(uint64_t pid) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_ || !pid || pid > 0xFFFFFFFFu || adapter_index_ == dxgk::kInvalidIndex) return nullptr;
  dxgk::Handle adapter = 0, device = 0, context = 0;
  if (kernel_.open_adapter_from_index(static_cast<dxgk::ProcessId>(pid), adapter_index_, &adapter) != dxgk::status::kSuccess) return nullptr;
  if (kernel_.create_device(static_cast<dxgk::ProcessId>(pid), adapter, &device) != dxgk::status::kSuccess) {
    kernel_.close_adapter(static_cast<dxgk::ProcessId>(pid), adapter);
    return nullptr;
  }
  const dxgk::NtStatus st = kernel_.create_context(static_cast<dxgk::ProcessId>(pid), device, dxgk::ContextPriority::Normal, &context, dxgk::ClientHint::OpenGL, 0);
  kernel_.close_adapter(static_cast<dxgk::ProcessId>(pid), adapter);
  if (st != dxgk::status::kSuccess) {
    kernel_.destroy_device(static_cast<dxgk::ProcessId>(pid), device);
    return nullptr;
  }
  return bind_transport_context(pid, device, context);
}

DxgAccelerator::Binding DxgAccelerator::resolve_binding(const Binding& b) const {
  for (const BindingFallback& f : fallbacks_)
    if (f.from.pid == b.pid && f.from.device == b.device && f.from.context == b.context) return f.to;
  return b;
}

bool DxgAccelerator::ensure_fallback_for(const Binding& requested, const char* reason) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_ || !hardware_adapter_ || fallback_index_ == dxgk::kInvalidIndex) return false;
  const Binding from = resolve_binding(requested);
  for (const BindingFallback& f : fallbacks_) {
    if (f.from.pid == from.pid && f.from.device == from.device && f.from.context == from.context) return false;
    if (f.to.pid == from.pid && f.to.device == from.device && f.to.context == from.context) return false;      // (already on the CPU-renderer adapter)
  }
  if (!flush_stream()) return false;
  dxgk::Handle adapter = 0, device = 0, context = 0;
  if (kernel_.open_adapter_from_index(from.pid, fallback_index_, &adapter) != dxgk::status::kSuccess) return false;
  dxgk::AdapterCaps cpu_caps{};
  if (kernel_.query_adapter_caps(from.pid, adapter, &cpu_caps) != dxgk::status::kSuccess || kernel_.create_device(from.pid, adapter, &device) != dxgk::status::kSuccess) {
    kernel_.close_adapter(from.pid, adapter);
    return false;
  }
  if (kernel_.create_context(from.pid, device, dxgk::ContextPriority::Normal, &context, dxgk::ClientHint::OpenGL, 0) != dxgk::status::kSuccess) {
    kernel_.destroy_device(from.pid, device);
    kernel_.close_adapter(from.pid, adapter);
    return false;
  }
  const Binding to{from.pid, device, context};
  const Binding saved = active_;
  const dxgk::AdapterCaps old_caps = caps_;
  const webgl::AccelLimits old_limits = limits_;
  caps_ = cpu_caps;
  limits_ = limits_of(cpu_caps);
  active_ = to;
  const bool moved = migrate_binding(from, to, cpu_caps);
  active_ = saved;
  if (!moved) {
    caps_ = old_caps;
    limits_ = old_limits;
    kernel_.destroy_device(from.pid, device);
    kernel_.close_adapter(from.pid, adapter);
    return false;
  }
  BindingFallback entry;
  entry.from = from;
  entry.to = to;
  entry.caps = cpu_caps;
  if (!fallbacks_.push_back(entry)) {
    kernel_.destroy_device(from.pid, device);
    kernel_.close_adapter(from.pid, adapter);
    return false;
  }
  fallback_reason_ = reason ? reason : "the hardware adapter refused the pipeline";
  if (from.pid == pid_ && from.device == device_ && from.context == context_) {
    device_ = to.device;
    context_ = to.context;
    active_ = to;
  }
  webgl::fallback_log(from.pid, fallback_reason_);
  return true;
}

dxgk::Handle DxgAccelerator::migrate_alloc(dxgk::ProcessId pid, dxgk::Handle old, const dxgk::AllocationDesc& desc) {
  dxgk::Handle made = 0;
  if (!old) return 0;
  if (kernel_.create_allocation(pid, active_.device, desc, &made) != dxgk::status::kSuccess || !made) return 0;
  // (a depth image cannot be locked: its new allocation starts empty)
  if (desc.flags & dxgk::kAllocDepthStencil) return made;
  const uint32_t levels = desc.mip_levels ? desc.mip_levels : 1;
  ByteBuffer tmp(allocator_);
  for (uint32_t level = 0; level < levels; ++level) {
    dxgk::LockResult src{};
    if (kernel_.lock(pid, old, dxgk::kLockReadOnly, level, &src) != dxgk::status::kSuccess) {
      kernel_.destroy_allocation(active_.pid, made);
      return 0;
    }
    tmp.clear();
    bool ok = true;
    if (src.pitch) {
      const uint64_t rows = src.data.size() / src.pitch;
      ok = tmp.put_zeros(rows * src.pitch);
      if (ok)
        for (uint64_t r = 0; r < rows; ++r) tmp.writable_view().subview(r * src.pitch, src.pitch).copy_from(src.data.subview(r * src.pitch, src.pitch));
    } else {
      ok = tmp.put_zeros(src.data.size());
      if (ok && src.data.size()) tmp.writable_view().first(src.data.size()).copy_from(src.data);
    }
    kernel_.unlock(pid, old);
    dxgk::LockResult dst{};
    if (!ok || kernel_.lock(pid, made, dxgk::kLockDiscard, level, &dst) != dxgk::status::kSuccess) {
      if (dst.data.data() != nullptr) kernel_.unlock(pid, made);
      kernel_.destroy_allocation(active_.pid, made);
      return 0;
    }
    const ConstByteView got = tmp.view();
    if (dst.pitch && src.pitch) {
      const uint64_t rows = got.size() / src.pitch < dst.data.size() / dst.pitch ? got.size() / src.pitch : dst.data.size() / dst.pitch;
      const uint64_t row_bytes = src.pitch < dst.pitch ? src.pitch : dst.pitch;
      for (uint64_t r = 0; r < rows; ++r) dst.data.subview(r * dst.pitch, row_bytes).copy_from(got.subview(r * src.pitch, row_bytes));
    } else {
      const uint64_t n = got.size() < dst.data.size() ? got.size() : dst.data.size();
      if (n) dst.data.first(n).copy_from(got.first(n));
    }
    const bool unlocked = kernel_.unlock(pid, made) == dxgk::status::kSuccess;
    if (!unlocked) {
      kernel_.destroy_allocation(active_.pid, made);
      return 0;
    }
  }
  return made;
}

bool DxgAccelerator::migrate_binding(const Binding& old, const Binding& now, const dxgk::AdapterCaps& cpu_caps) {
  (void)now;
  // targets
  for (UniquePointer<Target>& tp : targets_) {
    Target* t = tp.get();
    if (!t || t->pid != old.pid || t->device != old.device) continue;
    auto move_one = [&](dxgk::Handle& h, const dxgk::AllocationDesc& d) {
      if (!h) return true;
      const dxgk::Handle made = migrate_alloc(old.pid, h, d);
      if (!made) return false;
      kernel_.destroy_allocation(old.pid, h);
      h = made;
      return true;
    };
    if (t->surface) {
      const dxgk::Handle old_front = t->front, old_back = t->back;
      dxgk::AllocationDesc cd = t->color_desc;
      cd.flags = dxgk::kAllocRenderTarget | dxgk::kAllocTexture | dxgk::kAllocPresent | dxgk::kAllocShared;
      cd.format = dxgk::Format::A8R8G8B8;
      cd.width = t->width;
      cd.height = t->height;
      const dxgk::Handle nf = migrate_alloc(old.pid, old_front, cd);
      const dxgk::Handle nb = t->double_buffered && old_back && old_back != old_front ? migrate_alloc(old.pid, old_back, cd) : nf;
      if (!nf || !nb) return false;
      if (old_front) kernel_.destroy_allocation(old.pid, old_front);
      if (t->double_buffered && old_back && old_back != old_front) kernel_.destroy_allocation(old.pid, old_back);
      t->front = nf;
      t->back = nb;
      t->color = t->double_buffered ? t->back : t->front;
      if ((t->depth && !move_one(t->depth, t->depth_desc)) || (t->accum && !move_one(t->accum, t->accum_desc))) return false;
      if (t->picture) {
        kernel_.destroy_allocation(old.pid, t->picture);
        t->picture = 0;
        t->picture_width = t->picture_height = 0;
        t->picture_desc = dxgk::AllocationDesc{};
      }
      if (t->fence) {
        kernel_.destroy_sync(old.pid, t->fence);
        t->fence = 0;
      }
      if (t->picture_fence) {
        kernel_.destroy_sync(old.pid, t->picture_fence);
        t->picture_fence = 0;
      }
      if (kernel_.create_sync(active_.pid, active_.device, dxgk::SyncType::Fence, 0, 0, &t->fence) != dxgk::status::kSuccess) t->fence = 0;
      t->fence_value = 0;
      t->picture_value = 0;
    } else {
      if (!move_one(t->color, t->color_desc) || !move_one(t->depth, t->depth_desc)) return false;
    }
    t->pid = active_.pid;
    t->device = active_.device;
  }
  // textures
  for (UniquePointer<Texture>& tp : textures_) {
    Texture* t = tp.get();
    if (!t || t->pid != old.pid || t->device != old.device) continue;
    dxgk::AllocationDesc d;
    const bool depth = is_depth_format(t->format);
    const uint64_t flags = depth ? (uint64_t{dxgk::kAllocDepthStencil} | (limits_.sampled_depth ? uint64_t{dxgk::kAllocTexture} : 0))
                                 : (uint64_t{dxgk::kAllocTexture} | (t->renderable ? uint64_t{dxgk::kAllocRenderTarget} : 0));
    d.flags = static_cast<uint32_t>(flags);
    d.format = dxg_format(t->format);
    d.width = t->width;
    d.height = t->height;
    d.mip_levels = t->levels;
    d.kind = dxg_kind(t->accel_kind);
    d.layers = t->layers;
    d.samples = t->samples;
    const dxgk::Handle made = migrate_alloc(old.pid, t->alloc, d);
    if (!made) return false;
    kernel_.destroy_allocation(old.pid, t->alloc);
    t->alloc = made;
    t->pid = active_.pid;
    t->device = active_.device;
  }
  // queries
  for (UniquePointer<Query>& qp : queries_) {
    Query* q = qp.get();
    if (!q || q->pid != old.pid || q->device != old.device) continue;
    dxgk::AllocationDesc d;
    d.flags = dxgk::kAllocQueryResult;
    d.size = 8;
    const dxgk::Handle made = migrate_alloc(old.pid, q->alloc, d);
    if (!made) return false;
    kernel_.destroy_allocation(old.pid, q->alloc);
    q->alloc = made;
    q->pid = active_.pid;
    q->device = active_.device;
    q->context = now.context;
    q->in_stream = false;
    q->stream_slot = 0xFFFFFFFFu;
  }
  // buffers
  for (UniquePointer<Buffer>& bp : buffers_) {
    Buffer* b = bp.get();
    if (!b || b->pid != old.pid || b->device != old.device) continue;
    dxgk::AllocationDesc d;
    d.flags = ((b->flags & 1) ? dxgk::kAllocVertexBuffer : 0) | ((b->flags & 2) ? dxgk::kAllocIndexBuffer : 0) |
              ((b->flags & webgl::kAccelBufferStreamOutput) ? dxgk::kAllocStreamOutput : 0) |
              ((b->flags & webgl::kAccelBufferTexelBuffer) ? static_cast<uint32_t>(dxgk::kAllocUnorderedAccess) : 0);
    d.size = b->size;
    const dxgk::Handle made = migrate_alloc(old.pid, b->alloc, d);
    if (!made) return false;
    kernel_.destroy_allocation(old.pid, b->alloc);
    b->alloc = made;
    b->pid = active_.pid;
    b->device = active_.device;
  }
  // programs: shaders are compiled again for the CPU adapter, pipelines are made again on the next draw
  for (UniquePointer<Program>& pp : programs_) {
    Program* p = pp.get();
    if (!p || p->pid != old.pid || p->device != old.device) continue;
    for (const Variant& v : p->variants)
      if (v.pipeline) kernel_.destroy_pipeline(old.pid, v.pipeline);
    p->variants.clear();
    for (dxgk::Handle* h : {&p->vs, &p->fs, &p->gs, &p->hs, &p->ds})
      if (*h) kernel_.destroy_shader(old.pid, *h), *h = 0;
    if (!compile_program(*p, p->vs_tgsi.c_str(), p->fs_tgsi.c_str(), p->gs_tgsi.empty() ? nullptr : p->gs_tgsi.c_str(),
                         p->tcs_tgsi.empty() ? nullptr : p->tcs_tgsi.c_str(), p->tes_tgsi.empty() ? nullptr : p->tes_tgsi.c_str()))
      return false;
  }
  // fences
  for (UniquePointer<Fence>& fp : fences_) {
    Fence* f = fp.get();
    if (!f || f->pid != old.pid || f->device != old.device) continue;
    uint64_t value = 0;
    (void)kernel_.query_sync(old.pid, f->sync, &value);
    dxgk::Handle sync = 0;
    if (kernel_.create_sync(active_.pid, active_.device, dxgk::SyncType::Fence, 0, 0, &sync) != dxgk::status::kSuccess || !sync) return false;
    if (value) (void)kernel_.signal_sync_gpu(active_.pid, active_.context, sync, value);
    kernel_.destroy_sync(old.pid, f->sync);
    f->sync = sync;
    f->pid = active_.pid;
    f->device = active_.device;
  }
  // blanks and vertex rings belong to the old device
  for (uint64_t i = blanks_.count(); i-- > 0;)
    if (blanks_[i].pid == old.pid && blanks_[i].device == old.device) {
      if (blanks_[i].alloc) kernel_.destroy_allocation(old.pid, blanks_[i].alloc);
      blanks_.remove_at(i);
    }
  destroy_vertex_rings(old.pid, old.device);
  (void)cpu_caps;
  return true;
}

webgl::IAccelerator* DxgAccelerator::bind_transport_context(uint64_t pid, uint64_t device, uint64_t context) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_ || !pid || !device || !context || pid > 0xFFFFFFFFu || device > 0xFFFFFFFFu || context > 0xFFFFFFFFu) return nullptr;
  Binding b{static_cast<dxgk::ProcessId>(pid), static_cast<dxgk::Handle>(device), static_cast<dxgk::Handle>(context)};
  for (const UniquePointer<Bound>& bound : bound_)
    if (bound->binding_.pid == b.pid && bound->binding_.device == b.device && bound->binding_.context == b.context) return bound.get();
  UniquePointer<Bound> made = UniquePointer<Bound>::make(allocator_, *this, b);
  if (!made) return nullptr;
  Bound* result = made.get();
  if (!bound_.push_back(static_cast<UniquePointer<Bound>&&>(made))) return nullptr;
  return result;
}

void DxgAccelerator::release_process(uint64_t pid) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!pid || pid == pid_) return;
  // (the transport's process already owns this dxgk process id; closing it here closes the devices and contexts made for it, as the design says; doing it
  // twice is harmless, and queued work's allocations stay alive through the kernel's own references until it has run)
  destroy_vertex_rings(static_cast<dxgk::ProcessId>(pid));
  kernel_.close_process(static_cast<dxgk::ProcessId>(pid));
  for (uint64_t i = bound_.count(); i-- > 0;)
    if (bound_[i] && bound_[i]->binding_.pid == pid) bound_.remove_at(i);
  for (uint64_t i = fallbacks_.count(); i-- > 0;)
    if (fallbacks_[i].from.pid == pid) fallbacks_.remove_at(i);
}

bool DxgAccelerator::flush_stream() {
  if (!ok_) return false;
  const Binding saved = active_;
  if (!stream_.ok()) {
    for (UniquePointer<Query>& qp : queries_)
      if (qp && qp->in_stream) {
        qp->in_stream = false;
        qp->stream_slot = 0xFFFFFFFFu;
      }
    active_ = stream_binding_;
    for (uint32_t i = 0; i < stream_owned_count_; ++i) kernel_.destroy_allocation(active_.pid, stream_owned_[i]);
    stream_owned_count_ = 0;
    stream_.clear();
    reset_stream_predicate();
    stream_allocs_.count = 0;
    active_ = saved;
    return failed("out of memory for the command stream");
  }
  if (stream_.view().size() == 0) return true;
  // (queries still open are ended in this stream; the next stream begins them again with kQueryAccumulate)
  for (UniquePointer<Query>& qp : queries_) {
    if (!qp || !qp->in_stream) continue;
    stream_.end_query(qp->stream_slot, 0);
    qp->in_stream = false;
    qp->stream_slot = 0xFFFFFFFFu;
  }
  if (!stream_.ok()) {
    for (UniquePointer<Query>& qp : queries_)
      if (qp && qp->open) qp->started = false;
    active_ = stream_binding_;
    for (uint32_t i = 0; i < stream_owned_count_; ++i) kernel_.destroy_allocation(active_.pid, stream_owned_[i]);
    stream_owned_count_ = 0;
    stream_.clear();
    reset_stream_predicate();
    stream_allocs_.count = 0;
    active_ = saved;
    return failed("out of memory for the command stream");
  }
  // (the stream was recorded under stream_binding_: it must be submitted on that process's context with that process's allocation handles)
  active_ = stream_binding_;
  const dxgk::NtStatus st = kernel_.render(active_.pid, active_.context, stream_.view(), ArrayView<const dxgk::Handle>(stream_allocs_.handles, stream_allocs_.count));
  for (uint32_t i = 0; i < stream_owned_count_; ++i) kernel_.destroy_allocation(active_.pid, stream_owned_[i]);
  stream_owned_count_ = 0;
  stream_.clear();
  reset_stream_predicate();
  stream_allocs_.count = 0;
  active_ = saved;
  if (st != dxgk::status::kSuccess) return failed("the kernel refused the recorded stream");
  return true;
}

bool DxgAccelerator::ensure_stream_room(uint32_t allocations, uint64_t bytes) {
  const auto binds = [&](const Query& q) { return q.pid == active_.pid && q.device == active_.device && q.context == active_.context; };
  const auto count_open = [&](bool in_stream) {
    uint32_t n = 0;
    for (const UniquePointer<Query>& qp : queries_)
      if (qp && qp->open && !qp->time && qp->in_stream == in_stream && binds(*qp)) ++n;
    return n;
  };
  if (stream_.view().size() > 0 && (stream_binding_.pid != active_.pid || stream_binding_.device != active_.device || stream_binding_.context != active_.context)) {
    if (!flush_stream()) return false;
  }
  const auto room = [&]() {
    const uint32_t pending = count_open(false), closing = count_open(true);
    return stream_.ok() && stream_allocs_.count + allocations + pending + 1 <= 40 && stream_owned_count_ + 1 < 40 &&
           stream_.view().size() + bytes + 64 + uint64_t{pending + closing} * 16 <= (512u << 10);
  };
  if (!room()) {
    if (!flush_stream()) return false;
    if (!room()) return false;
  }
  if (stream_.view().size() == 0) {
    stream_binding_ = active_;
    // (queries that were open when the last stream ended begin again here, adding to the count already written)
    for (UniquePointer<Query>& qp : queries_) {
      Query* q = qp.get();
      if (!q || !q->open || q->in_stream || q->time || !binds(*q)) continue;
      const uint32_t slot = stream_allocs_.add(q->alloc);
      if (slot == 0xFFFFFFFFu) return false;
      stream_.begin_query(slot, 0, q->kind | (q->stream << 8) | (q->started ? dxgk::kQueryAccumulate : 0u));
      if (!stream_.ok()) return false;
      q->stream_slot = slot;
      q->in_stream = true;
      q->started = true;
    }
  }
  return true;
}

void DxgAccelerator::flush() {
  kernel::ScopedRecursiveMutex guard(lock_);
  flush_stream();
}

bool DxgAccelerator::adapter_caps(webgl::AccelCaps* out) const {
  if (!out) return false;
  kernel::ScopedRecursiveMutex guard(const_cast<DxgAccelerator&>(*this).lock_);
  out->max_texture_dimension = caps_.max_texture_dimension;
  out->max_vertex_attributes = caps_.max_vertex_attributes;
  out->max_varyings = caps_.max_varyings;
  out->max_texture_units = caps_.max_texture_units;
  out->max_color_targets = caps_.max_color_targets;
  out->max_vertex_buffers = caps_.max_vertex_buffers;
  out->max_push_constant_bytes = caps_.max_push_constant_bytes;
  out->sample_counts = caps_.sample_counts;
  out->features = caps_.features;
  out->features2 = caps_.features2;
  out->features3 = caps_.features3;
  out->features4 = caps_.features4;
  out->mipmaps = caps_.mipmaps;
  out->stencil = caps_.stencil;
  out->accelerated = caps_.accelerated;
  return true;
}

webgl::AccelLimits DxgAccelerator::limits_of(const dxgk::AdapterCaps& caps) {
  webgl::AccelLimits l;
  uint32_t rows = caps.max_push_constant_bytes / 16;
  if (rows > 960) rows = 960;
  l.const_rows = rows < 8 ? 8 : rows;
  l.attributes = caps.max_vertex_attributes < 16 ? caps.max_vertex_attributes : 16;
  l.varyings = caps.max_varyings < 16 ? caps.max_varyings : 16;
  l.textures = caps.max_texture_units < 16 ? caps.max_texture_units : 16;
  const uint32_t f = caps.features, f2 = caps.features2;
  l.blend_state = (f & graphics::kFeatureBlendState) != 0;
  l.lines = (f & graphics::kFeatureLines) != 0;
  l.geometry = (f & graphics::kFeatureGeometryShaders) != 0;
  l.tessellation = (f & graphics::kFeatureTessellation) != 0;
  l.clip_distances = (f & graphics::kFeatureClipDistances) != 0;
  l.float_textures = (f & graphics::kFeatureFloatFormats) != 0;
  l.control_varyings = l.tessellation ? l.varyings : 0;
  l.color_upload = true;
  l.image_colors = (f & graphics::kFeatureMultipleTargets) ? (caps.max_color_targets < webgl::kAccelMaxColors ? caps.max_color_targets : webgl::kAccelMaxColors) : 1;
  if (l.image_colors == 0) l.image_colors = 1;
  l.float_images = l.float_textures;
  l.srgb_images = (f & graphics::kFeatureSrgbFormats) != 0;
  l.snorm_images = l.snorm_textures = (f & graphics::kFeatureSnormFormats) != 0;
  l.integer_images = l.integer_textures = (f & graphics::kFeatureIntegerFormats) != 0;
  l.single_channel_formats = (f2 & graphics::kFeature2SingleChannelFormats) != 0;
  l.sampled_depth = (f2 & graphics::kFeature2DepthTextures) != 0 && caps.textures;
  l.depth_transfer = (f2 & graphics::kFeature2DepthCopies) != 0;
  l.layered_depth = l.depth_transfer && l.sampled_depth && (f & graphics::kFeatureTextureKinds) != 0 && (f2 & graphics::kFeature2LayeredTargets) != 0;
  l.layered_colors = (f & graphics::kFeatureTextureKinds) != 0 && (f2 & graphics::kFeature2LayeredTargets) != 0;
  l.draw_buffer_gaps = (caps.features4 & graphics::kFeature4ColorTargetGaps) != 0;
  l.mip_images = caps.mipmaps;
  l.instancing = (f & graphics::kFeatureInstancing) && caps.max_vertex_buffers >= 2;
  l.independent_blend = (f & graphics::kFeatureIndependentBlend) && l.blend_state;
  l.depth_bias = (f2 & graphics::kFeature2RasterizerState) != 0;
  l.layered_textures = (f & graphics::kFeatureTextureKinds) != 0;
  l.stencil = caps.stencil;
  l.logic_ops = (f2 & graphics::kFeature2LogicOps) != 0;
  l.line_modes = (f2 & graphics::kFeature2LineModes) != 0;
  l.point_size = (caps.features3 & graphics::kFeature3PointSize) != 0;
  l.provoking_last = (caps.features3 & graphics::kFeature3ProvokingVertexLast) != 0;
  l.polygon_modes = (f2 & graphics::kFeature2RasterizerState) != 0;
  l.polygon_point = (caps.features3 & graphics::kFeature3PolygonModes) != 0;
  l.separate_fill_modes = (caps.features3 & graphics::kFeature3SeparateFillModes) != 0;
  l.blend_constant = l.blend_state && caps.blend_constant;
  l.occlusion_queries = (f & graphics::kFeatureOcclusionQueries) != 0;
  l.conditional_render = l.occlusion_queries;
  l.depth_clamp = (f2 & graphics::kFeature2RasterizerState) != 0;
  l.sampler_state = (f & graphics::kFeatureAddressModes) && (f2 & graphics::kFeature2SamplerState) && (f2 & graphics::kFeature2SeparateFilters);
  l.max_anisotropy = l.sampler_state ? 16 : 1;
  l.texture_levels = (f & graphics::kFeatureTextureKinds) && (f2 & graphics::kFeature2MipmappedLayers) && caps.mipmaps;
  l.kept_vertices = false;
  l.resident_buffers = true;
  l.stream_output = (f & graphics::kFeatureStreamOutput) != 0;
  l.statistics_queries = l.stream_output && l.occlusion_queries && (f & graphics::kFeatureStatisticsQueries) != 0;
  l.time_queries = l.occlusion_queries && (f & graphics::kFeatureTimestampQueries) != 0;
  l.multisample = (f & graphics::kFeatureMultisample) && (caps.sample_counts & (1u << 4)) ? 4 : 0;
  l.multisample_textures = l.multisample && (caps.features3 & graphics::kFeature3MultisampleLoads) != 0;
  l.multisample_arrays = l.multisample_textures && (caps.features3 & graphics::kFeature3MultisampleArrays) != 0;
  l.multisample_depth_textures = l.multisample && (caps.features3 & graphics::kFeature3MultisampleDepthLoads) != 0;
  l.texel_buffers = l.resident_buffers && (f & graphics::kFeatureCompute) != 0 && (f2 & graphics::kFeature2TexelBuffers) != 0 && (f2 & graphics::kFeature2StorageImagesInDraws) != 0;
  l.vertex_buffers = caps.max_vertex_buffers < webgl::kAccelMaxStreamBuffers ? caps.max_vertex_buffers : webgl::kAccelMaxStreamBuffers;
  if (l.vertex_buffers == 0) l.vertex_buffers = 1;
  return l;
}

bool DxgAccelerator::failed(const char* why, uint32_t stage) {
  failure_ = why;
  failure_stage_ = stage;
  return false;
}

DxgAccelerator::Program* DxgAccelerator::program_at(uint32_t handle) {
  return handle && handle <= programs_.count() ? programs_[handle - 1].get() : nullptr;
}
DxgAccelerator::Texture* DxgAccelerator::texture_at(uint32_t handle) {
  return handle && handle <= textures_.count() ? textures_[handle - 1].get() : nullptr;
}
DxgAccelerator::Fence* DxgAccelerator::fence_at(uint32_t handle) {
  return handle && handle <= fences_.count() ? fences_[handle - 1].get() : nullptr;
}
DxgAccelerator::Target* DxgAccelerator::target_at(uint32_t handle) {
  return handle && handle <= targets_.count() ? targets_[handle - 1].get() : nullptr;
}

DxgAccelerator::Buffer* DxgAccelerator::buffer_at(uint32_t handle) {
  return handle && handle <= buffers_.count() ? buffers_[handle - 1].get() : nullptr;
}

uint32_t DxgAccelerator::add_buffer(UniquePointer<Buffer>&& b) {
  for (uint64_t i = 0; i < buffers_.count(); ++i)
    if (!buffers_[i]) {
      buffers_[i] = static_cast<UniquePointer<Buffer>&&>(b);
      return static_cast<uint32_t>(i + 1);
    }
  if (!buffers_.push_back(static_cast<UniquePointer<Buffer>&&>(b))) return 0;
  return static_cast<uint32_t>(buffers_.count());
}

uint32_t DxgAccelerator::create_buffer(uint64_t size, uint32_t flags) {
  if (!ok_ || !size || !(flags & (3u | webgl::kAccelBufferStreamOutput | webgl::kAccelBufferTexelBuffer)) || (flags & ~31u)) return 0;
  if ((flags & webgl::kAccelBufferStreamOutput) && !limits_.stream_output) return 0;
  if ((flags & webgl::kAccelBufferTexelBuffer) && !limits_.texel_buffers) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  dxgk::AllocationDesc desc;
  desc.flags = ((flags & 1) ? dxgk::kAllocVertexBuffer : 0) | ((flags & 2) ? dxgk::kAllocIndexBuffer : 0) |
               ((flags & webgl::kAccelBufferStreamOutput) ? static_cast<uint32_t>(dxgk::kAllocStreamOutput) : 0) |
               ((flags & webgl::kAccelBufferTexelBuffer) ? static_cast<uint32_t>(dxgk::kAllocUnorderedAccess) : 0);
  desc.size = (size + 15) & ~uint64_t{15};
  const dxgk::Handle alloc = create_allocation(desc);
  if (!alloc) return 0;
  UniquePointer<Buffer> b = UniquePointer<Buffer>::make(allocator_);
  if (!b) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  b->alloc = alloc;
  b->pid = active_.pid;
  b->device = active_.device;
  b->size = desc.size;
  b->flags = flags;
  const uint32_t handle = add_buffer(static_cast<UniquePointer<Buffer>&&>(b));
  if (!handle) kernel_.destroy_allocation(active_.pid, alloc);
  return handle;
}

bool DxgAccelerator::write_buffer(uint32_t handle, uint64_t offset, ConstByteView data) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Buffer* b = buffer_at(handle);
  if (!b || offset > b->size || data.size() > b->size - offset) return false;
  if (!data.size()) return true;
  // (a recorded stream may still read the buffer: the write is ordered after it)
  if (!flush_stream()) return false;
  if (!owned(b->pid, b->device)) return false;
  dxgk::LockResult lr;
  if (kernel_.lock(b->pid, b->alloc, 0, 0, &lr) != dxgk::status::kSuccess) return false;
  bool ok = lr.data.size() >= offset + data.size();
  if (ok) lr.data.subview(offset, data.size()).copy_from(data);
  const bool unlocked = kernel_.unlock(b->pid, b->alloc) == dxgk::status::kSuccess;
  return ok && unlocked;
}

bool DxgAccelerator::read_buffer(uint32_t handle, uint64_t offset, ByteView data) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Buffer* b = buffer_at(handle);
  if (!b || offset > b->size || data.size() > b->size - offset) return false;
  if (!data.size()) return true;
  if (!flush_stream()) return false;
  if (!owned(b->pid, b->device)) return false;
  dxgk::LockResult lr;
  if (kernel_.lock(b->pid, b->alloc, dxgk::kLockReadOnly, 0, &lr) != dxgk::status::kSuccess) return false;
  bool ok = lr.data.size() >= offset + data.size();
  if (ok) data.copy_from(lr.data.subview(offset, data.size()));
  const bool unlocked = kernel_.unlock(b->pid, b->alloc) == dxgk::status::kSuccess;
  return ok && unlocked;
}

bool DxgAccelerator::stream_output_position(uint32_t handle, uint64_t* offset) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Buffer* b = buffer_at(handle);
  if (!b || !offset || !owned(b->pid, b->device) || !limits_.stream_output) return false;
  if (!flush_stream()) return false;
  return kernel_.query_stream_output(b->pid, b->alloc, offset) == dxgk::status::kSuccess;
}

void DxgAccelerator::destroy_buffer(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  flush_stream();
  Buffer* b = buffer_at(handle);
  if (!b) return;
  // (dxgk keeps the allocation alive until queued submissions that name it have run)
  if (b->alloc) kernel_.destroy_allocation(b->pid, b->alloc);
  buffers_[handle - 1].reset();
}

bool DxgAccelerator::begin_conditional_render(uint32_t handle, bool inverted) {
  Query* q = query_at(handle);
  if (!ok_ || !limits_.conditional_render || !q || q->open || !q->started) return false;
  if (q->pid != active_.pid || q->device != active_.device || q->context != active_.context) return false;
  operation_predicate_ = handle;
  operation_predicate_inverted_ = inverted;
  return true;
}

// Writes the stream's predication if it is not what the operation being recorded needs. The stream starts without one, and a new stream after a
// flush needs it again: the caller has made room (ensure_stream_room counts one allocation and a packet for it).
bool DxgAccelerator::apply_predicate() {
  const uint32_t handle = operation_predicate_;
  const bool inverted = operation_predicate_inverted_;
  if (!stream_predicate_written_ && handle == 0) return true;
  if (stream_predicate_written_ && stream_predicate_ == handle && stream_predicate_inverted_ == inverted) return true;
  if (handle == 0) {
    stream_.clear_predication();
  } else {
    Query* q = query_at(handle);
    if (!q || q->open || !q->started) return failed("a query the device cannot predicate on");
    const uint32_t slot = stream_allocs_.add(q->alloc);
    if (slot == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
    stream_.set_predication(slot, 0, inverted ? dxgk::kPredicationInverted : 0u);
  }
  if (!stream_.ok()) return failed("out of memory for the command stream");
  stream_predicate_ = handle;
  stream_predicate_inverted_ = inverted;
  stream_predicate_written_ = true;
  return true;
}

dxgk::Handle DxgAccelerator::create_allocation(const dxgk::AllocationDesc& desc) {
  dxgk::Handle h = 0;
  if (kernel_.create_allocation(active_.pid, active_.device, desc, &h) != dxgk::status::kSuccess) return 0;
  return h;
}

DxgAccelerator::VertexRing* DxgAccelerator::vertex_ring_for(const Binding& b) {
  for (VertexRing& r : vertex_rings_)
    if (r.binding.pid == b.pid && r.binding.device == b.device && r.binding.context == b.context) return &r;
  return nullptr;
}

void DxgAccelerator::destroy_vertex_rings(dxgk::ProcessId pid, dxgk::Handle device) {
  for (uint64_t i = vertex_rings_.count(); i-- > 0;) {
    VertexRing& r = vertex_rings_[i];
    if (r.binding.pid != pid || (device && r.binding.device != device)) continue;
    if (r.alloc) kernel_.destroy_allocation(r.binding.pid, r.alloc);
    vertex_rings_.remove_at(i);
  }
}

// Places a draw's CPU-laid-out vertices into its binding's reusable vertex ring. The caller records the returned allocation and byte offset in
// the stream; the ring keeps the bytes until they are no longer read. A wrap flushes the stream that still names the earlier slices, and a slice
// larger than the ring gets a larger ring (the old one is freed after the stream that names it has been handed to the kernel).
bool DxgAccelerator::stage_vertices(ConstByteView vertices, dxgk::Handle* alloc, uint32_t* offset) {
  if (!vertices.size() || vertices.size() > dxgk::kMaxBufferBytes) return failed("too many vertices for a vertex buffer");
  const uint64_t aligned = (vertices.size() + 15) & ~uint64_t{15};
  VertexRing* ring = vertex_ring_for(active_);
  if (!ring || aligned > ring->capacity) {
    if (ring) {
      if (!flush_stream()) return false;
      dxgk::Handle old = ring->alloc;
      const dxgk::ProcessId old_pid = ring->binding.pid;
      uint64_t cap = 1u << 20;
      while (cap < aligned) cap <<= 1;
      dxgk::AllocationDesc d;
      d.flags = dxgk::kAllocVertexBuffer;
      d.size = cap;
      const dxgk::Handle made = create_allocation(d);
      if (!made) return failed("the device refused a vertex buffer");
      ring->alloc = made;
      ring->capacity = cap;
      ring->head = 0;
      ring->binding = active_;
      kernel_.destroy_allocation(old_pid, old);
    } else {
      uint64_t cap = 1u << 20;
      while (cap < aligned) cap <<= 1;
      dxgk::AllocationDesc d;
      d.flags = dxgk::kAllocVertexBuffer;
      d.size = cap;
      const dxgk::Handle made = create_allocation(d);
      if (!made) return failed("the device refused a vertex buffer");
      VertexRing added;
      added.binding = active_;
      added.alloc = made;
      added.capacity = cap;
      added.head = 0;
      if (!vertex_rings_.push_back(added)) {
        kernel_.destroy_allocation(active_.pid, made);
        return failed("out of memory for the vertex ring");
      }
      ring = &vertex_rings_[vertex_rings_.count() - 1];
    }
  } else if (ring->head > ring->capacity - aligned) {
    if (!flush_stream()) return false;
    ring->head = 0;
  }
  const uint64_t at = ring->head;
  if (at > 0xFFFFFFFFull || aligned > 0xFFFFFFFFull - at) return failed("a vertex buffer offset the device cannot take");
  dxgk::Kernel::BufferWrite write;
  write.allocation = ring->alloc;
  write.offset = at;
  write.bytes = vertices;
  if (kernel_.write_buffers(ring->binding.pid, ArrayView<const dxgk::Kernel::BufferWrite>(&write, 1)) != dxgk::status::kSuccess)
    return failed("a vertex buffer the device would not take");
  ring->head = at + aligned;
  *alloc = ring->alloc;
  *offset = static_cast<uint32_t>(at);
  return true;
}

uint32_t DxgAccelerator::add_texture(UniquePointer<Texture>&& t) {
  for (uint64_t i = 0; i < textures_.count(); ++i)
    if (!textures_[i]) {
      textures_[i] = static_cast<UniquePointer<Texture>&&>(t);
      return static_cast<uint32_t>(i + 1);
    }
  if (!textures_.push_back(static_cast<UniquePointer<Texture>&&>(t))) return 0;
  return static_cast<uint32_t>(textures_.count());
}
uint32_t DxgAccelerator::add_program(UniquePointer<Program>&& p) {
  for (uint64_t i = 0; i < programs_.count(); ++i)
    if (!programs_[i]) {
      programs_[i] = static_cast<UniquePointer<Program>&&>(p);
      return static_cast<uint32_t>(i + 1);
    }
  if (!programs_.push_back(static_cast<UniquePointer<Program>&&>(p))) return 0;
  return static_cast<uint32_t>(programs_.count());
}

bool DxgAccelerator::compile_program(Program& p, const char* vs_tgsi, const char* fs_tgsi, const char* gs_tgsi, const char* tcs_tgsi, const char* tes_tgsi) {
  webgl::DxbcLimits dl;
  dl.const_rows = limits_.const_rows;
  dl.attributes = limits_.attributes;
  dl.varyings = limits_.varyings;
  dl.samplers = limits_.textures;
  dl.colors = limits_.image_colors < graphics::kMaxColorTargets ? limits_.image_colors : graphics::kMaxColorTargets;
  if (dl.colors == 0) dl.colors = 1;
  dl.patch_vertices = p.patch_vertices ? p.patch_vertices : 3;
  dl.control_points = p.control_points ? p.control_points : dl.patch_vertices;
  dl.tess_domain = p.tess_domain;
  dl.tess_partitioning = p.tess_partitioning;
  dl.tess_output = p.tess_output;
  ByteBuffer vs(allocator_), fs(allocator_), gs(allocator_), tcs(allocator_), tes(allocator_);
  const char* why = nullptr;
  uint32_t stage = 0;
  const auto translate = [&](const char* text, ByteBuffer* out, uint32_t at) {
    stage = at;
    return webgl::translate_tgsi_to_dxbc(allocator_, StringView(text), out, &why, dl, true);
  };
  if (!translate(vs_tgsi, &vs, 0) || !translate(fs_tgsi, &fs, 1) || (gs_tgsi && !translate(gs_tgsi, &gs, 2)) || (tcs_tgsi && !translate(tcs_tgsi, &tcs, 3)) ||
      (tes_tgsi && !translate(tes_tgsi, &tes, 4))) {
    failure_ = why ? why : "the shader translator refused a shader";
    failure_stage_ = stage;
    return false;
  }
  dxgk::ShaderDesc sd;
  sd.kind = dxgk::ShaderKind::Dxbc;
  sd.constant_base = 0;
  struct Stage {
    graphics::ShaderStage stage;
    const ByteBuffer* code;
    dxgk::Handle* handle;
  } stages[] = {{graphics::ShaderStage::Vertex, &vs, &p.vs}, {graphics::ShaderStage::Fragment, &fs, &p.fs}, {graphics::ShaderStage::Geometry, &gs, &p.gs},
                {graphics::ShaderStage::Hull, &tcs, &p.hs}, {graphics::ShaderStage::Domain, &tes, &p.ds}};
  for (const Stage& s : stages) {
    *s.handle = 0;
    if (!s.code->size()) continue;
    sd.stage = s.stage;
    sd.code = s.code->view();
    if (kernel_.create_shader(active_.pid, active_.device, sd, s.handle) != dxgk::status::kSuccess || !*s.handle) {
      for (dxgk::Handle* h : {&p.vs, &p.fs, &p.gs, &p.hs, &p.ds})
        if (*h) kernel_.destroy_shader(active_.pid, *h), *h = 0;
      return false;
    }
  }
  p.pid = active_.pid;
  p.device = active_.device;
  return true;
}

uint32_t DxgAccelerator::create_program(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures) {
  if (!ok_ || !vs_tgsi || !fs_tgsi) return 0;
  if (attributes > limits_.attributes || varyings > limits_.varyings || textures > limits_.textures) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  UniquePointer<Program> p = UniquePointer<Program>::make(allocator_, allocator_);
  if (!p) return 0;
  p->attributes = attributes;
  p->varyings = varyings;
  p->textures = textures;
  p->vs_tgsi.assign(StringView(vs_tgsi));
  p->fs_tgsi.assign(StringView(fs_tgsi));
  if (!compile_program(*p, vs_tgsi, fs_tgsi, nullptr, nullptr, nullptr)) return 0;
  if (textures && !pipeline_for(*p, webgl::AccelState(), 1)) {
    release_program(*p);
    failed("the device refused the pipeline");
    return 0;
  }
  return add_program(static_cast<UniquePointer<Program>&&>(p));
}

uint32_t DxgAccelerator::create_program_stages(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures,
                                               const webgl::AccelStages& stages) {
  if (!ok_ || !vs_tgsi || !fs_tgsi || (!stages.gs && !stages.tcs && !stages.tes && stages.stream_output_count == 0))
    return create_program(vs_tgsi, fs_tgsi, attributes, varyings, textures);
  if (stages.stream_output_count) {
    if (!limits_.stream_output) {
      failed("stream output on a device without it");
      return 0;
    }
    if (stages.stream_output_count > webgl::kAccelMaxStreamOutputEntries) {
      failed("too many stream output entries");
      return 0;
    }
    uint32_t bytes[webgl::kAccelMaxStreamOutputBuffers] = {};
    int32_t stream_of[webgl::kAccelMaxStreamOutputBuffers] = {-1, -1, -1, -1};
    for (uint32_t e = 0; e < stages.stream_output_count; ++e) {
      const webgl::AccelStreamOutputEntry& en = stages.stream_output[e];
      if (en.buffer >= webgl::kAccelMaxStreamOutputBuffers || en.stream >= graphics::kMaxGeometryStreams || en.output > varyings || en.component_count == 0 ||
          en.component_count > 4 || en.start_component > 3 || en.start_component + en.component_count > 4 || (stages.gs ? false : en.stream != 0)) {
        failed("a stream output entry the device cannot take");
        return 0;
      }
      if (stream_of[en.buffer] >= 0 && stream_of[en.buffer] != en.stream) {
        failed("a transform feedback buffer with two streams");
        return 0;
      }
      stream_of[en.buffer] = en.stream;
      bytes[en.buffer] += 4u * en.component_count;
    }
    for (uint32_t b = 0; b < webgl::kAccelMaxStreamOutputBuffers; ++b)
      if (stream_of[b] >= 0 && (stages.stream_output_stride[b] < bytes[b] || stages.stream_output_stride[b] % 4 || stages.stream_output_stride[b] > 2048)) {
        failed("a stream output stride the device cannot take");
        return 0;
      }
  }
  if (attributes > limits_.attributes || varyings > limits_.varyings || textures > limits_.textures) {
    failed("the program needs more attributes, varyings or textures than the device has");
    return 0;
  }
  if (stages.gs && !limits_.geometry) {
    failed("geometry shaders on a device without them", 2);
    return 0;
  }
  if ((stages.tcs != nullptr) != (stages.tes != nullptr)) {
    failed(stages.tes ? "an evaluation shader without a control shader is not supported by the device" : "a control shader without an evaluation shader is not supported by the device",
           stages.tes ? 4 : 3);
    return 0;
  }
  if (stages.tes && !limits_.tessellation) {
    failed("tessellation shaders on a device without them", 4);
    return 0;
  }
  if (stages.gs && stages.tes) {
    failed("geometry after tessellation is not supported by the device", 2);
    return 0;
  }
  if (stages.tes && (stages.patch_vertices == 0 || stages.patch_vertices > graphics::kMaxPatchControlPoints)) {
    failed("a patch size the device does not support", 4);
    return 0;
  }
  kernel::ScopedRecursiveMutex guard(lock_);
  UniquePointer<Program> p = UniquePointer<Program>::make(allocator_, allocator_);
  if (!p) return 0;
  p->attributes = attributes;
  p->varyings = varyings;
  p->textures = textures;
  p->patch_vertices = stages.patch_vertices;
  p->control_points = stages.tcs_vertices ? stages.tcs_vertices : (stages.tes ? stages.patch_vertices : 0);
  p->gs_input = stages.gs_input;
  p->gs_output = stages.gs_output;
  p->gs_max_vertices = stages.gs_max_vertices;
  p->gs_invocations = stages.gs_invocations ? stages.gs_invocations : 1;
  p->tess_domain = stages.tess_domain;
  p->tess_partitioning = stages.tess_partitioning;
  p->tess_output = stages.tess_output;
  p->stream_output_count = stages.stream_output_count;
  for (uint32_t e = 0; e < p->stream_output_count; ++e) p->stream_output[e] = stages.stream_output[e];
  for (uint32_t b = 0; b < webgl::kAccelMaxStreamOutputBuffers; ++b) p->stream_output_stride[b] = stages.stream_output_stride[b];
  p->vs_tgsi.assign(StringView(vs_tgsi));
  p->fs_tgsi.assign(StringView(fs_tgsi));
  if (stages.gs) p->gs_tgsi.assign(StringView(stages.gs));
  if (stages.tcs) p->tcs_tgsi.assign(StringView(stages.tcs));
  if (stages.tes) p->tes_tgsi.assign(StringView(stages.tes));
  if (!compile_program(*p, vs_tgsi, fs_tgsi, stages.gs, stages.tcs, stages.tes)) return 0;
  if (textures && !pipeline_for(*p, webgl::AccelState(), 1)) {
    release_program(*p);
    failed("the device refused the pipeline");
    return 0;
  }
  return add_program(static_cast<UniquePointer<Program>&&>(p));
}

void DxgAccelerator::release_program(Program& p) {
  for (Variant& v : p.variants)
    if (v.pipeline) kernel_.destroy_pipeline(p.pid, v.pipeline);
  p.variants.clear();
  for (dxgk::Handle* h : {&p.vs, &p.fs, &p.gs, &p.hs, &p.ds})
    if (*h) kernel_.destroy_shader(p.pid, *h), *h = 0;
  p.attributes = p.varyings = p.textures = 0;
}

void DxgAccelerator::destroy_program(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  flush_stream();
  Program* p = program_at(handle);
  if (!p) return;
  release_program(*p);
  programs_[handle - 1].reset();
}

dxgk::Handle DxgAccelerator::make_image(webgl::AccelFormat format, uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind, uint32_t levels, uint64_t flags, uint32_t samples) {
  if (w == 0 || h == 0 || w > caps_.max_texture_dimension || h > caps_.max_texture_dimension || levels == 0 || levels > mip_level_limit({w, h})) return 0;
  dxgk::AllocationDesc desc;
  desc.flags = static_cast<uint32_t>(flags);
  desc.format = dxg_format(format);
  desc.width = w;
  desc.height = h;
  desc.mip_levels = levels;
  desc.kind = dxg_kind(kind);
  desc.layers = layers;
  desc.samples = samples;
  return create_allocation(desc);
}

uint32_t DxgAccelerator::create_image_samples(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t samples, uint32_t layers) {
  if (!ok_ || !limits_.multisample || samples < 2 || samples > limits_.multisample || w == 0 || h == 0 || w > caps_.max_texture_dimension || h > caps_.max_texture_dimension) return 0;
  if (layers == 0 || layers > graphics::kMaxTextureLayers || (layers > 1 && !limits_.multisample_arrays)) return 0;
  using webgl::AccelFormat;
  bool depth = false;
  if (format == AccelFormat::Rgba8) {
  } else if (format == AccelFormat::Depth || format == AccelFormat::DepthStencil) {
    if (layers > 1 && !limits_.multisample_arrays) return 0;
    if (format == AccelFormat::DepthStencil && !limits_.stencil) return 0;
    depth = true;
  } else {
    return 0;
  }
  const uint64_t flags = depth ? (uint64_t{dxgk::kAllocDepthStencil} | (limits_.multisample_depth_textures ? uint64_t{dxgk::kAllocTexture} : 0))
                               : (uint64_t{dxgk::kAllocTexture} | uint64_t{dxgk::kAllocRenderTarget});
  kernel::ScopedRecursiveMutex guard(lock_);
  const dxgk::Handle alloc = make_image(format, w, h, layers, layers > 1 ? webgl::AccelKind::Array : webgl::AccelKind::Plain, 1, flags, samples);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = w;
  t->height = h;
  t->levels = 1;
  t->layers = layers;
  t->format = format;
  t->kind = layers > 1 ? graphics::TextureKind::Texture2DArray : graphics::TextureKind::Texture2D;
  t->accel_kind = layers > 1 ? webgl::AccelKind::Array : webgl::AccelKind::Plain;
  t->renderable = true;
  t->samples = samples;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

bool DxgAccelerator::resolve_image(uint32_t destination, uint32_t source, uint32_t source_layer) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_) return failed("no adapter");
  Texture* d = texture_at(destination);
  Texture* s = texture_at(source);
  if (!d || !s || !owned(d->pid, d->device) || !owned(s->pid, s->device)) return failed("no such image to resolve");
  if (s->samples <= 1 || d->samples != 1 || d->format != s->format || d->width != s->width || d->height != s->height) return failed("a resolve of images that do not fit");
  if (source_layer >= s->layers) return failed("a layer of the multisampled image that is not there");
  if (is_depth_format(s->format) && !limits_.multisample_depth_textures) return failed("a multisampled depth resolve on a device without multisample depth");
  if (!ensure_stream_room(2, 64)) return false;
  const uint32_t di = stream_allocs_.add(d->alloc), si = stream_allocs_.add(s->alloc);
  if (di == 0xFFFFFFFFu || si == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  const uint32_t mode = is_depth_format(s->format) ? 1 : 0;
  if (source_layer > 0) stream_.resolve_region_layer(di, si, mode, source_layer);
  else stream_.resolve_region(di, si, mode);
  if (!stream_.ok()) return failed("out of memory for the command stream");
  return true;
}

uint32_t DxgAccelerator::create_texture(uint32_t w, uint32_t h) {
  if (!ok_) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  const dxgk::Handle alloc = make_image(webgl::AccelFormat::Rgba8, w, h, 1, webgl::AccelKind::Plain, 1, dxgk::kAllocTexture);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = w;
  t->height = h;
  t->format = webgl::AccelFormat::Rgba8;
  t->kind = graphics::TextureKind::Texture2D;
  t->accel_kind = webgl::AccelKind::Plain;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

uint32_t DxgAccelerator::create_texture_float(uint32_t w, uint32_t h) {
  if (!ok_ || !limits_.float_textures) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  const dxgk::Handle alloc = make_image(webgl::AccelFormat::Rgba32F, w, h, 1, webgl::AccelKind::Plain, 1, dxgk::kAllocTexture);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = w;
  t->height = h;
  t->format = webgl::AccelFormat::Rgba32F;
  t->kind = graphics::TextureKind::Texture2D;
  t->accel_kind = webgl::AccelKind::Plain;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

void DxgAccelerator::destroy_texture(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  flush_stream();
  Texture* t = texture_at(handle);
  if (!t) return;
  if (t->alloc) kernel_.destroy_allocation(t->pid, t->alloc);
  textures_[handle - 1].reset();
}

uint32_t DxgAccelerator::create_image(uint32_t w, uint32_t h, webgl::AccelFormat format, uint32_t levels) {
  if (!ok_) return 0;
  using webgl::AccelFormat;
  if (format == AccelFormat::Rgba16F || format == AccelFormat::Rgba32F) {
    if (!limits_.float_images) return 0;
  } else if (format == AccelFormat::Rgba8Srgb) {
    if (!limits_.srgb_images) return 0;
  } else if (is_snorm_format(format)) {
    if (!limits_.snorm_images) return 0;
  } else if (is_integer_format(format)) {
    if (!limits_.integer_images) return 0;
    if ((format == AccelFormat::R32Uint || format == AccelFormat::R32Sint) && !limits_.single_channel_formats) return 0;
  } else if (format == AccelFormat::Depth) {
    if (levels != 1) return 0;
  } else if (format == AccelFormat::DepthStencil) {
    if (levels != 1 || !limits_.stencil) return 0;
  } else if (format != AccelFormat::Rgba8) {
    return 0;
  }
  if (levels != 1 && format != AccelFormat::Rgba8 && format != AccelFormat::Rgba8Srgb) return 0;
  if (levels > 1 && !limits_.mip_images) return 0;
  const bool renderable = levels == 1;
  uint64_t flags = is_depth_format(format) ? (uint64_t{dxgk::kAllocDepthStencil} | (limits_.sampled_depth ? uint64_t{dxgk::kAllocTexture} : 0)) : (uint64_t{dxgk::kAllocTexture} | (renderable ? uint64_t{dxgk::kAllocRenderTarget} : 0));
  kernel::ScopedRecursiveMutex guard(lock_);
  const dxgk::Handle alloc = make_image(format, w, h, 1, webgl::AccelKind::Plain, levels, flags);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = w;
  t->height = h;
  t->levels = levels;
  t->layers = 1;
  t->format = format;
  t->kind = graphics::TextureKind::Texture2D;
  t->accel_kind = webgl::AccelKind::Plain;
  t->renderable = renderable;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

// An array: `layers` layers of a depth or colour format, drawn into and cleared a layer at a time (or a layered pass) and sampled as a 2D array
// (AccelLimits::layered_depth, layered_colors).
uint32_t DxgAccelerator::create_image_layers(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelFormat format) {
  if (!ok_ || w == 0 || h == 0 || w > caps_.max_texture_dimension || h > caps_.max_texture_dimension || layers == 0 || layers > graphics::kMaxTextureLayers) return 0;
  const bool depth = format == webgl::AccelFormat::Depth;
  if (depth) {
    if (!limits_.layered_depth) return 0;
  } else {
    if (!limits_.layered_colors || format == webgl::AccelFormat::DepthStencil) return 0;
    using webgl::AccelFormat;
    if (format == AccelFormat::Rgba16F || format == AccelFormat::Rgba32F) {
      if (!limits_.float_images) return 0;
    } else if (format == AccelFormat::Rgba8Srgb) {
      if (!limits_.srgb_images) return 0;
    } else if (is_snorm_format(format)) {
      if (!limits_.snorm_images) return 0;
    } else if (is_integer_format(format)) {
      if (!limits_.integer_images) return 0;
      if ((format == AccelFormat::R32Uint || format == AccelFormat::R32Sint) && !limits_.single_channel_formats) return 0;
    } else if (format != AccelFormat::Rgba8) {
      return 0;
    }
  }
  kernel::ScopedRecursiveMutex guard(lock_);
  const uint64_t flags = depth ? (uint64_t{dxgk::kAllocDepthStencil} | (limits_.sampled_depth ? uint64_t{dxgk::kAllocTexture} : 0))
                               : (uint64_t{dxgk::kAllocTexture} | uint64_t{dxgk::kAllocRenderTarget});
  const dxgk::Handle alloc = make_image(format, w, h, layers, webgl::AccelKind::Array, 1, flags);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = w;
  t->height = h;
  t->levels = 1;
  t->layers = layers;
  t->format = format;
  t->kind = graphics::TextureKind::Texture2DArray;
  t->accel_kind = webgl::AccelKind::Array;
  t->renderable = true;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

uint32_t DxgAccelerator::create_layered(uint32_t w, uint32_t h, uint32_t layers, webgl::AccelKind kind) {
  if (!ok_ || !limits_.layered_textures || w == 0 || h == 0 || layers == 0 || layers > graphics::kMaxTextureLayers) return 0;
  if (kind == webgl::AccelKind::Plain) return 0;
  if (kind == webgl::AccelKind::Cube && (layers != 6 || w != h)) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  const dxgk::Handle alloc = make_image(webgl::AccelFormat::Rgba8, w, h, layers, kind, 1, dxgk::kAllocTexture);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = w;
  t->height = h;
  t->layers = layers;
  t->levels = 1;
  t->format = webgl::AccelFormat::Rgba8;
  t->kind = dxg_kind(kind);
  t->accel_kind = kind;
  t->sampled_levels = true;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

uint32_t DxgAccelerator::create_texture_levels(const webgl::AccelTextureDesc& desc) {
  if (!ok_ || !limits_.texture_levels || desc.w == 0 || desc.h == 0 || desc.levels == 0 || desc.levels > mip_level_limit({desc.w, desc.h}) || desc.layers == 0 ||
      desc.layers > graphics::kMaxTextureLayers)
    return 0;
  if (desc.blocks != webgl::AccelBlocks::None) return 0;
  if (desc.kind == webgl::AccelKind::Plain && desc.layers != 1) return 0;
  if (desc.kind == webgl::AccelKind::Cube && (desc.layers != 6 || desc.w != desc.h)) return 0;
  using webgl::AccelFormat;
  if ((desc.format == AccelFormat::Rgba16F || desc.format == AccelFormat::Rgba32F) && !limits_.float_textures) return 0;
  if (desc.format == AccelFormat::Rgba8Srgb && !limits_.srgb_images) return 0;
  if (is_snorm_format(desc.format) && !limits_.snorm_textures) return 0;
  if (is_integer_format(desc.format)) {
    if (!limits_.integer_textures) return 0;
    if ((desc.format == AccelFormat::R32Uint || desc.format == AccelFormat::R32Sint) && !limits_.single_channel_formats) return 0;
  }
  if (desc.format != AccelFormat::Rgba8 && desc.format != AccelFormat::Rgba8Srgb && desc.format != AccelFormat::Rgba16F && desc.format != AccelFormat::Rgba32F && !is_snorm_format(desc.format) &&
      !is_integer_format(desc.format))
    return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  const dxgk::Handle alloc = make_image(desc.format, desc.w, desc.h, desc.layers, desc.kind, desc.levels, dxgk::kAllocTexture);
  if (!alloc) return 0;
  UniquePointer<Texture> t = UniquePointer<Texture>::make(allocator_);
  if (!t) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  t->alloc = alloc;
  t->pid = active_.pid;
  t->device = active_.device;
  t->width = desc.w;
  t->height = desc.h;
  t->layers = desc.layers;
  t->levels = desc.levels;
  t->format = desc.format;
  t->kind = dxg_kind(desc.kind);
  t->accel_kind = desc.kind;
  t->sampled_levels = true;
  return add_texture(static_cast<UniquePointer<Texture>&&>(t));
}

uint32_t DxgAccelerator::create_target(uint32_t w, uint32_t h) {
  if (!ok_ || w == 0 || h == 0 || w > caps_.max_texture_dimension || h > caps_.max_texture_dimension) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  UniquePointer<Target> t = UniquePointer<Target>::make(allocator_);
  if (!t) return 0;
  dxgk::AllocationDesc cd;
  cd.flags = dxgk::kAllocRenderTarget;
  cd.format = dxgk::Format::A8R8G8B8;
  cd.width = w;
  cd.height = h;
  t->color_desc = cd;
  t->color = create_allocation(cd);
  cd.flags = dxgk::kAllocDepthStencil;
  cd.format = limits_.stencil ? dxgk::Format::D24S8 : dxgk::Format::D32Float;
  t->depth_desc = cd;
  t->depth = t->color ? create_allocation(cd) : 0;
  if (!t->color || !t->depth) {
    if (t->color) kernel_.destroy_allocation(active_.pid, t->color);
    if (t->depth) kernel_.destroy_allocation(active_.pid, t->depth);
    return 0;
  }
  t->width = w;
  t->height = h;
  t->pid = active_.pid;
  t->device = active_.device;
  for (uint64_t i = 0; i < targets_.count(); ++i)
    if (!targets_[i]) {
      targets_[i] = static_cast<UniquePointer<Target>&&>(t);
      return static_cast<uint32_t>(i + 1);
    }
  const dxgk::Handle target_color = t->color, target_depth = t->depth;
  if (!targets_.push_back(static_cast<UniquePointer<Target>&&>(t))) {
    if (t) t->color = t->depth = 0;
    kernel_.destroy_allocation(active_.pid, target_color);
    kernel_.destroy_allocation(active_.pid, target_depth);
    return 0;
  }
  return static_cast<uint32_t>(targets_.count());
}

uint32_t DxgAccelerator::create_surface(const webgl::AccelSurfaceDesc& d) {
  const uint32_t w = d.width ? d.width : 1, h = d.height ? d.height : 1;
  if (!ok_ || w > caps_.max_texture_dimension || h > caps_.max_texture_dimension) return 0;
  kernel::ScopedRecursiveMutex guard(lock_);
  UniquePointer<Target> t = UniquePointer<Target>::make(allocator_);
  if (!t) return 0;
  dxgk::AllocationDesc cd;
  cd.flags = dxgk::kAllocRenderTarget | dxgk::kAllocTexture | dxgk::kAllocPresent | dxgk::kAllocShared;
  cd.format = dxgk::Format::A8R8G8B8;
  cd.width = w;
  cd.height = h;
  t->color_desc = cd;
  t->front = create_allocation(cd);
  t->back = d.double_buffered && t->front ? create_allocation(cd) : t->front;
  if (d.depth || d.stencil) {
    dxgk::AllocationDesc dd;
    dd.flags = dxgk::kAllocDepthStencil;
    dd.format = d.stencil ? dxgk::Format::D24S8 : dxgk::Format::D32Float;
    dd.width = w;
    dd.height = h;
    t->depth_desc = dd;
    t->depth = create_allocation(dd);
  }
  if (d.accum) {
    dxgk::AllocationDesc ad;
    ad.flags = dxgk::kAllocTexture;
    ad.format = dxgk::Format::A32B32G32R32F;
    ad.width = w;
    ad.height = h;
    t->accum_desc = ad;
    t->accum = create_allocation(ad);
  }
  const bool ok = t->front && t->back && (!(d.depth || d.stencil) || t->depth) && (!d.accum || t->accum);
  if (!ok) {
    if (t->front) kernel_.destroy_allocation(active_.pid, t->front);
    if (d.double_buffered && t->back && t->back != t->front) kernel_.destroy_allocation(active_.pid, t->back);
    if (t->depth) kernel_.destroy_allocation(active_.pid, t->depth);
    if (t->accum) kernel_.destroy_allocation(active_.pid, t->accum);
    return 0;
  }
  if (kernel_.create_sync(active_.pid, active_.device, dxgk::SyncType::Fence, 0, 0, &t->fence) != dxgk::status::kSuccess) t->fence = 0;
  t->surface = true;
  t->double_buffered = d.double_buffered;
  t->color = d.double_buffered ? t->back : t->front;
  t->width = w;
  t->height = h;
  t->pid = active_.pid;
  t->device = active_.device;
  for (uint64_t i = 0; i < targets_.count(); ++i)
    if (!targets_[i]) {
      targets_[i] = static_cast<UniquePointer<Target>&&>(t);
      return static_cast<uint32_t>(i + 1);
    }
  const dxgk::Handle front = t->front, back = t->back, dep = t->depth, accum = t->accum;
  if (!targets_.push_back(static_cast<UniquePointer<Target>&&>(t))) {
    if (t) t->front = t->back = t->depth = t->accum = 0;
    if (front) kernel_.destroy_allocation(active_.pid, front);
    if (back && back != front) kernel_.destroy_allocation(active_.pid, back);
    if (dep) kernel_.destroy_allocation(active_.pid, dep);
    if (accum) kernel_.destroy_allocation(active_.pid, accum);
    return 0;
  }
  return static_cast<uint32_t>(targets_.count());
}

void DxgAccelerator::destroy_target(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!t) return;
  flush_stream();
  const dxgk::ProcessId pid = t->pid;
  if (t->surface) {
    if (t->front) kernel_.destroy_allocation(pid, t->front);
    if (t->double_buffered && t->back && t->back != t->front) kernel_.destroy_allocation(pid, t->back);
    if (t->depth) kernel_.destroy_allocation(pid, t->depth);
    if (t->accum) kernel_.destroy_allocation(pid, t->accum);
    if (t->fence) kernel_.destroy_sync(pid, t->fence);
    if (t->picture) kernel_.destroy_allocation(pid, t->picture);
    if (t->picture_fence) kernel_.destroy_sync(pid, t->picture_fence);
  } else {
    if (t->color) kernel_.destroy_allocation(pid, t->color);
    if (t->depth) kernel_.destroy_allocation(pid, t->depth);
  }
  targets_[handle - 1].reset();
}

void DxgAccelerator::destroy_surface(uint32_t handle) { destroy_target(handle); }

void DxgAccelerator::swap_surface(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!t || !t->surface) return;
  flush_stream();
  if (t->double_buffered) {
    const dxgk::Handle old_front = t->front;
    t->front = t->back;
    t->back = old_front;
  }
  t->color = t->double_buffered ? t->back : t->front;
  signal_target_fence(*t);
}

void DxgAccelerator::signal_target_fence(Target& t) {
  if (!t.fence || !owned(t.pid, t.device)) return;
  (void)kernel_.signal_sync_gpu(t.pid, active_.context, t.fence, ++t.fence_value);
}

bool DxgAccelerator::surface_buffers(uint32_t handle, webgl::AccelSurfaceBuffers* out) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!out || !t || !t->surface || !t->front || !owned(t->pid, t->device)) return false;
  out->front = t->front;
  out->back = t->back;
  out->fence = t->fence;
  out->width = t->width;
  out->height = t->height;
  out->format = static_cast<uint32_t>(dxgk::Format::A8R8G8B8);
  return true;
}

bool DxgAccelerator::present_surface_locked(uint32_t handle, uint64_t window, dxgk::ProcessId* out_pid, dxgk::Handle* out_source, dxgk::Handle* out_fence) {
  Target* t = target_at(handle);
  if (!t || !t->surface || !t->front || !owned(t->pid, t->device) || window == 0 || window > 0xFFFFFFFFu) return false;
  if (!t->picture || t->picture_width != t->width || t->picture_height != t->height) {
    if (t->picture) {
      flush_stream();
      kernel_.destroy_allocation(t->pid, t->picture);
      t->picture = 0;
      t->picture_width = t->picture_height = 0;
    }
    dxgk::AllocationDesc pd;
    pd.flags = dxgk::kAllocRenderTarget | dxgk::kAllocTexture | dxgk::kAllocShared;
    pd.format = dxgk::Format::A8R8G8B8;
    pd.width = t->width;
    pd.height = t->height;
    t->picture_desc = pd;
    t->picture = create_allocation(pd);
    if (!t->picture) return false;
    t->picture_width = t->width;
    t->picture_height = t->height;
  }
  if (!t->picture_fence && kernel_.create_sync(t->pid, t->device, dxgk::SyncType::Fence, 0, 0, &t->picture_fence) != dxgk::status::kSuccess) {
    t->picture_fence = 0;
    return false;
  }
  if (!ensure_stream_room(2, 64)) return false;
  const uint32_t dst = stream_allocs_.add(t->picture), src = stream_allocs_.add(t->front);
  if (dst == 0xFFFFFFFFu || src == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  stream_.copy_region(dst, 0, 0, src, 0, 0, t->width, t->height);
  if (!stream_.ok()) return failed("out of memory for the command stream");
  if (!flush_stream()) return false;
  const uint64_t value = ++t->picture_value;
  if (kernel_.signal_sync_gpu(t->pid, active_.context, t->picture_fence, value) != dxgk::status::kSuccess) return false;
  if (out_pid) *out_pid = t->pid;
  if (out_source) *out_source = t->picture;
  if (out_fence) *out_fence = t->picture_fence;
  return true;
}

bool DxgAccelerator::present_surface(uint32_t handle, uint64_t window) {
  dxgk::ProcessId pid = 0;
  dxgk::Handle source = 0, fence = 0;
  {
    kernel::ScopedRecursiveMutex guard(lock_);
    if (!present_surface_locked(handle, window, &pid, &source, &fence)) return false;
  }
  const webgl::WindowPicturePresent present = webgl::window_picture_present();
  return present && present(pid, window, source, fence);
}

bool DxgAccelerator::read_front(uint32_t handle, ByteView rgba) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!t || !t->surface || !t->front || !owned(t->pid, t->device)) return false;
  if (rgba.size() != uint64_t{t->width} * t->height * 4) return false;
  if (!flush_stream()) return false;
  return download_color(t->front, t->width, t->height, rgba);
}

DxgAccelerator::Query* DxgAccelerator::query_at(uint32_t handle) {
  return handle && handle <= queries_.count() ? queries_[handle - 1].get() : nullptr;
}

uint32_t DxgAccelerator::add_query(UniquePointer<Query>&& q) {
  for (uint64_t i = 0; i < queries_.count(); ++i)
    if (!queries_[i]) {
      queries_[i] = static_cast<UniquePointer<Query>&&>(q);
      return static_cast<uint32_t>(i + 1);
    }
  if (!queries_.push_back(static_cast<UniquePointer<Query>&&>(q))) return 0;
  return static_cast<uint32_t>(queries_.count());
}

uint32_t DxgAccelerator::begin_query(bool predicate) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_ || !limits_.occlusion_queries) return 0;
  dxgk::AllocationDesc d;
  d.flags = dxgk::kAllocQueryResult;
  d.size = 8;
  const dxgk::Handle alloc = create_allocation(d);
  if (!alloc) return 0;
  UniquePointer<Query> q = UniquePointer<Query>::make(allocator_);
  if (!q) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  q->alloc = alloc;
  q->pid = active_.pid;
  q->device = active_.device;
  q->context = active_.context;
  q->kind = predicate ? 1u : 0u;
  const uint32_t handle = add_query(static_cast<UniquePointer<Query>&&>(q));
  if (!handle) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  Query* rec = queries_[handle - 1].get();
  const bool room = ensure_stream_room(1, 32);
  const uint32_t slot = room ? stream_allocs_.add(alloc) : 0xFFFFFFFFu;
  if (slot == 0xFFFFFFFFu) {
    destroy_query(handle);
    return 0;
  }
  stream_.begin_query(slot, 0, predicate ? 1u : 0u);
  if (!stream_.ok()) {
    destroy_query(handle);
    return 0;
  }
  rec->stream_slot = slot;
  rec->in_stream = true;
  rec->open = true;
  rec->started = true;
  return handle;
}

uint32_t DxgAccelerator::begin_stream_query(bool written, uint32_t stream) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_ || !limits_.statistics_queries || stream >= graphics::kMaxGeometryStreams) return 0;
  dxgk::AllocationDesc d;
  d.flags = dxgk::kAllocQueryResult;
  d.size = 8;
  const dxgk::Handle alloc = create_allocation(d);
  if (!alloc) return 0;
  UniquePointer<Query> q = UniquePointer<Query>::make(allocator_);
  if (!q) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  q->alloc = alloc;
  q->pid = active_.pid;
  q->device = active_.device;
  q->context = active_.context;
  const uint32_t handle = add_query(static_cast<UniquePointer<Query>&&>(q));
  if (!handle) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  Query* rec = queries_[handle - 1].get();
  const bool room = ensure_stream_room(1, 32);
  const uint32_t slot = room ? stream_allocs_.add(alloc) : 0xFFFFFFFFu;
  if (slot == 0xFFFFFFFFu) {
    destroy_query(handle);
    return 0;
  }
  const uint32_t kind = static_cast<uint32_t>(written ? graphics::QueryKind::SoPrimitivesWritten : graphics::QueryKind::SoPrimitivesNeeded);
  rec->kind = kind;
  rec->stream = stream;
  stream_.begin_query(slot, 0, kind | (stream << 8));
  if (!stream_.ok()) {
    destroy_query(handle);
    return 0;
  }
  rec->stream_slot = slot;
  rec->in_stream = true;
  rec->open = true;
  rec->started = true;
  return handle;
}

uint32_t DxgAccelerator::begin_time_query(bool elapsed) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_ || !limits_.time_queries) return 0;
  dxgk::AllocationDesc d;
  d.flags = dxgk::kAllocQueryResult;
  d.size = 8;
  const dxgk::Handle alloc = create_allocation(d);
  if (!alloc) return 0;
  dxgk::Handle end_alloc = 0;
  if (elapsed && !(end_alloc = create_allocation(d))) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  UniquePointer<Query> q = UniquePointer<Query>::make(allocator_);
  if (!q) {
    kernel_.destroy_allocation(active_.pid, alloc);
    if (end_alloc) kernel_.destroy_allocation(active_.pid, end_alloc);
    return 0;
  }
  q->alloc = alloc;
  q->end_alloc = end_alloc;
  q->pid = active_.pid;
  q->device = active_.device;
  q->context = active_.context;
  q->kind = static_cast<uint32_t>(graphics::QueryKind::Timestamp);
  q->time = true;
  q->elapsed = elapsed;
  const uint32_t handle = add_query(static_cast<UniquePointer<Query>&&>(q));
  if (!handle) {
    kernel_.destroy_allocation(active_.pid, alloc);
    if (end_alloc) kernel_.destroy_allocation(active_.pid, end_alloc);
    return 0;
  }
  Query* rec = queries_[handle - 1].get();
  rec->open = true;
  rec->started = true;
  if (elapsed) {
    // (an elapsed query takes the start time now, in a query of its own that ends at once; the end time is taken when end_query is called)
    if (!ensure_stream_room(1, 32)) {
      destroy_query(handle);
      return 0;
    }
    const uint32_t slot = stream_allocs_.add(alloc);
    if (slot == 0xFFFFFFFFu) {
      destroy_query(handle);
      return 0;
    }
    stream_.begin_query(slot, 0, rec->kind);
    if (stream_.ok()) stream_.end_query(slot, 0);
    if (!stream_.ok()) {
      destroy_query(handle);
      return 0;
    }
  }
  return handle;
}

bool DxgAccelerator::end_query(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Query* q = query_at(handle);
  if (!q || !q->open || q->pid != active_.pid || q->device != active_.device || q->context != active_.context) return false;
  if (q->time) {
    // (the end time of an elapsed query, or the only time of GL_TIMESTAMP)
    if (!ensure_stream_room(1, 32)) return false;
    const uint32_t slot = stream_allocs_.add(q->elapsed ? q->end_alloc : q->alloc);
    if (slot == 0xFFFFFFFFu) return false;
    stream_.begin_query(slot, 0, q->kind);
    if (stream_.ok()) stream_.end_query(slot, 0);
    if (!stream_.ok()) return false;
    q->stream_slot = slot;
    q->open = false;
    return true;
  }
  if (!ensure_stream_room(0, 16) || !q->in_stream) return false;
  stream_.end_query(q->stream_slot, 0);
  if (!stream_.ok()) return false;
  q->in_stream = false;
  q->open = false;
  q->stream_slot = 0xFFFFFFFFu;
  return true;
}

bool DxgAccelerator::query_result(uint32_t handle, uint64_t* value) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Query* q = query_at(handle);
  if (!q || q->open || !q->started || !value || q->pid != active_.pid || q->device != active_.device) return false;
  if (!flush_stream()) return false;
  const auto read = [&](dxgk::Handle alloc, uint64_t* out) {
    dxgk::LockResult lr;
    if (kernel_.lock(q->pid, alloc, dxgk::kLockReadOnly, 0, &lr) != dxgk::status::kSuccess) return false;
    bool ok = lr.data.size() >= 8;
    uint64_t result = 0;
    if (ok) __builtin_memcpy(&result, lr.data.data(), 8);
    if (kernel_.unlock(q->pid, alloc) != dxgk::status::kSuccess) ok = false;
    if (ok) *out = result;
    return ok;
  };
  uint64_t result = 0;
  if (!read(q->alloc, &result)) return false;
  if (q->time && q->elapsed) {
    uint64_t end = 0;
    if (!read(q->end_alloc, &end)) return false;
    result = end >= result ? end - result : 0;
  }
  *value = result;
  return true;
}

void DxgAccelerator::destroy_query(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Query* q = query_at(handle);
  if (!q) return;
  if (q->time) {
    (void)flush_stream();      // (submitted markers may name the result allocations)
    if (q->alloc) kernel_.destroy_allocation(q->pid, q->alloc);
    if (q->end_alloc) kernel_.destroy_allocation(q->pid, q->end_alloc);
    queries_[handle - 1].reset();
    return;
  }
  if (q->open) {
    if (q->pid == active_.pid && q->device == active_.device && q->context == active_.context && ensure_stream_room(0, 16) && q->in_stream) {
      stream_.end_query(q->stream_slot, 0);
      q->in_stream = false;
      q->open = false;
      q->stream_slot = 0xFFFFFFFFu;
      (void)flush_stream();
    } else {
      q->open = false;
    }
  } else {
    // (a predicated stream may still name the result allocation: send it before the allocation goes)
    (void)flush_stream();
  }
  if (q->alloc) kernel_.destroy_allocation(q->pid, q->alloc);
  queries_[handle - 1].reset();
}

void DxgAccelerator::end_conditional_render() {
  kernel::ScopedRecursiveMutex guard(lock_);
  operation_predicate_ = 0;
  operation_predicate_inverted_ = false;
}

uint32_t DxgAccelerator::create_fence() {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_) return 0;
  UniquePointer<Fence> f = UniquePointer<Fence>::make(allocator_);
  if (!f) return 0;
  if (kernel_.create_sync(active_.pid, active_.device, dxgk::SyncType::Fence, 0, 0, &f->sync) != dxgk::status::kSuccess || !f->sync) return 0;
  f->pid = active_.pid;
  f->device = active_.device;
  const dxgk::Handle sync = f->sync;
  const uint32_t handle = add_fence(static_cast<UniquePointer<Fence>&&>(f));
  if (!handle) kernel_.destroy_sync(active_.pid, sync);
  return handle;
}

uint32_t DxgAccelerator::add_fence(UniquePointer<Fence>&& f) {
  for (uint64_t i = 0; i < fences_.count(); ++i)
    if (!fences_[i]) {
      fences_[i] = static_cast<UniquePointer<Fence>&&>(f);
      return static_cast<uint32_t>(i + 1);
    }
  if (!fences_.push_back(static_cast<UniquePointer<Fence>&&>(f))) return 0;
  return static_cast<uint32_t>(fences_.count());
}

void DxgAccelerator::destroy_fence(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Fence* f = fence_at(handle);
  if (!f) return;
  // (a queued GPU signal holds its own reference through dxgk, so releasing the handle here lets the work finish)
  if (f->sync) kernel_.destroy_sync(f->pid, f->sync);
  fences_[handle - 1].reset();
}

bool DxgAccelerator::signal_fence(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Fence* f = fence_at(handle);
  if (!f || !owned(f->pid, f->device)) return false;
  if (!flush_stream()) return false;
  return kernel_.signal_sync_gpu(f->pid, active_.context, f->sync, 1) == dxgk::status::kSuccess;
}

bool DxgAccelerator::query_fence(uint32_t handle, uint64_t* value) const {
  DxgAccelerator& self = const_cast<DxgAccelerator&>(*this);
  kernel::ScopedRecursiveMutex guard(self.lock_);
  Fence* f = self.fence_at(handle);
  if (!f || !value || !owned(f->pid, f->device)) return false;
  return kernel_.query_sync(f->pid, f->sync, value) == dxgk::status::kSuccess;
}

bool DxgAccelerator::wait_fence(uint32_t handle, uint64_t timeout_ns) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Fence* f = fence_at(handle);
  if (!f) return false;
  const dxgk::Handle sync = f->sync;
  const uint64_t value = 1;
  const dxgk::NtStatus st = kernel_.wait_sync_cpu(f->pid, ArrayView<const dxgk::Handle>(&sync, 1), ArrayView<const uint64_t>(&value, 1), true, timeout_ns);
  return st == dxgk::status::kSuccess;
}

bool DxgAccelerator::wait_fence_gpu(uint32_t handle) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Fence* f = fence_at(handle);
  if (!f || !owned(f->pid, f->device)) return false;
  return kernel_.wait_sync_gpu(f->pid, active_.context, f->sync, 1) == dxgk::status::kSuccess;
}

dxgk::Handle DxgAccelerator::blank_for(uint32_t w, uint32_t h, uint32_t samples) {
  for (const Blank& b : blanks_)
    if (b.width == w && b.height == h && b.samples == samples && owned(b.pid, b.device)) return b.alloc;
  dxgk::AllocationDesc desc;
  desc.flags = dxgk::kAllocRenderTarget;
  desc.format = dxgk::Format::A8R8G8B8;
  desc.width = w;
  desc.height = h;
  desc.samples = samples;
  const dxgk::Handle alloc = create_allocation(desc);
  if (!alloc) return 0;
  if (blanks_.count() >= 8) {
    kernel_.destroy_allocation(blanks_[0].pid, blanks_[0].alloc);
    blanks_.remove_at(0);
  }
  if (!blanks_.push_back(Blank{alloc, active_.pid, active_.device, w, h, samples})) {
    kernel_.destroy_allocation(active_.pid, alloc);
    return 0;
  }
  return alloc;
}

// --- Textures -----------------------------------------------------------------------------------------------------------------------------------------------

bool DxgAccelerator::upload_level(Texture& t, uint32_t level, uint32_t layer, ConstByteView data, bool discard) {
  if (is_depth_format(t.format)) return false;
  if (level >= t.levels) return false;
  const uint32_t w = mip_extent(t.width, level), h = mip_extent(t.height, level);
  if (layer >= level_layer_count(t.kind, t.layers, level)) return false;
  const uint64_t texels = uint64_t{w} * h;
  const bool narrow8 = t.format == webgl::AccelFormat::Rgba8 || t.format == webgl::AccelFormat::Rgba8Srgb;
  const uint64_t in_texel = narrow8 ? 4 : 16;
  if (data.size() != texels * in_texel) return false;
  const dxgk::Format dxf = dxg_format(t.format);
  if (dxf == dxgk::Format::Unknown) return false;
  dxgk::LockResult lr;
  if (!owned(t.pid, t.device) || kernel_.lock(t.pid, t.alloc, discard ? dxgk::kLockDiscard : 0, level, &lr) != dxgk::status::kSuccess) return false;
  const uint32_t out_texel = dxgk::pixel_bytes(dxf);
  const uint64_t row_bytes = uint64_t{w} * out_texel;
  const uint64_t pitch = lr.pitch ? lr.pitch : row_bytes;
  const uint64_t offset = uint64_t{layer} * pitch * h;
  bool ok = pitch >= row_bytes && lr.data.size() >= offset + pitch * h;
  if (ok) {
    uint8_t* const base = lr.data.data() + offset;
    const uint8_t* const src = data.data();
    const graphics::Format gf = store_format(t.format);
    for (uint32_t y = 0; y < h && ok; ++y) {
      uint8_t* const dst_row = base + uint64_t{y} * pitch;
      const uint8_t* const src_row = src + uint64_t{y} * w * in_texel;
      if (narrow8) {
        copy_rgba_to_bgra(dst_row, src_row, w);
      } else {
        for (uint32_t x = 0; x < w; ++x) {
          const uint8_t* const lane = src_row + uint64_t{x} * 16;
          const graphics::Vec4 c{__builtin_bit_cast(float, read_le32(lane)), __builtin_bit_cast(float, read_le32(lane + 4)),
                                 __builtin_bit_cast(float, read_le32(lane + 8)), __builtin_bit_cast(float, read_le32(lane + 12))};
          ByteWriter writer{ByteView(dst_row + uint64_t{x} * out_texel, out_texel)};
          graphics::encode_wide_pixel(gf, c, writer);
        }
      }
    }
  }
  const bool unlocked = kernel_.unlock(t.pid, t.alloc) == dxgk::status::kSuccess;
  return ok && unlocked;
}

bool DxgAccelerator::download_level(Texture& t, uint32_t level, uint32_t layer, ByteView out) {
  if (is_depth_format(t.format)) return false;
  if (level >= t.levels) return false;
  const uint32_t w = mip_extent(t.width, level), h = mip_extent(t.height, level);
  if (layer >= level_layer_count(t.kind, t.layers, level)) return false;
  const uint64_t texels = uint64_t{w} * h;
  const bool narrow8 = t.format == webgl::AccelFormat::Rgba8 || t.format == webgl::AccelFormat::Rgba8Srgb;
  const uint64_t out_texel = narrow8 ? 4 : 16;
  if (out.size() != texels * out_texel) return false;
  const dxgk::Format dxf = dxg_format(t.format);
  if (dxf == dxgk::Format::Unknown) return false;
  dxgk::LockResult lr;
  if (!owned(t.pid, t.device) || kernel_.lock(t.pid, t.alloc, dxgk::kLockReadOnly, level, &lr) != dxgk::status::kSuccess) return false;
  const uint32_t in_texel = dxgk::pixel_bytes(dxf);
  const uint64_t row_bytes = uint64_t{w} * in_texel;
  const uint64_t pitch = lr.pitch ? lr.pitch : row_bytes;
  const uint64_t offset = uint64_t{layer} * pitch * h;
  bool ok = pitch >= row_bytes && lr.data.size() >= offset + pitch * h;
  if (ok) {
    const uint8_t* const base = lr.data.data() + offset;
    uint8_t* const dst = out.data();
    const graphics::Format gf = store_format(t.format);
    for (uint32_t y = 0; y < h && ok; ++y) {
      const uint8_t* const src_row = base + uint64_t{y} * pitch;
      uint8_t* const dst_row = dst + uint64_t{y} * w * out_texel;
      if (narrow8) {
        copy_bgra_to_rgba(dst_row, src_row, w);
      } else {
        for (uint32_t x = 0; x < w; ++x) {
          ByteReader reader{ConstByteView(src_row + uint64_t{x} * in_texel, in_texel)};
          const graphics::Vec4 c = graphics::decode_wide_pixel(gf, reader);
          uint8_t* const lane = dst_row + uint64_t{x} * 16;
          write_le32(lane, __builtin_bit_cast(uint32_t, c.x));
          write_le32(lane + 4, __builtin_bit_cast(uint32_t, c.y));
          write_le32(lane + 8, __builtin_bit_cast(uint32_t, c.z));
          write_le32(lane + 12, __builtin_bit_cast(uint32_t, c.w));
        }
      }
    }
  }
  const bool unlocked = kernel_.unlock(t.pid, t.alloc) == dxgk::status::kSuccess;
  return ok && unlocked;
}

bool DxgAccelerator::write_texture(uint32_t handle, ConstByteView rgba) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || (t->format != webgl::AccelFormat::Rgba8 && t->format != webgl::AccelFormat::Rgba8Srgb) || t->layers != 1 || t->levels != 1) return false;
  if (rgba.size() != uint64_t{t->width} * t->height * 4) return false;
  return upload_level(*t, 0, 0, rgba, true);
}

bool DxgAccelerator::write_texture_float(uint32_t handle, ConstByteView rgba32f) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || !is_float_format(t->format) || t->layers != 1 || t->levels != 1) return false;
  if (rgba32f.size() != uint64_t{t->width} * t->height * 16) return false;
  return upload_level(*t, 0, 0, rgba32f, true);
}

bool DxgAccelerator::write_image(uint32_t handle, uint32_t level, ConstByteView pixels) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || t->samples != 1 || t->layers != 1 || t->kind != graphics::TextureKind::Texture2D) return false;
  if (level >= t->levels) return false;
  if (is_depth_format(t->format)) {
    if (!limits_.depth_transfer || level != 0 || t->levels != 1) return false;
    const uint64_t texels = uint64_t{t->width} * t->height;
    if (t->format == webgl::AccelFormat::Depth) {
      if (pixels.size() != texels * 4) return false;
      return copy_depth_plane(t->alloc, 0, 0, t->width, t->height, true, 4, 0, pixels, {}, dxgk::NarrowLayout::DepthFloat32);
    }
    if (t->format == webgl::AccelFormat::DepthStencil) {
      if (!limits_.stencil || pixels.size() != texels * 8) return false;
      if (!copy_depth_plane(t->alloc, 0, 0, t->width, t->height, true, 8, 0, pixels, {}, dxgk::NarrowLayout::DepthFloat32)) return false;
      return copy_depth_plane(t->alloc, 0, 0, t->width, t->height, true, 8, 4, pixels, {}, dxgk::NarrowLayout::Stencil8);
    }
    return false;
  }
  return upload_level(*t, level, 0, pixels, true);
}

bool DxgAccelerator::read_image(uint32_t handle, ByteView pixels) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || t->samples != 1 || t->layers != 1 || t->kind != graphics::TextureKind::Texture2D) return false;
  if (is_depth_format(t->format)) {
    if (!limits_.depth_transfer || t->levels != 1) return false;
    const uint64_t texels = uint64_t{t->width} * t->height;
    if (t->format == webgl::AccelFormat::Depth) {
      if (pixels.size() != texels * 4) return false;
      return copy_depth_plane(t->alloc, 0, 0, t->width, t->height, false, 4, 0, {}, pixels, dxgk::NarrowLayout::DepthFloat32);
    }
    if (t->format == webgl::AccelFormat::DepthStencil) {
      if (!limits_.stencil || pixels.size() != texels * 8) return false;
      if (!copy_depth_plane(t->alloc, 0, 0, t->width, t->height, false, 8, 0, {}, pixels, dxgk::NarrowLayout::DepthFloat32)) return false;
      if (!copy_depth_plane(t->alloc, 0, 0, t->width, t->height, false, 8, 4, {}, pixels, dxgk::NarrowLayout::Stencil8)) return false;
      uint8_t* const dst = pixels.data();
      for (uint64_t i = 0; i < texels; ++i) dst[i * 8 + 5] = dst[i * 8 + 6] = dst[i * 8 + 7] = 0;
      return true;
    }
    return false;
  }
  return download_level(*t, 0, 0, pixels);
}

bool DxgAccelerator::write_image_layer(uint32_t handle, uint32_t layer, ConstByteView pixels) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || t->samples != 1 || t->levels != 1 || !t->renderable || t->layers == 0 || layer >= t->layers) return false;
  if (t->format == webgl::AccelFormat::Depth) {
    if (pixels.size() != uint64_t{t->width} * t->height * 4) return false;
    return copy_depth_plane(t->alloc, 0, layer, t->width, t->height, true, 4, 0, pixels, {}, dxgk::NarrowLayout::DepthFloat32);
  }
  if (is_depth_format(t->format)) return false;
  return upload_level(*t, 0, layer, pixels, true);
}

bool DxgAccelerator::read_image_layer(uint32_t handle, uint32_t layer, ByteView pixels) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || t->samples != 1 || t->levels != 1 || !t->renderable || t->layers == 0 || layer >= t->layers) return false;
  if (t->format == webgl::AccelFormat::Depth) {
    if (pixels.size() != uint64_t{t->width} * t->height * 4) return false;
    return copy_depth_plane(t->alloc, 0, layer, t->width, t->height, false, 4, 0, {}, pixels, dxgk::NarrowLayout::DepthFloat32);
  }
  if (is_depth_format(t->format)) return false;
  return download_level(*t, 0, layer, pixels);
}

bool DxgAccelerator::write_layer(uint32_t handle, uint32_t layer, ConstByteView rgba) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t || t->format != webgl::AccelFormat::Rgba8 || t->levels != 1) return false;
  if (rgba.size() != uint64_t{t->width} * t->height * 4) return false;
  return upload_level(*t, 0, layer, rgba, false);
}

bool DxgAccelerator::write_level(uint32_t handle, uint32_t level, uint32_t layer, ConstByteView data) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Texture* t = texture_at(handle);
  if (!t) return false;
  return upload_level(*t, level, layer, data, false);
}

bool DxgAccelerator::write_depth(uint32_t handle, ConstByteView depth) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device) || !t->depth || !limits_.depth_transfer) return false;
  if (depth.size() != uint64_t{t->width} * t->height * 4) return false;
  return copy_depth_plane(t->depth, 0, 0, t->width, t->height, true, 4, 0, depth, {}, dxgk::NarrowLayout::DepthFloat32);
}

bool DxgAccelerator::read_depth(uint32_t handle, ByteView depth) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device) || !t->depth || !limits_.depth_transfer) return false;
  if (depth.size() != uint64_t{t->width} * t->height * 4) return false;
  return copy_depth_plane(t->depth, 0, 0, t->width, t->height, false, 4, 0, {}, depth, dxgk::NarrowLayout::DepthFloat32);
}

// One plane of a depth buffer through a tightly packed staging buffer: the depth as floats or a D24S8 buffer's stencil as bytes. The pixels of `in` / `out` are
// `pixel_stride` bytes each, the plane's texel at `plane_offset` (a packed plane has stride == texel size and offset 0; a DepthStencil image interleaves the
// float depth and the stencil word). False: the device would not do the copy, or the staging buffer would not lock.
bool DxgAccelerator::copy_depth_plane(dxgk::Handle image, uint32_t level, uint32_t layer, uint32_t w, uint32_t h, bool to_image, uint32_t pixel_stride, uint32_t plane_offset,
                                      ConstByteView in, ByteView out, dxgk::NarrowLayout layout) {
  if (!w || !h || !limits_.depth_transfer || !(caps_.features2 & graphics::kFeature2DepthCopies)) return false;
  const uint32_t texel = dxgk::narrow_pixel_bytes(layout);
  if (!texel || plane_offset > pixel_stride || texel > pixel_stride - plane_offset) return false;
  const uint64_t bytes = uint64_t{w} * h * texel;
  const uint64_t pixels_bytes = uint64_t{w} * h * pixel_stride;
  if (!bytes || bytes > dxgk::kMaxBufferBytes) return false;
  if ((to_image && in.size() != pixels_bytes) || (!to_image && out.size() != pixels_bytes)) return false;
  if (!flush_stream()) return false;
  dxgk::AllocationDesc bd;
  bd.flags = dxgk::kAllocVertexBuffer;
  bd.size = bytes;
  const dxgk::Handle buf = create_allocation(bd);
  if (!buf) return failed("no staging buffer for the depth");
  const uint32_t row_bytes = w * texel;
  if (to_image) {
    dxgk::LockResult lr;
    bool ok = false;
    if (kernel_.lock(active_.pid, buf, dxgk::kLockDiscard, 0, &lr) == dxgk::status::kSuccess) {
      if (lr.data.size() >= bytes) {
        uint8_t* const base = lr.data.data();
        const uint8_t* const src = in.data();
        for (uint32_t y = 0; y < h; ++y) {
          uint8_t* const dst_row = base + uint64_t{y} * row_bytes;
          const uint8_t* const src_row = src + uint64_t{y} * w * pixel_stride + plane_offset;
          if (pixel_stride == texel) {
            memcpy(dst_row, src_row, row_bytes);
          } else {
            for (uint32_t x = 0; x < w; ++x) memcpy(dst_row + uint64_t{x} * texel, src_row + uint64_t{x} * pixel_stride, texel);
          }
        }
        ok = true;
      }
      ok = kernel_.unlock(active_.pid, buf) == dxgk::status::kSuccess && ok;
    }
    if (!ok) {
      kernel_.destroy_allocation(active_.pid, buf);
      return false;
    }
  }
  bool copied = false;
  if (ensure_stream_room(2, 64)) {
    const uint32_t ii = stream_allocs_.add(image), bi = stream_allocs_.add(buf);
    if (ii != 0xFFFFFFFFu && bi != 0xFFFFFFFFu) {
      stream_.copy_buffer_image_narrow(to_image ? 0u : 1u, ii, level, layer, 0, 0, w, h, bi, 0, row_bytes, layout);
      copied = stream_.ok() && flush_stream();
      if (!stream_.ok()) flush_stream();
    }
  }
  if (copied && !to_image) {
    dxgk::LockResult lr;
    if (kernel_.lock(active_.pid, buf, dxgk::kLockReadOnly, 0, &lr) == dxgk::status::kSuccess) {
      if (lr.data.size() >= bytes) {
        const uint8_t* const base = lr.data.data();
        uint8_t* const dst = out.data();
        for (uint32_t y = 0; y < h; ++y) {
          const uint8_t* const src_row = base + uint64_t{y} * row_bytes;
          uint8_t* const dst_row = dst + uint64_t{y} * w * pixel_stride + plane_offset;
          if (pixel_stride == texel) {
            memcpy(dst_row, src_row, row_bytes);
          } else {
            for (uint32_t x = 0; x < w; ++x) memcpy(dst_row + uint64_t{x} * pixel_stride, src_row + uint64_t{x} * texel, texel);
          }
        }
        copied = true;
      } else {
        copied = false;
      }
      copied = kernel_.unlock(active_.pid, buf) == dxgk::status::kSuccess && copied;
    }
  }
  kernel_.destroy_allocation(active_.pid, buf);
  return copied;
}

bool DxgAccelerator::clear_stencil(uint32_t handle, int32_t value, uint8_t write_mask) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device)) return failed("no such target");
  if (write_mask != 255) return failed("a partial stencil clear");
  if (!t->depth || !limits_.stencil || t->depth_desc.format != dxgk::Format::D24S8) return false;
  if (!ensure_stream_room(2, 64)) return false;
  if (!apply_predicate()) return false;
  const uint32_t ci = stream_allocs_.add(t->color);
  const uint32_t di = stream_allocs_.add(t->depth);
  if (ci == 0xFFFFFFFFu || di == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  stream_.begin_pass(ci, di, dxgk::kPassClearStencil, graphics::Vec4{0, 0, 0, 0}, 0.0f, static_cast<uint8_t>(value & 255));
  stream_.end_pass();
  if (!stream_.ok()) return failed("out of memory for the command stream");
  return true;
}

bool DxgAccelerator::write_stencil(uint32_t handle, ConstByteView stencil) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device) || !t->depth || !limits_.stencil || t->depth_desc.format != dxgk::Format::D24S8) return false;
  if (stencil.size() != uint64_t{t->width} * t->height) return false;
  return copy_depth_plane(t->depth, 0, 0, t->width, t->height, true, 1, 0, stencil, {}, dxgk::NarrowLayout::Stencil8);
}

bool DxgAccelerator::read_stencil(uint32_t handle, ByteView stencil) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device) || !t->depth || !limits_.stencil || t->depth_desc.format != dxgk::Format::D24S8) return false;
  if (stencil.size() != uint64_t{t->width} * t->height) return false;
  return copy_depth_plane(t->depth, 0, 0, t->width, t->height, false, 1, 0, {}, stencil, dxgk::NarrowLayout::Stencil8);
}

bool DxgAccelerator::upload_color(dxgk::Handle alloc, uint32_t w, uint32_t h, ConstByteView rgba, bool discard) {
  dxgk::LockResult lr;
  if (kernel_.lock(active_.pid, alloc, discard ? dxgk::kLockDiscard : 0, 0, &lr) != dxgk::status::kSuccess) return false;
  const uint64_t row_bytes = uint64_t{w} * 4;
  const uint64_t pitch = lr.pitch ? lr.pitch : row_bytes;
  bool ok = pitch >= row_bytes && lr.data.size() >= pitch * h;
  if (ok) {
    const uint8_t* const src = rgba.data();
    uint8_t* const base = lr.data.data();
    for (uint32_t y = 0; y < h; ++y) copy_rgba_to_bgra(base + uint64_t{y} * pitch, src + uint64_t{y} * row_bytes, w);
  }
  const bool unlocked = kernel_.unlock(active_.pid, alloc) == dxgk::status::kSuccess;
  return ok && unlocked;
}

bool DxgAccelerator::download_color(dxgk::Handle alloc, uint32_t w, uint32_t h, ByteView rgba) {
  dxgk::LockResult lr;
  if (kernel_.lock(active_.pid, alloc, dxgk::kLockReadOnly, 0, &lr) != dxgk::status::kSuccess) return false;
  const uint64_t row_bytes = uint64_t{w} * 4;
  const uint64_t pitch = lr.pitch ? lr.pitch : row_bytes;
  bool ok = pitch >= row_bytes && lr.data.size() >= pitch * h;
  if (ok) {
    const uint8_t* const base = lr.data.data();
    uint8_t* const dst = rgba.data();
    for (uint32_t y = 0; y < h; ++y) copy_bgra_to_rgba(dst + uint64_t{y} * row_bytes, base + uint64_t{y} * pitch, w);
  }
  const bool unlocked = kernel_.unlock(active_.pid, alloc) == dxgk::status::kSuccess;
  return ok && unlocked;
}

bool DxgAccelerator::write_color(uint32_t handle, ConstByteView rgba) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device) || rgba.size() != uint64_t{t->width} * t->height * 4) return failed("no such target, or colour data of the wrong size");
  if (!upload_color(t->color, t->width, t->height, rgba, true)) return failed("the target's colour image would not take the pixels");
  return true;
}

bool DxgAccelerator::read_color(uint32_t handle, ByteView rgba) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!flush_stream()) return false;
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device) || rgba.size() != uint64_t{t->width} * t->height * 4) return false;
  return download_color(t->color, t->width, t->height, rgba);
}

// --- Pipelines and passes -----------------------------------------------------------------------------------------------------------------------------------

namespace {
bool blend_of(const webgl::AccelState::TargetBlend& t, const float constant[4], graphics::BlendState* b) {
  if (t.src_rgb > 14 || t.dst_rgb > 14 || t.src_alpha > 14 || t.dst_alpha > 14 || t.op_rgb > 4 || t.op_alpha > 4) return false;
  b->custom = true;
  b->enable = t.blend;
  b->src_color = static_cast<graphics::BlendFactor>(t.src_rgb);
  b->dst_color = static_cast<graphics::BlendFactor>(t.dst_rgb);
  b->src_alpha = static_cast<graphics::BlendFactor>(t.src_alpha);
  b->dst_alpha = static_cast<graphics::BlendFactor>(t.dst_alpha);
  b->color_op = static_cast<graphics::BlendOp>(t.op_rgb);
  b->alpha_op = static_cast<graphics::BlendOp>(t.op_alpha);
  b->write_mask = t.color_mask & 15;
  for (int i = 0; i < 4; ++i) b->constant[i] = constant[i];
  return true;
}
}  // namespace

dxgk::Handle DxgAccelerator::pipeline_for(Program& p, const webgl::AccelState& s, uint32_t color_count) {
  const uint32_t cull = s.cull > 2 ? 0 : s.cull;
  if (color_count == 0 || color_count > graphics::kMaxColorTargets || color_count > limits_.image_colors) return 0;
  uint64_t key = cull | (s.front_ccw ? 4u : 0u) | (s.depth_test ? 8u : 0u) | (s.depth_write ? 16u : 0u) | (s.blend ? 32u : 0u) | uint64_t{s.clip_mask} << 40;
  key |= uint64_t{color_count - 1} << 48;
  const uint64_t stencil_key = !s.stencil_test ? 0
                               : 1ull | uint64_t{s.stencil_compare & 7} << 1 | uint64_t{s.stencil_fail & 7} << 4 | uint64_t{s.stencil_depth_fail & 7} << 7 |
                                     uint64_t{s.stencil_pass & 7} << 10 | uint64_t{s.stencil_reference} << 13 | uint64_t{s.stencil_read_mask} << 21 | uint64_t{s.stencil_write_mask} << 29;
  if (s.custom_blend) {
    key |= uint64_t{1} << 6;
    key |= uint64_t{s.src_rgb & 15} << 8 | uint64_t{s.dst_rgb & 15} << 12 | uint64_t{s.src_alpha & 15} << 16 | uint64_t{s.dst_alpha & 15} << 20;
    key |= uint64_t{s.op_rgb & 7} << 24 | uint64_t{s.op_alpha & 7} << 27 | uint64_t{s.color_mask & 15} << 30 | uint64_t{s.depth_compare & 7} << 34;
  }
  const uint64_t key2 = uint64_t{s.instanced & 0xFFFF} | uint64_t{s.depth_bias_modes & 7u} << 16 | (s.per_target ? 1ull << 19 : 0) | stencil_key << 20 |
                         (s.stream_output ? 1ull << 60 : 0) | (s.rasterizer_discard ? 1ull << 61 : 0);
  if (s.multisample && !limits_.multisample) return 0;
  uint64_t key3 = (s.logic_op_enable ? 1ull : 0ull) | (uint64_t{s.logic_op & 15} << 1) | (uint64_t{s.line_mode & 3} << 5) | (s.provoking_last ? 1ull << 7 : 0) |
                  (s.points ? 1ull << 8 : 0) | (s.point_lower_left ? 1ull << 9 : 0) | (s.depth_clamp ? 1ull << 62 : 0) | (s.multisample ? 1ull << 63 : 0);
  key3 = (key3 ^ (uint64_t{__builtin_bit_cast(uint32_t, s.point_size)} << 10)) * 0x9E3779B97F4A7C15ull;
  key3 = (key3 ^ (uint64_t{__builtin_bit_cast(uint32_t, s.point_min)} << 20)) * 0xBF58476D1CE4E5B9ull;
  key3 = (key3 ^ (uint64_t{__builtin_bit_cast(uint32_t, s.point_max)} << 30)) * 0x94D049BB133111EBull;
  key3 = (key3 ^ uint64_t{(s.fill_mode & 3) | ((s.back_fill_mode & 3) << 2) | (s.separate_fill ? 1u : 0u) << 4}) * 0x9E3779B97F4A7C15ull;
  for (int k = 0; k < 4; ++k) key3 = (key3 ^ uint64_t{__builtin_bit_cast(uint32_t, s.blend_constant[k])}) * 0xBF58476D1CE4E5B9ull;
  key3 ^= key3 >> 31;
  const float bias_slope = s.depth_bias_modes ? s.depth_bias_factor : 0.0f, bias_units = s.depth_bias_modes ? s.depth_bias_units : 0.0f;
  uint64_t layout = 0;
  if (s.use_streams) {
    if (s.streams.attr_count != p.attributes || p.attributes > graphics::kMaxVertexBuffers || s.streams.buffer_count != p.attributes) return 0;
    layout = 0x9E3779B97F4A7C15ull;
    for (uint32_t i = 0; i < p.attributes; ++i) {
      const webgl::AccelStreamFormat& a = s.streams.attrs[i];
      layout = (layout ^ (uint64_t{a.format} | uint64_t{a.offset} << 8 | uint64_t{a.divisor} << 40)) * 0xBF58476D1CE4E5B9ull;
      layout = (layout ^ (uint64_t{s.streams.stride[i]} << 16 | uint64_t{static_cast<uint32_t>(s.instanced >> i) & 1} << 48)) * 0x94D049BB133111EBull;
    }
    layout ^= layout >> 31;
  }
  const auto same_targets = [&](const Variant& v) {
    if (!s.per_target) return true;
    for (uint32_t i = 0; i < color_count && i < webgl::kAccelMaxColors; ++i) {
      const webgl::AccelState::TargetBlend &a = v.targets[i], &b = s.targets[i];
      if (a.blend != b.blend || a.src_rgb != b.src_rgb || a.dst_rgb != b.dst_rgb || a.src_alpha != b.src_alpha || a.dst_alpha != b.dst_alpha || a.op_rgb != b.op_rgb ||
          a.op_alpha != b.op_alpha || a.color_mask != b.color_mask)
        return false;
    }
    return true;
  };
  for (const Variant& v : p.variants)
    if (v.key == key && v.key2 == key2 && v.key3 == key3 && v.layout == layout && v.bias_slope == bias_slope && v.bias_units == bias_units && same_targets(v)) return v.pipeline;
  dxgk::PipelineDesc d;
  d.vertex_shader = p.vs;
  d.fragment_shader = p.fs;
  d.geometry_shader = p.gs;
  d.hull_shader = p.hs;
  d.domain_shader = p.ds;
  uint32_t per_vertex = 0, per_instance = 0;
  d.attribute_count = p.attributes;
  if (s.use_streams) {
    for (uint32_t i = 0; i < p.attributes; ++i) {
      const webgl::AccelStreamFormat& a = s.streams.attrs[i];
      if (a.format >= graphics::kVertexFormatCount) return 0;
      const bool per_inst = (s.instanced & (1u << i)) != 0;
      d.attributes[i] = {i, static_cast<graphics::VertexFormat>(a.format), a.offset, per_inst, static_cast<uint8_t>(i), per_inst ? a.divisor : 1};
      d.slot_strides[i] = s.streams.stride[i];
    }
    d.vertex_stride = s.streams.stride[0];
  } else {
    for (uint32_t i = 0; i < p.attributes; ++i) {
      if (s.instanced & (1u << i)) {
        d.attributes[i] = {i, graphics::VertexFormat::Float4, per_instance * 16, true, 1};
        ++per_instance;
      } else {
        d.attributes[i] = {i, graphics::VertexFormat::Float4, per_vertex * 16};
        ++per_vertex;
      }
    }
    d.vertex_stride = (per_vertex ? per_vertex : 1) * 16;
    d.slot_strides[1] = per_instance * 16;
  }
  d.color_target_count = color_count;
  d.varying_count = p.varyings;
  d.texture_count = p.textures;
  if (s.stream_output) {
    if (!limits_.stream_output || p.stream_output_count == 0) return 0;
    d.stream_output_count = p.stream_output_count;
    for (uint32_t e = 0; e < p.stream_output_count; ++e) {
      const webgl::AccelStreamOutputEntry& en = p.stream_output[e];
      d.stream_output[e] = graphics::StreamOutputEntry{en.stream, en.output, en.start_component, en.component_count, en.buffer};
    }
    for (uint32_t b = 0; b < webgl::kAccelMaxStreamOutputBuffers; ++b) d.stream_output_stride[b] = p.stream_output_stride[b];
    d.rasterized_stream = s.rasterizer_discard ? -1 : 0;
  } else {
    d.stream_output_count = 0;
    d.rasterized_stream = 0;
  }
  d.cull_mode = cull == 0 ? graphics::CullMode::None : (cull == 1 ? graphics::CullMode::Front : graphics::CullMode::Back);
  d.provoking_last = s.provoking_last;
  if (d.provoking_last && !limits_.provoking_last) return 0;
  d.logic_op_enable = s.logic_op_enable;
  if (d.logic_op_enable) {
    if (!limits_.logic_ops || s.logic_op >= 16) return 0;
    d.logic_op = static_cast<graphics::LogicOp>(s.logic_op);
  }
  if (s.line_mode > 3 || (s.line_mode != 0 && !limits_.line_modes)) return 0;
  d.line_mode = static_cast<graphics::LineMode>(s.line_mode);
  if (s.points) {
    if (!limits_.point_size) return 0;
    d.points.enable = true;
    d.points.size = s.point_size;
    d.points.min_size = s.point_min;
    d.points.max_size = s.point_max > 0 ? s.point_max : 64.0f;
    d.points.lower_left = s.point_lower_left;
  }
  d.front_face = s.front_ccw ? graphics::FrontFace::Clockwise : graphics::FrontFace::CounterClockwise;
  d.multisample = s.multisample;
  d.depth_test = s.depth_test;
  d.depth_write = s.depth_write;
  if (s.depth_clamp && !limits_.depth_clamp) return 0;
  d.depth_clip = !s.depth_clamp;
  if (s.custom_blend) {
    if (s.src_rgb > 14 || s.dst_rgb > 14 || s.src_alpha > 14 || s.dst_alpha > 14 || s.op_rgb > 4 || s.op_alpha > 4 || s.depth_compare > 7) return 0;
    const bool constant = (s.src_rgb >= 11 || s.dst_rgb >= 11 || s.src_alpha >= 11 || s.dst_alpha >= 11);
    if (constant && !limits_.blend_constant) return 0;
    d.blend.custom = true;
    d.blend.enable = s.blend;
    d.blend.src_color = static_cast<graphics::BlendFactor>(s.src_rgb);
    d.blend.dst_color = static_cast<graphics::BlendFactor>(s.dst_rgb);
    d.blend.src_alpha = static_cast<graphics::BlendFactor>(s.src_alpha);
    d.blend.dst_alpha = static_cast<graphics::BlendFactor>(s.dst_alpha);
    d.blend.color_op = static_cast<graphics::BlendOp>(s.op_rgb);
    d.blend.alpha_op = static_cast<graphics::BlendOp>(s.op_alpha);
    d.blend.write_mask = s.color_mask & 15;
    d.depth_compare = static_cast<graphics::CompareOp>(s.depth_compare);
  } else {
    d.alpha_blend = s.blend;
  }
  if (s.per_target) {
    if (!s.custom_blend || !limits_.independent_blend) return 0;
    d.independent_blend = true;
    if (!blend_of(s.targets[0], s.blend_constant, &d.blend)) return 0;
    for (uint32_t i = 1; i < color_count && i < graphics::kMaxColorTargets; ++i)
      if (!blend_of(s.targets[i], s.blend_constant, &d.target_blend[i - 1])) return 0;
  }
  if (s.fill_mode > 2 || s.back_fill_mode > 2) return 0;
  if ((s.fill_mode != 0 || s.back_fill_mode != 0) && !limits_.polygon_modes) return 0;
  if (s.separate_fill && s.fill_mode != s.back_fill_mode && !limits_.separate_fill_modes) return 0;
  if ((s.fill_mode == 2 || (s.separate_fill && s.back_fill_mode == 2)) && !limits_.polygon_point) return 0;
  d.fill_mode = static_cast<graphics::FillMode>(s.fill_mode);
  d.separate_back_fill = s.separate_fill && s.fill_mode != s.back_fill_mode;
  d.back_fill_mode = static_cast<graphics::FillMode>(d.separate_back_fill ? s.back_fill_mode : s.fill_mode);
  d.blend.constant[0] = s.blend_constant[0];
  d.blend.constant[1] = s.blend_constant[1];
  d.blend.constant[2] = s.blend_constant[2];
  d.blend.constant[3] = s.blend_constant[3];
  if (s.stencil_test) {
    if (!limits_.stencil || s.stencil_compare > 7 || s.stencil_fail > 7 || s.stencil_depth_fail > 7 || s.stencil_pass > 7) return 0;
    d.stencil.enable = true;
    d.stencil.compare = static_cast<graphics::CompareOp>(s.stencil_compare);
    d.stencil.fail_op = static_cast<graphics::StencilOp>(s.stencil_fail);
    d.stencil.depth_fail_op = static_cast<graphics::StencilOp>(s.stencil_depth_fail);
    d.stencil.pass_op = static_cast<graphics::StencilOp>(s.stencil_pass);
    d.stencil.reference = s.stencil_reference;
    d.stencil.compare_mask = s.stencil_read_mask;
    d.stencil.write_mask = s.stencil_write_mask;
  }
  if (s.depth_bias_modes) {
    if (!limits_.depth_bias || (s.depth_bias_modes & ~7u) != 0 || !finite_within(bias_slope, 1e6f) || !finite_within(bias_units, 1e6f)) return 0;
    d.depth_bias_modes = s.depth_bias_modes;
    d.depth_bias_units = bias_units;
    d.depth_bias_factor = bias_slope;
  }
  dxgk::Handle made = 0;
  if (kernel_.create_pipeline(p.pid, p.device, d, &made) != dxgk::status::kSuccess || !made) return 0;
  Variant variant;
  variant.key = key;
  variant.key2 = key2;
  variant.key3 = key3;
  variant.layout = layout;
  variant.bias_slope = bias_slope;
  variant.bias_units = bias_units;
  variant.per_target = s.per_target;
  for (uint32_t i = 0; i < webgl::kAccelMaxColors; ++i) variant.targets[i] = s.targets[i];
  variant.pipeline = made;
  if (!p.variants.push_back(variant)) {
    kernel_.destroy_pipeline(p.pid, made);
    return 0;
  }
  return made;
}

bool DxgAccelerator::draw_checks(const Program& p, const webgl::AccelState& s, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) const {
  if (vertex_count == 0 || constants.size() > caps_.max_push_constant_bytes || constants.size() % 16) return false;
  if (p.attributes > 16 || p.attributes > limits_.attributes || (s.instanced >> p.attributes)) return false;
  const uint32_t instanced = static_cast<uint32_t>(__builtin_popcount(s.instanced));
  if ((s.instanced || s.instances != 1) && (!limits_.instancing || s.instances == 0)) return false;
  if (instanced && instanced == p.attributes) return false;
  if (s.use_streams) {
    if (s.streams.attr_count != p.attributes || s.streams.buffer_count != s.streams.attr_count || s.streams.attr_count == 0 ||
        s.streams.attr_count > limits_.vertex_buffers || !vertices.empty())
      return false;
  } else {
    const uint64_t expected = uint64_t{vertex_count} * (p.attributes - instanced) * 16 + uint64_t{s.instances} * instanced * 16;
    if (vertices.size() != expected) return false;
  }
  if (s.topology > 5) return false;
  if ((s.topology == 1 || s.topology == 2) && !limits_.lines) return false;
  if (s.topology == 3 && (!limits_.tessellation || !p.hs || !p.ds || s.patch_vertices != p.patch_vertices || !p.patch_vertices || vertex_count % p.patch_vertices)) return false;
  if ((s.topology == 4 || s.topology == 5) && (!limits_.geometry || !p.gs)) return false;
  if (p.hs || p.ds) {
    if (s.topology != 3) return false;
  } else if (s.topology == 3) return false;
  if (p.gs && s.topology != 3) {
    // (a geometry shader takes one primitive shape; the device checks the exact vertices per primitive)
  }
  if (s.topology == 4 && p.gs && p.gs_input != 3) return false;      // (GeometryPrimitive::LineAdjacency)
  if (s.topology == 5 && p.gs && p.gs_input != 4) return false;      // (GeometryPrimitive::TriangleAdjacency)
  if (s.custom_blend && !limits_.blend_state) return false;
  if (s.per_target && !limits_.independent_blend) return false;
  if (s.clip_mask && !limits_.clip_distances) return false;
  if (s.depth_bias_modes && (!limits_.depth_bias || (s.depth_bias_modes & ~7u) != 0)) return false;
  if (s.stencil_test && !limits_.stencil) return false;
  if (s.logic_op_enable && (!limits_.logic_ops || s.logic_op >= 16)) return false;
  if (s.line_mode > 3 || (s.line_mode != 0 && !limits_.line_modes)) return false;
  if (s.points && !limits_.point_size) return false;
  if (s.provoking_last && !limits_.provoking_last) return false;
  if (s.fill_mode > 2 || s.back_fill_mode > 2) return false;
  if ((s.fill_mode != 0 || s.back_fill_mode != 0) && !limits_.polygon_modes) return false;
  if (s.depth_clamp && !limits_.depth_clamp) return false;
  if (s.separate_fill && s.fill_mode != s.back_fill_mode && !limits_.separate_fill_modes) return false;
  if ((s.fill_mode == 2 || (s.separate_fill && s.back_fill_mode == 2)) && !limits_.polygon_point) return false;
  if (s.stream_output && (!limits_.stream_output || p.stream_output_count == 0 || s.stream_output_count > webgl::kAccelMaxStreamOutputBuffers)) return false;
  if (s.rasterizer_discard && (!s.stream_output || p.stream_output_count == 0)) return false;
  return true;
}

bool DxgAccelerator::clear(uint32_t handle, bool color, const float rgba[4], bool depth, float depth_value) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device)) return failed("no such target");
  if (!color && !depth) return true;
  if (color && (!finite_within(rgba[0], 1e6f) || !finite_within(rgba[1], 1e6f) || !finite_within(rgba[2], 1e6f) || !finite_within(rgba[3], 1e6f)))
    return failed("a clear colour the device takes not");
  float cd = depth_value;
  if (!(cd >= 0.0f)) cd = 0.0f;
  if (cd > 1.0f) cd = 1.0f;
  if (!ensure_stream_room(2, 64)) return false;
  if (!apply_predicate()) return false;
  const uint32_t ci = stream_allocs_.add(t->color);
  const uint32_t di = t->depth ? stream_allocs_.add(t->depth) : dxgk::kNoAllocation;
  if (ci == 0xFFFFFFFFu || (t->depth && di == 0xFFFFFFFFu)) return failed("out of memory for the allocation list");
  const uint32_t flags = (color ? dxgk::kPassClearColor : 0) | (depth ? dxgk::kPassClearDepth : 0);
  stream_.begin_pass(ci, di, flags, graphics::Vec4{color ? rgba[0] : 0.0f, color ? rgba[1] : 0.0f, color ? rgba[2] : 0.0f, color ? rgba[3] : 0.0f}, cd, 0);
  stream_.end_pass();
  if (!stream_.ok()) return failed("out of memory for the command stream");
  return true;
}

bool DxgAccelerator::draw_pass(dxgk::Handle color0, const dxgk::Handle* extra_colors, uint32_t color_count, dxgk::Handle depth, uint32_t width, uint32_t height, uint32_t program_handle,
                               const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants, uint32_t samples, uint32_t depth_layer,
                               uint32_t depth_layer_count, const uint32_t* color_layers, const uint32_t* color_layer_counts) {
  Program* p = program_at(program_handle);
  if (!p || !owned(p->pid, p->device)) return failed("no such program");
  if (samples > 1 && (!limits_.multisample || !state.multisample)) return failed("a multisampled pass without multisampling");
  if (samples == 1 && state.multisample) return failed("multisampling without a multisampled attachment");
  if (!draw_checks(*p, state, vertices, vertex_count, constants)) return failed("a draw the device has not");
  if (state.texture_count != p->textures) return failed("a texture count the program has not");
  Texture* textures[webgl::kAccelMaxTextures] = {};
  webgl::AccelTexelBuffer texel[webgl::kAccelMaxTextures] = {};
  graphics::TexelFormat texel_format[webgl::kAccelMaxTextures] = {};
  for (uint32_t i = 0; i < p->textures; ++i) {
    if ((state.texture_buffer_mask >> i) & 1) {
      const webgl::AccelTexelBuffer& tb = state.texel_buffers[i];
      const graphics::TexelFormat format = static_cast<graphics::TexelFormat>(tb.format);
      Buffer* buf = buffer_at(tb.buffer);
      const uint32_t bytes = graphics::texel_bytes(format);
      if (!limits_.texel_buffers || !buf || !owned(buf->pid, buf->device) || !(buf->flags & webgl::kAccelBufferTexelBuffer)) return failed("a texel buffer that is not there");
      if (!graphics::texel_format_valid(format) || !bytes || !tb.elements || tb.offset % bytes || tb.offset > buf->size ||
          uint64_t{tb.elements} > (buf->size - tb.offset) / bytes)
        return failed("a texel buffer range the device cannot take");
      texel[i] = tb;
      texel_format[i] = format;
      continue;
    }
    Texture* tx = texture_at(state.textures[i]);
    if (!tx || !owned(tx->pid, tx->device) || (is_depth_format(tx->format) && !limits_.sampled_depth)) return failed("a texture that is not there");
    if (tx->samples > 1 && (!limits_.multisample_textures || (is_depth_format(tx->format) && !limits_.multisample_depth_textures))) return failed("a multisampled texture the device cannot read");
    if (tx->alloc == color0 || tx->alloc == depth) return failed("a texture the draw also renders into");
    for (uint32_t k = 0; k + 1 < color_count; ++k)
      if (extra_colors[k] && tx->alloc == extra_colors[k]) return failed("a texture the draw also renders into");
    const webgl::AccelSampler& as = state.samplers[i];
    if ((as.mirror_s || as.mirror_t) && !(caps_.features & graphics::kFeatureAddressModes)) return failed("a sampler the device cannot");
    if ((as.border_s || as.border_t || as.mirror_once_s || as.mirror_once_t || as.separate_mag || as.anisotropy > 1 || as.border[0] != 0 || as.border[1] != 0 ||
         as.border[2] != 0 || as.border[3] != 0) &&
        !limits_.sampler_state)
      return failed("a sampler the device cannot");
    if (!finite_within(as.lod_bias, 100.0f) || !finite_within(as.min_lod, 100.0f) || !finite_within(as.max_lod, 1000.0f) || !finite_within(as.border[0], 1e6f) ||
        !finite_within(as.border[1], 1e6f) || !finite_within(as.border[2], 1e6f) || !finite_within(as.border[3], 1e6f))
      return failed("a sampler the device cannot");
    textures[i] = tx;
  }
  dxgk::Handle pipeline = pipeline_for(*p, state, color_count);
  if (!pipeline) return failed("the device refused the pipeline");
  // Stream output: the buffers the program's entries write, and where each this draw writes (bounded by the GL binding's end).
  uint32_t so_buffers = 0;
  uint32_t so_alloc[webgl::kAccelMaxStreamOutputBuffers] = {};
  if (state.stream_output) {
    for (uint32_t e = 0; e < p->stream_output_count; ++e) so_buffers |= 1u << p->stream_output[e].buffer;
    for (uint32_t b = 0; b < webgl::kAccelMaxStreamOutputBuffers; ++b) {
      if (!(so_buffers >> b & 1)) continue;
      const webgl::AccelState::StreamOutputBinding& sb = state.stream_output_buffers[b];
      Buffer* buf = buffer_at(sb.buffer);
      if (!buf || !owned(buf->pid, buf->device) || !(buf->flags & webgl::kAccelBufferStreamOutput)) return failed("a stream output buffer that is not there");
      if (sb.offset % 4 || sb.end % 4 || sb.offset > sb.end || sb.end > buf->size) return failed("a stream output range the device cannot take");
      so_alloc[b] = buf->alloc;
    }
  }
  uint64_t per_vertex_bytes = vertices.size();
  uint32_t stream_vb[webgl::kAccelMaxStreamBuffers] = {};
  uint32_t stream_ib = 0xFFFFFFFFu;
  if (state.use_streams) {
    for (uint32_t i = 0; i < state.streams.buffer_count; ++i) {
      Buffer* b = buffer_at(state.streams.buffer[i]);
      if (!b || !owned(b->pid, b->device) || !(b->flags & 1)) return failed("a stream vertex buffer that is not there");
      if (state.streams.offset[i] > b->size) return failed("a vertex buffer offset past its buffer");
      if (i < webgl::kAccelMaxStreamBuffers) stream_vb[i] = b->alloc;
    }
    if (state.streams.index_buffer) {
      Buffer* b = buffer_at(state.streams.index_buffer);
      if (!b || !owned(b->pid, b->device) || !(b->flags & 2)) return failed("a stream index buffer that is not there");
      if (state.streams.index_offset > b->size) return failed("an index buffer offset past its buffer");
      stream_ib = b->alloc;
    }
  }
  if (state.instanced && !state.use_streams) {
    const uint32_t instanced = static_cast<uint32_t>(__builtin_popcount(state.instanced));
    const uint64_t instance_bytes = uint64_t{state.instances} * instanced * 16;
    if (instance_bytes > vertices.size()) return failed("instances past the vertices");
    per_vertex_bytes = vertices.size() - instance_bytes;
  }
  dxgk::Handle vertex_alloc = 0;
  uint32_t vertex_ring_offset = 0;
  if (!state.use_streams && vertices.size()) {
    if (!stage_vertices(vertices, &vertex_alloc, &vertex_ring_offset)) return false;
  }
  const uint32_t need_allocs = (state.use_streams ? state.streams.buffer_count + (stream_ib != 0xFFFFFFFFu ? 1 : 0) : (vertex_alloc ? 1u : 0u)) + p->textures +
                                 (graphics::kMaxColorTargets + 3) + webgl::kAccelMaxStreamOutputBuffers;
  if (!ensure_stream_room(need_allocs, constants.size() + 512 + 64 * webgl::kAccelMaxStreamOutputBuffers)) return false;
  if (!apply_predicate()) return false;
  const uint32_t ci = color0 ? stream_allocs_.add(color0) : dxgk::kNoAllocation;
  if (ci == 0xFFFFFFFFu && color0) return failed("out of memory for the allocation list");
  uint32_t ei[graphics::kMaxColorTargets - 1] = {};
  for (uint32_t i = 0; i + 1 < color_count; ++i) {
    if (!extra_colors[i]) {
      ei[i] = dxgk::kNoAllocation;      // (a gap)
      continue;
    }
    ei[i] = stream_allocs_.add(extra_colors[i]);
    if (ei[i] == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  }
  uint32_t di = dxgk::kNoAllocation;
  if (depth) {
    di = stream_allocs_.add(depth);
    if (di == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  }
  uint32_t soi[webgl::kAccelMaxStreamOutputBuffers] = {};
  for (uint32_t b = 0; b < webgl::kAccelMaxStreamOutputBuffers; ++b) {
    if (!(so_buffers >> b & 1)) continue;
    soi[b] = stream_allocs_.add(so_alloc[b]);
    if (soi[b] == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  }
  uint32_t vbi[webgl::kAccelMaxStreamBuffers] = {};
  uint32_t ibi = 0xFFFFFFFFu;
  if (state.use_streams) {
    for (uint32_t i = 0; i < state.streams.buffer_count && i < webgl::kAccelMaxStreamBuffers; ++i) {
      vbi[i] = stream_allocs_.add(stream_vb[i]);
      if (vbi[i] == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
    }
    if (stream_ib != 0xFFFFFFFFu) {
      ibi = stream_allocs_.add(stream_ib);
      if (ibi == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
    }
  } else if (vertex_alloc) {
    vbi[0] = stream_allocs_.add(vertex_alloc);
    if (vbi[0] == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  }
  dxgk::CommandWriter& w = stream_;
  begin_pass(w, ci, ei, color_count, di, 0, graphics::Vec4{0, 0, 0, 0}, 0, 0, color_layers, color_layer_counts, depth_layer, depth_layer_count);
  w.bind_pipeline(pipeline);
  if (state.stream_output) {
    for (uint32_t b = 0; b < webgl::kAccelMaxStreamOutputBuffers; ++b) {
      if (!(so_buffers >> b & 1)) {
        w.set_stream_output(b, dxgk::kNoAllocation);
        continue;
      }
      const webgl::AccelState::StreamOutputBinding& sb = state.stream_output_buffers[b];
      w.set_stream_output(b, soi[b], static_cast<uint32_t>(sb.offset), static_cast<uint32_t>(sb.end));
    }
  }
  if (state.use_streams) {
    for (uint32_t i = 0; i < state.streams.buffer_count && i < webgl::kAccelMaxStreamBuffers; ++i)
      w.bind_vertex_buffer_slot(static_cast<uint8_t>(i), vbi[i], static_cast<uint32_t>(state.streams.offset[i]));
    if (ibi != 0xFFFFFFFFu)
      w.bind_index_buffer(ibi, state.streams.index_32 ? graphics::IndexType::Uint32 : graphics::IndexType::Uint16, static_cast<uint32_t>(state.streams.index_offset));
  } else if (vertex_alloc) {
    w.bind_vertex_buffer(vbi[0], vertex_ring_offset);
    if (state.instanced) {
      const uint64_t slot1 = uint64_t{vertex_ring_offset} + per_vertex_bytes;
      if (slot1 > 0xFFFFFFFFull) return failed("a vertex buffer offset the device cannot take");
      w.bind_vertex_buffer_slot(1, vbi[0], static_cast<uint32_t>(slot1));
    }
  }
  if (constants.size()) w.push_constants(constants);
  for (uint32_t i = 0; i < p->textures; ++i) {
    if ((state.texture_buffer_mask >> i) & 1) {
      Buffer* buf = buffer_at(texel[i].buffer);
      const uint32_t ti = stream_allocs_.add(buf->alloc);
      if (ti == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
      const uint32_t bytes = graphics::texel_bytes(texel_format[i]);
      w.bind_texel_buffer(graphics::kTexelBufferSlotBase + i, ti, static_cast<uint32_t>(texel[i].offset / bytes), texel[i].elements, texel_format[i]);
      continue;
    }
    const webgl::AccelSampler& as = state.samplers[i];
    graphics::SamplerDesc sampler;
    sampler.filter = as.linear ? graphics::Filter::Linear : graphics::Filter::Nearest;
    const auto mode = [](bool repeat, bool mirror, bool border, bool mirror_once) {
      return border ? graphics::AddressMode::ClampToBorder
                    : mirror_once ? graphics::AddressMode::MirrorOnce : mirror ? graphics::AddressMode::MirrorRepeat
                                                                                : (repeat ? graphics::AddressMode::Repeat : graphics::AddressMode::ClampToEdge);
    };
    sampler.address_u = mode(as.repeat_s, as.mirror_s, as.border_s, as.mirror_once_s);
    sampler.address_v = mode(as.repeat_t, as.mirror_t, as.border_t, as.mirror_once_t);
    if (as.border_s || as.border_t) {
      sampler.custom_border = true;
      for (uint32_t k = 0; k < 4; ++k) sampler.border_rgba[k] = as.border[k];
    }
    sampler.separate_mag = as.separate_mag;
    sampler.mag_filter = as.mag_linear ? graphics::Filter::Linear : graphics::Filter::Nearest;
    sampler.max_anisotropy = as.anisotropy < 1 ? 1 : (as.anisotropy > graphics::kMaxAnisotropy ? graphics::kMaxAnisotropy : as.anisotropy);
    sampler.mip_filter = as.mip == 2 ? graphics::MipFilter::Linear : (as.mip == 1 ? graphics::MipFilter::Nearest : graphics::MipFilter::None);
    sampler.min_lod = as.min_lod;
    sampler.max_lod = as.max_lod;
    sampler.lod_bias = as.lod_bias;
    const uint32_t ti = stream_allocs_.add(textures[i]->alloc);
    if (ti == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
    w.bind_texture(i, ti, sampler);
  }
  graphics::Viewport vp;
  vp.x = state.vp_x;
  vp.y = state.vp_y;
  vp.width = state.vp_w;
  vp.height = state.vp_h;
  vp.min_depth = state.depth_near;
  vp.max_depth = state.depth_far;
  w.set_viewport(vp);
  graphics::Rect2D sc{0, 0, width, height};
  if (state.scissor) sc = graphics::Rect2D{state.sc_x, state.sc_y, state.sc_w, state.sc_h};
  w.set_scissor(sc);
  if (state.use_streams) {
    const dxgk::Topology topo = static_cast<dxgk::Topology>(state.streams.topology);
    w.set_topology(topo, static_cast<dxgk::StripCut>(state.streams.strip_cut));
    const uint32_t instance_count = state.instances ? state.instances : 1;
    if (ibi != 0xFFFFFFFFu) {
      if (instance_count != 1)
        w.draw_indexed_instanced(vertex_count, instance_count, 0, state.streams.vertex_offset, 0);
      else
        w.draw_indexed(vertex_count, 0, state.streams.vertex_offset);
    } else if (instance_count != 1) {
      w.draw_instanced(vertex_count, instance_count, state.streams.first, 0);
    } else {
      w.draw(vertex_count, state.streams.first);
    }
  } else {
    const dxgk::Topology topo = state.topology == 1 ? dxgk::Topology::LineList
                                : state.topology == 2 ? dxgk::Topology::PointList
                                : state.topology == 3 ? dxgk::patch_list(state.patch_vertices)
                                : state.topology == 4 ? dxgk::Topology::LineListAdjacency
                                : state.topology == 5 ? dxgk::Topology::TriangleListAdjacency
                                                      : dxgk::Topology::TriangleList;
    w.set_topology(topo);
    if (state.instanced || state.instances != 1)
      w.draw_instanced(vertex_count, state.instances ? state.instances : 1);
    else
      w.draw(vertex_count);
  }
  w.end_pass();
  if (!w.ok()) return failed("out of memory for the command stream");
  return true;
}

bool DxgAccelerator::draw(uint32_t handle, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) {
  kernel::ScopedRecursiveMutex guard(lock_);
  Target* t = target_at(handle);
  if (!t || !owned(t->pid, t->device)) return failed("no such target");
  if (!ok_) return failed("no adapter");
  return draw_pass(t->color, nullptr, 1, t->depth, t->width, t->height, program, state, vertices, vertex_count, constants);
}

bool DxgAccelerator::clear_images(const webgl::AccelAttachments& a, bool color, const float rgba[4], bool depth, float depth_value) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_) return failed("no adapter");
  if (a.color_count > graphics::kMaxColorTargets || a.color_count > webgl::kAccelMaxColors || a.color_count > limits_.image_colors)
    return failed("more colour images than the device draws into");
  if (!a.depth && (a.depth_layer != 0 || a.depth_layer_count != 1)) return failed("a layer of a depth image that is not bound");
  uint32_t w = 0, h = 0, samples = 0, present = 0;
  bool any_integer = false, any_noninteger = false;
  dxgk::Handle colors[graphics::kMaxColorTargets] = {};
  uint32_t color_layers[graphics::kMaxColorTargets] = {};
  uint32_t color_layer_counts[graphics::kMaxColorTargets] = {};
  for (uint32_t i = 0; i < graphics::kMaxColorTargets; ++i) color_layer_counts[i] = 1;
  for (uint32_t i = 0; i < a.color_count; ++i) {
    if (!a.colors[i]) {
      if (!limits_.draw_buffer_gaps) return failed("a draw buffer without an image between two with one");
      if (a.color_layers[i] != 0 || (a.color_layer_counts[i] != 1 && a.color_layer_counts[i] != 0)) return failed("a layer of a colour image that is not bound");
      continue;      // (a gap: colors[i] stays 0)
    }
    Texture* t = texture_at(a.colors[i]);
    if (!t || !owned(t->pid, t->device) || !t->renderable || is_depth_format(t->format)) return failed("a colour image the device cannot draw into");
    const uint32_t layer_count = a.color_layer_counts[i] ? a.color_layer_counts[i] : 1u;
    if (a.color_layers[i] >= t->layers || layer_count > t->layers - a.color_layers[i]) return failed("a layer of a colour image that is not there");
    if (layer_count > 1 && !limits_.layered_colors) return failed("layered colour targets on a device without them");
    color_layers[i] = a.color_layers[i];
    color_layer_counts[i] = layer_count;
    if (w == 0) {
      w = t->width;
      h = t->height;
      samples = t->samples;
    } else if (t->width != w || t->height != h) return failed("colour images of different sizes");
    else if (t->samples != samples) return failed("images with different sample counts");
    colors[i] = t->alloc;
    const bool integer = dxgk::is_integer(dxg_format(t->format));
    any_integer = any_integer || integer;
    any_noninteger = any_noninteger || !integer;
    ++present;
  }
  dxgk::Handle dep = 0;
  if (a.depth) {
    Texture* t = texture_at(a.depth);
    if (!t || !owned(t->pid, t->device) || !is_depth_format(t->format) || !t->renderable) return failed("a depth image of another size, or not a depth image");
    if (w == 0) {
      w = t->width;
      h = t->height;
      samples = t->samples;
    } else if (t->width != w || t->height != h)
      return failed("images of different sizes");
    else if (t->samples != samples) return failed("images with different sample counts");
    const uint32_t layer_count = a.depth_layer_count ? a.depth_layer_count : 1u;
    if (a.depth_layer >= t->layers || layer_count > t->layers - a.depth_layer) return failed("a layer of a depth image that is not there");
    if (layer_count > 1 && !limits_.layered_depth) return failed("layered depth targets on a device without them");
    dep = t->alloc;
  }
  if (w == 0) return failed("no image to clear");
  if (!samples) samples = 1;
  uint32_t count = a.color_count;
  while (count > 0 && !colors[count - 1]) --count;
  const bool clear_color = color && count > 0 && present > 0;
  const bool clear_depth = depth && dep != 0;
  const bool clear_stencil = dep != 0 && a.stencil_clear >= 0 && a.stencil_clear <= 255 && limits_.stencil;
  if (!clear_color && !clear_depth && !clear_stencil) return true;
  if (clear_color && (!finite_within(rgba[0], 1e6f) || !finite_within(rgba[1], 1e6f) || !finite_within(rgba[2], 1e6f) || !finite_within(rgba[3], 1e6f)))
    return failed("a clear colour the device takes not");
  if (clear_color && any_integer && any_noninteger) return failed("integer and non-integer colour images in one clear");
  if (count == 0) {
    const dxgk::Handle b = blank_for(w, h, samples);
    if (!b) return failed("the device refused a blank colour image");
    colors[0] = b;
  }
  if (!ensure_stream_room(graphics::kMaxColorTargets + 1, 128)) return false;
  if (!apply_predicate()) return false;
  const uint32_t ci = colors[0] ? stream_allocs_.add(colors[0]) : dxgk::kNoAllocation;
  if (ci == 0xFFFFFFFFu && colors[0]) return failed("out of memory for the allocation list");
  uint32_t ei[graphics::kMaxColorTargets - 1] = {};
  const uint32_t pass_count = count ? count : 1;
  for (uint32_t i = 1; i < pass_count; ++i) {
    if (!colors[i]) {
      ei[i - 1] = dxgk::kNoAllocation;      // (a gap)
      continue;
    }
    ei[i - 1] = stream_allocs_.add(colors[i]);
    if (ei[i - 1] == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  }
  uint32_t di = dxgk::kNoAllocation;
  if (dep) {
    di = stream_allocs_.add(dep);
    if (di == 0xFFFFFFFFu) return failed("out of memory for the allocation list");
  }
  float cd = depth_value;
  if (!(cd >= 0.0f)) cd = 0.0f;
  if (cd > 1.0f) cd = 1.0f;
  const uint32_t flags =
      (clear_color ? dxgk::kPassClearColor : 0) | (clear_depth ? dxgk::kPassClearDepth : 0) | (clear_stencil ? dxgk::kPassClearStencil : 0);
  graphics::Vec4 clear_value{clear_color ? rgba[0] : 0.0f, clear_color ? rgba[1] : 0.0f, clear_color ? rgba[2] : 0.0f, clear_color ? rgba[3] : 0.0f};
  if (clear_color && any_integer) {
    // (integer targets take the clear colour as their integer bits, as the CPU does: truncate to a 32-bit integer and keep its bits)
    const auto packed = [](float v) { return __builtin_bit_cast(float, static_cast<uint32_t>(static_cast<int32_t>(v))); };
    clear_value = graphics::Vec4{packed(rgba[0]), packed(rgba[1]), packed(rgba[2]), packed(rgba[3])};
  }
  if (pass_count == 1 && !colors[0]) {
    color_layers[0] = 0;
    color_layer_counts[0] = 1;
  }
  dxgk::CommandWriter& wcmd = stream_;
  begin_pass(wcmd, ci, ei, pass_count, di, flags, clear_value, cd, clear_stencil ? static_cast<uint32_t>(a.stencil_clear) : 0, color_layers, color_layer_counts, a.depth_layer,
             a.depth ? (a.depth_layer_count ? a.depth_layer_count : 1u) : 1u);
  wcmd.end_pass();
  if (!wcmd.ok()) return failed("out of memory for the command stream");
  return true;
}

bool DxgAccelerator::draw_images(const webgl::AccelAttachments& a, uint32_t program, const webgl::AccelState& state, ConstByteView vertices, uint32_t vertex_count,
                                 ConstByteView constants) {
  kernel::ScopedRecursiveMutex guard(lock_);
  if (!ok_) return failed("no adapter");
  if (a.color_count > graphics::kMaxColorTargets || a.color_count > webgl::kAccelMaxColors || a.color_count > limits_.image_colors)
    return failed("more colour images than the device draws into");
  if (!a.depth && (a.depth_layer != 0 || a.depth_layer_count != 1)) return failed("a layer of a depth image that is not bound");
  uint32_t w = 0, h = 0, samples = 0, present = 0;
  dxgk::Handle colors[graphics::kMaxColorTargets] = {};
  uint32_t color_layers[graphics::kMaxColorTargets] = {};
  uint32_t color_layer_counts[graphics::kMaxColorTargets] = {};
  for (uint32_t i = 0; i < graphics::kMaxColorTargets; ++i) color_layer_counts[i] = 1;
  for (uint32_t i = 0; i < a.color_count; ++i) {
    if (!a.colors[i]) {
      if (!limits_.draw_buffer_gaps) return failed("a draw buffer without an image between two with one");
      if (a.color_layers[i] != 0 || (a.color_layer_counts[i] != 1 && a.color_layer_counts[i] != 0)) return failed("a layer of a colour image that is not bound");
      continue;      // (a gap: colors[i] stays 0)
    }
    Texture* t = texture_at(a.colors[i]);
    if (!t || !owned(t->pid, t->device) || !t->renderable || is_depth_format(t->format)) return failed("a colour image the device cannot draw into");
    const uint32_t layer_count = a.color_layer_counts[i] ? a.color_layer_counts[i] : 1u;
    if (a.color_layers[i] >= t->layers || layer_count > t->layers - a.color_layers[i]) return failed("a layer of a colour image that is not there");
    if (layer_count > 1 && !limits_.layered_colors) return failed("layered colour targets on a device without them");
    color_layers[i] = a.color_layers[i];
    color_layer_counts[i] = layer_count;
    if (w == 0) {
      w = t->width;
      h = t->height;
      samples = t->samples;
    } else if (t->width != w || t->height != h) return failed("colour images of different sizes");
    else if (t->samples != samples) return failed("images with different sample counts");
    colors[i] = t->alloc;
    ++present;
  }
  dxgk::Handle dep = 0;
  if (a.depth) {
    Texture* t = texture_at(a.depth);
    if (!t || !owned(t->pid, t->device) || !is_depth_format(t->format) || !t->renderable) return failed("a depth image of another size, or not a depth image");
    if (w == 0) {
      w = t->width;
      h = t->height;
      samples = t->samples;
    } else if (t->width != w || t->height != h)
      return failed("images of different sizes");
    else if (t->samples != samples) return failed("images with different sample counts");
    const uint32_t layer_count = a.depth_layer_count ? a.depth_layer_count : 1u;
    if (a.depth_layer >= t->layers || layer_count > t->layers - a.depth_layer) return failed("a layer of a depth image that is not there");
    if (layer_count > 1 && !limits_.layered_depth) return failed("layered depth targets on a device without them");
    dep = t->alloc;
  }
  if (w == 0) return failed("no image to draw into");
  if (!samples) samples = 1;
  if (samples > 1 && !state.multisample) return failed("a multisampled image drawn into without multisampling");
  if (samples == 1 && state.multisample) return failed("multisampling without a multisampled attachment");
  uint32_t count = a.color_count;
  while (count > 0 && !colors[count - 1]) --count;
  if (present == 0) {
    // (a depth-only draw, or a pass whose colour draw buffers are all gaps: no colour output is written)
    if (!limits_.blend_state) return failed("a depth-only draw on a device without colour masks");
    const dxgk::Handle b = blank_for(w, h, samples);
    if (!b) return failed("the device refused a blank colour image");
    colors[0] = b;
    webgl::AccelState masked = state;
    if (!masked.custom_blend) {
      masked.custom_blend = true;
      masked.src_rgb = masked.src_alpha = 1;
      masked.dst_rgb = masked.dst_alpha = 0;
      masked.op_rgb = masked.op_alpha = 0;
      masked.depth_compare = 3;
      masked.blend = false;
    }
    masked.color_mask = 0;
    masked.per_target = false;
    return draw_pass(colors[0], nullptr, 1, dep, w, h, program, masked, vertices, vertex_count, constants, samples, a.depth_layer, a.depth_layer_count,
                     color_layers, color_layer_counts);
  }
  return draw_pass(colors[0], colors + 1, count, dep, w, h, program, state, vertices, vertex_count, constants, samples, a.depth_layer, a.depth_layer_count,
                   color_layers, color_layer_counts);
}

}  // namespace graphics
