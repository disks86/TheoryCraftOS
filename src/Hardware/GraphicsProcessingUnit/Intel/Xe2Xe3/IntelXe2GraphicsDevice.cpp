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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GraphicsDevice.hpp"

#if defined(INTEL_XE2_3D_DEVICE)

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ContextStart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Packer.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2StructureTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Xe3State.hpp"

namespace hardware::intel_xe2 {

using graphics::RecordedCommandType;
namespace st = intel_eu::shader_target;
namespace pk = cmd::xe2;
namespace ss = cmd::st::xe2;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kNoSource = 0xFFFF;
constexpr uint32_t kF32One = 0x3F800000u, kF32MinusOne = 0xBF800000u;
// Values of the Commands and Structures companions (11.1: tile mode 3 = Tile4; the enumerations of the companions).
constexpr uint32_t kCullBoth = 0, kCullNone = 1, kCullFront = 2, kCullBack = 3;
constexpr uint32_t kApiModeDx101 = 2;
constexpr uint32_t kSurfType2d = 1, kSurfTypeNull = 7;
constexpr uint32_t kTileModeLinear = 0, kTileModeTile4 = 3;
constexpr uint32_t kDepthFormatD32Float = 1;
constexpr uint32_t kIndexWord = 1, kIndexDword = 2;
constexpr uint32_t kTopoTriList = 4, kTopoRectList = 15;
constexpr uint32_t kCompareAlways = 0, kCompareLequal = 4;
constexpr uint32_t kComponentNoStore = 0, kComponentStoreSrc = 1, kComponentStore0 = 2, kComponentStore1Fp = 3;
constexpr uint32_t kL1WriteBack = 2;
constexpr uint32_t kSelectRed = 4, kSelectGreen = 5, kSelectBlue = 6, kSelectAlpha = 7;
constexpr uint32_t kBlendOne = 1, kBlendSrcAlpha = 3, kBlendZero = 17, kBlendInvSrcAlpha = 19;
// MOCS index 1 for every usage (9.6), as the field holds it (index shifted left by one).
constexpr uint32_t kMocs = mocs_field(kMesaMocsIndex, false);
// Surface formats: the Xe2 document has no format companion; the values are the hardware's numbering of
// docs/Hardware/Intel/Gen9Skylake.Formats.md (the same field and values on every generation since; status file).
constexpr uint32_t kFmtR32G32B32A32Float = 0x000, kFmtR32G32B32Float = 0x040, kFmtR32G32Float = 0x085, kFmtR32Float = 0x0D8;
constexpr uint32_t kFmtB8G8R8A8Unorm = 0x0C0, kFmtR8G8B8A8Unorm = 0x0C7;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint32_t f32_bits(float value) { return __builtin_bit_cast(uint32_t, value); }
bool finite(float value) { return (f32_bits(value) & 0x7F800000u) != 0x7F800000u; }

const char* const kClearVertexText = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
const char* const kClearFragmentText = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

uint32_t color_surface_format(graphics::Format f) {
  return f == graphics::Format::R8G8B8A8Unorm ? kFmtR8G8B8A8Unorm : kFmtB8G8R8A8Unorm;
}

bool vertex_float_format(graphics::VertexFormat f, uint32_t* format, uint32_t* components) {
  switch (f) {
    case graphics::VertexFormat::Float1: *format = kFmtR32Float, *components = 1; return true;
    case graphics::VertexFormat::Float2: *format = kFmtR32G32Float, *components = 2; return true;
    case graphics::VertexFormat::Float3: *format = kFmtR32G32B32Float, *components = 3; return true;
    case graphics::VertexFormat::Float4: *format = kFmtR32G32B32A32Float, *components = 4; return true;
    default: return false;
  }
}

// Fills a zeroed structure of the heap from the generated layouts: whole or nothing (false leaves the area zero).
template <typename Fill>
bool pack(ArrayView<uint32_t> out, uint32_t dwords, Fill&& fill) {
  if (out.size() < dwords) [[unlikely]] return false;
  for (uint32_t& d : out) d = 0;
  Xe2Packer p(out, 0);
  fill(p);
  if (!p.ok()) [[unlikely]] {
    for (uint32_t& d : out) d = 0;
    return false;
  }
  return true;
}

// A packet whose only content is its header (the disabled stages, the packets every field of which stays zero).
bool zero_packet(Xe2CommandWriter& w, uint32_t header, uint32_t length) {
  return xe2_emit_packet(w, header, length, [](Xe2Packer&, ArrayView<uint32_t>) {});
}

// The clear rectangles: no varyings, one float4 position element.
constexpr Xe2GdLinkage kNoLinkage{};
constexpr Xe2GdElement kPosition{kFmtR32G32B32A32Float, 0, 4};

void put_vertex(ArrayView<uint32_t> out, uint32_t at, uint32_t x, uint32_t y, uint32_t z) {
  out[at] = x;
  out[at + 1] = y;
  out[at + 2] = z;
  out[at + 3] = kF32One;
}

}  // namespace

const char* xe2_gd_failure_name(Xe2GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not recorded", "bad pass",      "bad draw",    "texture refused",
                                           "state refused", "unsupported",  "out of memory", "batch failed"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

Optional<Xe2GdUrb> xe2_gd_urb(RenderGeneration generation, uint32_t urb_kib, uint32_t vue_slots) {
  if (vue_slots == 0 || urb_kib <= kXe2GdPushKib) [[unlikely]] return {};
  const uint32_t rows = (vue_slots * 16 + 63) / 64;   // 64-byte units
  const uint32_t start = kXe2GdPushKib * 1024 / kXe2GdUrbChunkBytes;
  const uint64_t room = uint64_t{urb_kib - kXe2GdPushKib} * 1024;
  uint64_t entries = room / (uint64_t{rows} * 64);
  const UrbLimits limits = urb_limits(generation, UrbStage::Vertex);
  entries = entries > limits.max_entries ? limits.max_entries : entries;
  entries &= ~uint64_t{7};
  if (entries < limits.min_entries || rows > 1024) [[unlikely]] return {};
  Xe2GdUrb u;
  u.vs_start = start;
  u.vs_entries = static_cast<uint32_t>(entries);
  u.vs_entry_size = rows - 1;
  return u;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// The state of one draw, as the replay or the clear path assembles it.

struct IntelXe2GraphicsDevice::DrawSetup {
  const IntelXe2GdShader* vs = nullptr;
  const IntelXe2GdShader* ps = nullptr;
  const Xe2GdLinkage* linkage = nullptr;
  const Xe2GdElement* elements = nullptr;
  uint32_t element_count = 0;
  uint32_t stride = 0;
  uint64_t vb_address = 0, vb_size = 0;   // vb_address 0: a null vertex buffer
  bool indexed = false;
  uint64_t ib_address = 0, ib_size = 0;
  uint32_t index_format = kIndexWord;
  uint32_t topology = kTopoTriList;
  uint32_t count = 0, first = 0, instances = 1, first_instance = 0;
  int32_t base_vertex = 0;
  uint32_t cull = kCullNone;
  bool front_ccw = true;
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = kCompareAlways;
  Xe2GdBlend blend;
  ConstByteView constants;
  IntelXe2GdImage* color = nullptr;
  IntelXe2GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;   // the target's extent
  IntelXe2GdImage* textures[kXe2GdTextureUnits] = {};
  const graphics::SamplerDesc* samplers[kXe2GdTextureUnits] = {};
  uint32_t texture_count = 0;
  graphics::Viewport viewport;
  uint32_t scissor[4] = {};   // x0, y0, x1, y1
  bool flat_last = false;
};

struct IntelXe2GraphicsDevice::PassState {
  graphics::RenderPassBegin begin;
  IntelXe2GdImage* color = nullptr;
  IntelXe2GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
};

// ------------------------------------------------------------------------------------------------------------------------------------

ByteView IntelXe2GdBuffer::map() {
  ByteView v;
  return memory_.view(0, size_, &v) ? v : ByteView();
}

IntelXe2GraphicsDevice::IntelXe2GraphicsDevice(allocators::IAllocator& allocator, IntelXe2RenderQueue& queue, const Xe2Identity& identity,
                                               const Xe2GdConfig& config)
    : allocator_(allocator),
      queue_(queue),
      identity_(identity),
      config_(config),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recorders_(allocator),
      batch_(allocator),
      heap_(allocator) {}

IntelXe2GraphicsDevice::~IntelXe2GraphicsDevice() {
  // Everything mapped goes back to the queue before the objects go.
  ObjectCursor cursor;
  if (images_.first(&cursor)) {
    do queue_.release(images_.element(cursor)->memory_);
    while (images_.next(&cursor));
  }
  if (buffers_.first(&cursor)) {
    do queue_.release(buffers_.element(cursor)->memory_);
    while (buffers_.next(&cursor));
  }
  if (modules_.first(&cursor)) {
    do queue_.release(modules_.element(cursor)->kernel_);
    while (modules_.next(&cursor));
  }
  queue_.release(heap_);
}

Xe2RenderStatus IntelXe2GraphicsDevice::initialize() {
  if (ready_) return Xe2RenderStatus::Ok;
  const Optional<RenderGeneration> g = render_generation(identity_.graphics_version());
  const Optional<intel_eu::DeviceTraits> traits = eu_device_traits(identity_);
  if (!g || !traits || !queue_.ready()) [[unlikely]] return Xe2RenderStatus::NotReady;
  generation_ = *g;
  if (config_.fragment_simd != 0 && config_.fragment_simd != 16 && config_.fragment_simd != 32) [[unlikely]] return Xe2RenderStatus::Invalid;
  if (!backend_.has_value()) {
    intel_eu::ShaderBackendConfig bc;
    bc.fragment_simd = config_.fragment_simd;
    backend_.emplace(allocator_, *traits, bc);
  }
  const uint32_t kib = config_.urb_kib ? config_.urb_kib : urb_default_kib(generation_);
  const Optional<Xe2GdUrb> urb = xe2_gd_urb(generation_, kib, kXe2GdVueSlots);
  if (!urb) [[unlikely]] return Xe2RenderStatus::Invalid;
  urb_ = *urb;
  if (!batch_.resize(queue_.max_batch_dwords())) [[unlikely]] return Xe2RenderStatus::OutOfMemory;
  if (!heap_.valid()) {
    const Xe2RenderStatus status = queue_.allocate(kXe2GdHeapBytes, kPage, heap_);
    if (status != Xe2RenderStatus::Ok) [[unlikely]] return status;
  }
  if (!clear_vs_) clear_vs_ = compile(graphics::ShaderStage::Vertex, kClearVertexText, false);
  if (!clear_ps_) clear_ps_ = compile(graphics::ShaderStage::Fragment, kClearFragmentText, false);
  if (!clear_vs_ || !clear_ps_) [[unlikely]] return Xe2RenderStatus::OutOfMemory;
  ready_ = true;
  return Xe2RenderStatus::Ok;
}

graphics::DeviceInfo IntelXe2GraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = generation_ == RenderGeneration::Xe2 ? "Intel Xe2" : generation_ == RenderGeneration::Xe3 ? "Intel Xe3" : "Intel Xe3P";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kXe2GdPushConstantBytes;
  d.limits.vertex_attributes = kXe2GdVertexAttributes;
  d.limits.varyings = kXe2GdVaryings;
  d.limits.texture_units = kXe2GdTextureUnits;
  d.limits.vertex_buffers = 1;
  return d;
}

bool IntelXe2GraphicsDevice::present(graphics::IImage* image) {
  (void)image;
  return false;
}

// --- buffers -------------------------------------------------------------------------------------------------------------------------

graphics::IBuffer* IntelXe2GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  if (!ready_ || size == 0 || size > (uint64_t{1} << 32)) [[unlikely]] return nullptr;
  IntelXe2GdBuffer* b = buffers_.emplace(allocator_, size, usage);
  if (!b) [[unlikely]] return nullptr;
  if (queue_.allocate(size, kPage, b->memory_) != Xe2RenderStatus::Ok) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void IntelXe2GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  IntelXe2GdBuffer* b = static_cast<IntelXe2GdBuffer*>(buffer);
  if (!buffer || !buffers_.contains(b)) return;
  queue_.release(b->memory_);
  (void)buffers_.erase(b);
}

// --- images --------------------------------------------------------------------------------------------------------------------------

graphics::IImage* IntelXe2GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  using graphics::Format;
  if (!ready_) [[unlikely]] return nullptr;
  const bool color = desc.format == Format::B8G8R8A8Unorm || desc.format == Format::R8G8B8A8Unorm;
  const bool depth = desc.format == Format::D32Float;
  if (!color && !depth) [[unlikely]] return nullptr;
  if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.width > kXe2GdMaxDimension ||
      desc.extent.height > kXe2GdMaxDimension) [[unlikely]]
    return nullptr;
  // One level, one layer, one sample, 2D; no stencil plane and no sampled depth (DeviceLimits says neither).
  if (desc.mip_levels != 1 || desc.layers != 1 || desc.samples != 1 || desc.kind != graphics::TextureKind::Texture2D || desc.stencil)
      [[unlikely]]
    return nullptr;
  if (depth && (desc.usage & ~graphics::kImageDepthAttachment) != 0) [[unlikely]] return nullptr;
  if (color && (desc.usage & (graphics::kImageDepthAttachment | graphics::kImageStorage)) != 0) [[unlikely]] return nullptr;

  IntelXe2GdImage* image = images_.emplace(allocator_, desc);
  if (!image) [[unlikely]] return nullptr;
  SurfaceDesc& s = image->surface_;
  s.dim = SurfaceDim::D2;
  s.width = desc.extent.width;
  s.height = desc.extent.height;
  s.bpb = 32;
  s.usage = depth ? surface_usage::kDepth : surface_usage::kRenderTarget | surface_usage::kTexture;
  image->surface_format_ = color ? color_surface_format(desc.format) : 0;
  if (calc_layout(s, Tiling::Tile4, &image->layout_) != LayoutStatus::Ok ||
      queue_.allocate(image->layout_.size, kPage, image->memory_) != Xe2RenderStatus::Ok) [[unlikely]] {
    queue_.release(image->memory_);
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void IntelXe2GraphicsDevice::destroy_image(graphics::IImage* image) {
  IntelXe2GdImage* i = static_cast<IntelXe2GdImage*>(image);
  if (!image || !images_.contains(i)) return;
  queue_.release(i->memory_);
  (void)images_.erase(i);
}

bool IntelXe2GdImage::pixel_offset(uint32_t x, uint32_t y, uint64_t* out) const {
  const Optional<uint64_t> at = element_offset(surface_, layout_, 0, 0, 0, 0, x, y);
  if (!at) [[unlikely]] return false;
  *out = *at;
  return true;
}

bool IntelXe2GdImage::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t n = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (desc_.format == graphics::Format::D32Float || out.size() < n) [[unlikely]] return false;
  memory_.invalidate();
  const bool rgba = desc_.format == graphics::Format::R8G8B8A8Unorm;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    for (uint32_t x = 0; x < desc_.extent.width; ++x) {
      uint64_t at = 0;
      ByteView px;
      if (!pixel_offset(x, y, &at) || !memory_.view(at, 4, &px)) [[unlikely]] return false;
      const uint32_t c0 = px[0], c1 = px[1], c2 = px[2], a = px[3];
      // B8G8R8A8: bytes B, G, R, A; R8G8B8A8: R, G, B, A.
      const uint32_t r = rgba ? c0 : c2, b = rgba ? c2 : c0;
      out[uint64_t{y} * desc_.extent.width + x] = (a << 24) | (r << 16) | (c1 << 8) | b;
    }
  }
  return true;
}

bool IntelXe2GdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  const uint64_t n = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (desc_.format == graphics::Format::D32Float || pixels.size() < n) [[unlikely]] return false;
  const bool rgba = desc_.format == graphics::Format::R8G8B8A8Unorm;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    for (uint32_t x = 0; x < desc_.extent.width; ++x) {
      const uint32_t p = pixels[uint64_t{y} * desc_.extent.width + x];
      uint64_t at = 0;
      ByteView px;
      if (!pixel_offset(x, y, &at) || !memory_.view(at, 4, &px)) [[unlikely]] return false;
      const uint8_t r = static_cast<uint8_t>(p >> 16), g = static_cast<uint8_t>(p >> 8), b = static_cast<uint8_t>(p);
      px[0] = rgba ? r : b;
      px[1] = g;
      px[2] = rgba ? b : r;
      px[3] = static_cast<uint8_t>(p >> 24);
    }
  }
  memory_.clean();
  return true;
}

// --- shaders -------------------------------------------------------------------------------------------------------------------------

IntelXe2GdShader* IntelXe2GraphicsDevice::compile(graphics::ShaderStage stage, const char* text, bool tgsi_gl) {
  if (text == nullptr || !backend_.has_value() || (stage != graphics::ShaderStage::Vertex && stage != graphics::ShaderStage::Fragment))
      [[unlikely]]
    return nullptr;
  gpu::ShaderSource source;
  source.stage = stage == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(text);
  gpu::ShaderOptions options;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_->compile(source, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    message_ = binary.message;
    return nullptr;
  }
  const gpu::ShaderMetadata& md = binary.metadata;
  const uint32_t simd = md.target[st::kDispatchSimd];
  if (stage == graphics::ShaderStage::Vertex ? simd != 16 : (simd != 16 && simd != 32)) [[unlikely]] {
    message_ = "a dispatch width the stage state cannot take";
    return nullptr;
  }
  if (md.target[st::kScratchBytes] != 0) [[unlikely]] {
    // Scratch is a SURFTYPE_SCRATCH surface from Xe-HPG on, whose layout the document does not give (status file).
    message_ = "the kernel spills to scratch space, which the device does not program";
    return nullptr;
  }
  IntelXe2GdShader* shader = modules_.emplace(allocator_, stage);
  if (!shader) [[unlikely]] return nullptr;
  // The kernel and the bytes the instruction prefetcher may read past its end (ExecutionUnitIsa.md section 16).
  const uint64_t bytes = uint64_t{binary.code.size()} + md.target[st::kPrefetchPadding];
  ByteView code;
  if (queue_.allocate(bytes, kPage, shader->kernel_) != Xe2RenderStatus::Ok ||
      !shader->kernel_.view(0, binary.code.size(), &code) || !code.copy_from(binary.code.view())) [[unlikely]] {
    queue_.release(shader->kernel_);
    (void)modules_.erase(shader);
    return nullptr;
  }
  shader->kernel_.clean();
  shader->metadata_ = md;
  shader->tgsi_gl = tgsi_gl;
  return shader;
}

graphics::IShaderModule* IntelXe2GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  return compile(desc.stage, desc.tgsi, desc.tgsi_gl);
}

void IntelXe2GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  IntelXe2GdShader* s = static_cast<IntelXe2GdShader*>(module);
  if (!module || !modules_.contains(s) || s == clear_vs_ || s == clear_ps_) return;
  queue_.release(s->kernel_);
  (void)modules_.erase(s);
}

// --- pipelines -----------------------------------------------------------------------------------------------------------------------

bool IntelXe2GraphicsDevice::prepare_pipeline(const graphics::GraphicsPipelineDesc& desc, IntelXe2GdPipeline& p) {
  const IntelXe2GdShader* vs = static_cast<const IntelXe2GdShader*>(desc.vertex_shader);
  const IntelXe2GdShader* ps = static_cast<const IntelXe2GdShader*>(desc.fragment_shader);
  if (!vs || !ps || !modules_.contains(vs) || !modules_.contains(ps)) [[unlikely]] return false;
  if (vs->stage_ != graphics::ShaderStage::Vertex || ps->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] return false;
  // Stages and features the device does not offer.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count) [[unlikely]] return false;
  if (desc.attribute_count > kXe2GdVertexAttributes || desc.texture_count > kXe2GdTextureUnits || desc.varying_count > kXe2GdVaryings)
      [[unlikely]]
    return false;
  if (desc.vertex_stride > 2048) [[unlikely]] return false;   // VERTEX_BUFFER_STATE pitch (12 bits)
  const gpu::ShaderMetadata& vm = vs->metadata_;
  const gpu::ShaderMetadata& fm = ps->metadata_;
  if (vm.samplers_used != 0) [[unlikely]] return false;   // vertex textures: not offered
  if (desc.texture_count < 32 && (fm.samplers_used >> desc.texture_count) != 0) [[unlikely]] return false;
  if ((fm.target[st::kRenderTargetMask] & ~1u) != 0) [[unlikely]] return false;   // one colour target
  if (vm.constant_rows * 16 > kXe2GdPushConstantBytes || fm.constant_rows * 16 > kXe2GdPushConstantBytes) [[unlikely]] return false;
  if (vm.target[st::kVueSlots] > kXe2GdVueSlots || fm.target[st::kSetupInputs] > kXe2GdVaryings) [[unlikely]] return false;
  // Vertex elements: element e of the fetch is the VS input whose location is e.
  const uint32_t elements = vm.target[st::kVertexElements];
  if (elements > kXe2GdVertexAttributes + 1) [[unlikely]] return false;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    uint32_t fmt = 0, comps = 0;
    if (a.slot != 0 || a.per_instance || a.location >= kXe2GdVertexAttributes || !vertex_float_format(a.format, &fmt, &comps)) [[unlikely]]
      return false;
    if (a.offset > 2047 || (desc.vertex_stride && a.offset + 4 * comps > desc.vertex_stride)) [[unlikely]] return false;
  }
  p.element_count_ = elements;
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint16_t loc = vm.inputs[i].location;
    if (loc == gpu::ShaderLink::kNoLocation || loc >= elements) continue;
    for (uint32_t k = 0; k < desc.attribute_count; ++k) {
      const graphics::VertexAttribute& a = desc.attributes[k];
      if (a.location != i) continue;
      Xe2GdElement& e = p.elements_[loc];
      if (!vertex_float_format(a.format, &e.format, &e.components)) [[unlikely]] return false;
      e.offset = a.offset;
    }
  }
  // VS output slot to PS setup input (3DSTATE_SBE_SWIZ), by semantic.
  Xe2GdLinkage& l = p.linkage_;
  l.setup_inputs = fm.target[st::kSetupInputs];
  for (uint16_t& s : l.source) s = kNoSource;
  for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fm.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation || in.location >= l.setup_inputs) continue;
    if (in.flat) l.flat_mask |= 1u << in.location;
    for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vm.outputs[o];
      if (out.location == gpu::ShaderLink::kNoLocation || out.location < 2) continue;
      if (out.semantic == in.semantic && out.semantic_index == in.semantic_index) l.source[in.location] = static_cast<uint16_t>(out.location - 2);
    }
  }
  const uint32_t slots = vm.target[st::kVueSlots] > 2 ? vm.target[st::kVueSlots] - 2 : 0;
  l.read_length = slots ? (slots + 1) / 2 : 1;
  p.vs_ = vs;
  p.ps_ = ps;
  p.stride_ = desc.vertex_stride;
  p.cull_ = desc.cull_mode;
  p.front_ = desc.front_face;
  p.depth_test_ = desc.depth_test;
  p.depth_write_ = desc.depth_write;
  p.blend_.enable = desc.alpha_blend;
  p.texture_count_ = desc.texture_count;
  p.constant_bytes_ = (vm.constant_rows > fm.constant_rows ? vm.constant_rows : fm.constant_rows) * 16;
  p.last_vertex_flat_ = vs->tgsi_gl || ps->tgsi_gl;
  return true;
}

graphics::IPipeline* IntelXe2GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelXe2GdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  if (!prepare_pipeline(desc, *p)) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  return p;
}

void IntelXe2GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  IntelXe2GdPipeline* p = static_cast<IntelXe2GdPipeline*>(pipeline);
  if (pipeline && pipelines_.contains(p)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelXe2GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kXe2GdPushConstantBytes);
}

void IntelXe2GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  IntelXe2GdCommands* c = static_cast<IntelXe2GdCommands*>(commands);
  if (commands && recorders_.contains(c)) (void)recorders_.erase(c);
}

// --- batches -------------------------------------------------------------------------------------------------------------------------

bool IntelXe2GraphicsDevice::heap_alloc(uint64_t bytes, uint64_t alignment, uint64_t* offset) {
  const uint64_t at = align_up(heap_used_, alignment);
  if (at > kXe2GdHeapBytes || bytes > kXe2GdHeapBytes - at) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  heap_used_ = at + bytes;
  *offset = at;
  return true;
}

ArrayView<uint32_t> IntelXe2GraphicsDevice::heap_dwords(uint64_t offset, uint64_t dwords) {
  ArrayView<uint32_t> out;
  if (!heap_.dwords(offset, dwords, &out)) [[unlikely]] return ArrayView<uint32_t>();
  return out;
}

bool IntelXe2GraphicsDevice::set_blocks(ArrayView<uint32_t> state, ShaderState which, const IntelXe2GdShader& shader) {
  if (generation_ == RenderGeneration::Xe2) return true;   // the field exists from Xe3 (11.3)
  const uint8_t value = register_blocks(generation_, shader.metadata_.target[st::kRegistersUsed]);
  return set_register_blocks(state, which, generation_, value);
}

bool IntelXe2GraphicsDevice::open_batch() {
  if (batch_open_) return true;
  writer_ = Xe2CommandWriter(batch_.view());
  heap_used_ = 0;
  Xe2CommandWriter& w = writer_;
  bool ok = true;
  // The caches the previous batch may have filled with what the CPU has since rewritten (the heap above all), then the base addresses
  // after a stall with the render-target flush (11.2 step 6).
  PipeControl invalidate;
  invalidate.dw1_flags = PipeControlBits::kCsStall | PipeControlBits::kRenderTargetCacheFlush | PipeControlBits::kDepthCacheFlush |
                         PipeControlBits::kStateCacheInvalidate | PipeControlBits::kConstantCacheInvalidate |
                         PipeControlBits::kTextureCacheInvalidate | PipeControlBits::kVfCacheInvalidate |
                         PipeControlBits::kInstructionCacheInvalidate;
  ok = ok && pipe_control(w, invalidate);
  StateBaseAddresses sba;
  constexpr uint32_t kAllPages = (1u << 20) - 1;
  sba.general = {0, kAllPages};
  sba.indirect_object = {0, kAllPages};
  sba.instruction = {0, kAllPages};
  sba.surface = {heap_.gpu, 0};
  sba.dynamic = {heap_.gpu, static_cast<uint32_t>(kXe2GdHeapBytes / kPage)};
  sba.bindless_surface = {heap_.gpu, 0};
  sba.bindless_surface_size = static_cast<uint32_t>(kXe2GdHeapBytes / 64) - 1;
  sba.bindless_sampler = {heap_.gpu, static_cast<uint32_t>(kXe2GdHeapBytes / kPage)};
  ok = ok && state_base_address(w, generation_, sba);
  {
    namespace bp = pk::pkt_3dstate_binding_table_pool_alloc;
    ok = ok && xe2_emit_packet(w, bp::kHeader, bp::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(bp::kMocs, kMocs);
      p.address(bp::kBindingTablePoolBaseAddress, heap_.gpu);
      p.set(bp::kBindingTablePoolBufferSize, kXe2GdHeapBytes / kPage);
    });
  }
  // Push constants (the first 32 KiB of the URB: half to the vertex stage, nothing to the tessellation and geometry stages; the
  // pixel stage takes the rest: its allocation packet exists on Xe3P only).
  ok = ok && push_constant_alloc(w, generation_, PushConstantStage::Vs, kXe2GdVsPushKib, 0);
  ok = ok && push_constant_alloc(w, generation_, PushConstantStage::Hs, 0, kXe2GdVsPushKib);
  ok = ok && push_constant_alloc(w, generation_, PushConstantStage::Ds, 0, kXe2GdVsPushKib);
  ok = ok && push_constant_alloc(w, generation_, PushConstantStage::Gs, 0, kXe2GdVsPushKib);
  if (generation_ == RenderGeneration::Xe3P)
    ok = ok && push_constant_alloc(w, generation_, PushConstantStage::Ps, kXe2GdPushKib - kXe2GdVsPushKib, kXe2GdVsPushKib);
  // The URB split (11.5): the vertex entries after the push constants, no entries for the other stages (at the end of the vertex part).
  {
    namespace uv = pk::pkt_3dstate_urb_alloc_vs;
    const uint64_t vs_bytes = uint64_t{urb_.vs_entries} * (urb_.vs_entry_size + 1) * 64;
    uint64_t after = urb_.vs_start + (vs_bytes + kXe2GdUrbChunkBytes - 1) / kXe2GdUrbChunkBytes;
    after = after > 255 ? 255 : after;
    ok = ok && xe2_emit_packet(w, uv::kHeader, uv::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(uv::kVsUrbEntryAllocationSize, urb_.vs_entry_size);
      p.set(uv::kVsUrbStartingAddressSlice0, urb_.vs_start);
      p.set(uv::kVsUrbStartingAddressSliceN, urb_.vs_start);
      p.set(uv::kVsNumberOfUrbEntriesSlice0, urb_.vs_entries);
      p.set(uv::kVsNumberOfUrbEntriesSliceN, urb_.vs_entries);
    });
    namespace uh = pk::pkt_3dstate_urb_alloc_hs;
    namespace ud = pk::pkt_3dstate_urb_alloc_ds;
    namespace ug = pk::pkt_3dstate_urb_alloc_gs;
    ok = ok && xe2_emit_packet(w, uh::kHeader, uh::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(uh::kHsUrbStartingAddressSlice0, after);
      p.set(uh::kHsUrbStartingAddressSliceN, after);
    });
    ok = ok && xe2_emit_packet(w, ud::kHeader, ud::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(ud::kDsUrbStartingAddressSlice0, after);
      p.set(ud::kDsUrbStartingAddressSliceN, after);
    });
    ok = ok && xe2_emit_packet(w, ug::kHeader, ug::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(ug::kGsUrbStartingAddressSlice0, after);
      p.set(ug::kGsUrbStartingAddressSliceN, after);
    });
  }
  // The stages the device never uses, and the state that is the same for every draw.
  ok = ok && zero_packet(w, pk::pkt_3dstate_hs::kHeader, pk::pkt_3dstate_hs::kLength);
  ok = ok && zero_packet(w, pk::pkt_3dstate_te::kHeader, pk::pkt_3dstate_te::kLength);
  ok = ok && zero_packet(w, pk::pkt_3dstate_ds::kHeader, pk::pkt_3dstate_ds::kLength);
  ok = ok && zero_packet(w, pk::pkt_3dstate_gs::kHeader, pk::pkt_3dstate_gs::kLength);
  ok = ok && zero_packet(w, pk::pkt_3dstate_streamout::kHeader, pk::pkt_3dstate_streamout::kLength);
  ok = ok && zero_packet(w, pk::pkt_3dstate_vf::kHeader, pk::pkt_3dstate_vf::kLength);
  ok = ok && zero_packet(w, pk::pkt_3dstate_vf_sgvs_2::kHeader, pk::pkt_3dstate_vf_sgvs_2::kLength);
  ok = ok && w.raw(ArrayView<const uint32_t>(&pk::pkt_3dstate_vf_statistics::kHeader, 1));
  ok = ok && zero_packet(w, pk::pkt_3dstate_multisample::kHeader, pk::pkt_3dstate_multisample::kLength);
  {
    namespace sm = pk::pkt_3dstate_sample_mask;
    ok = ok && xe2_emit_packet(w, sm::kHeader, sm::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) { p.set(sm::kSampleMask, 1); });
  }
  uint64_t cc = 0;
  if (!heap_alloc(ss::st_color_calc_state::kLength * 4, 64, &cc)) [[unlikely]] return false;
  for (uint32_t& d : heap_dwords(cc, ss::st_color_calc_state::kLength)) d = 0;
  {
    namespace cp = pk::pkt_3dstate_cc_state_pointers;
    ok = ok && xe2_emit_packet(w, cp::kHeader, cp::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.address(cp::kColorCalcStatePointer, cc);
      p.flag(cp::kColorCalcStatePointerValid, true);
    });
  }
  if (!ok) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  batch_open_ = true;
  return true;
}

bool IntelXe2GraphicsDevice::flush_batch() {
  if (!batch_open_) return true;
  batch_open_ = false;
  // The render target and depth caches to memory before the CPU reads (the job's own end flushes are the submission's, 10.6).
  PipeControl flush;
  flush.dw1_flags = PipeControlBits::kCsStall | PipeControlBits::kRenderTargetCacheFlush | PipeControlBits::kDepthCacheFlush |
                    PipeControlBits::kDepthStall;
  flush.dw0_flags = PipeControlBits::kHdcPipelineFlush;
  if (!pipe_control(writer_, flush)) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  heap_.clean();
  const Xe2RenderStatus status = queue_.run(writer_.written());
  ++batches_;
  if (status != Xe2RenderStatus::Ok) [[unlikely]] return fail(Xe2GdFailure::BatchFailed, status);
  heap_.invalidate();
  return true;
}

bool IntelXe2GraphicsDevice::room_for_draw() {
  if (batch_open_ && writer_.space() >= kXe2GdDrawDwords + 64 && kXe2GdHeapBytes - heap_used_ >= kXe2GdDrawHeapBytes + 4096) return true;
  if (!flush_batch() || !open_batch()) [[unlikely]] return false;
  if (writer_.space() < kXe2GdDrawDwords + 64) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  return true;
}

bool IntelXe2GraphicsDevice::emit_depth_buffer(const IntelXe2GdImage* depth) {
  namespace db = pk::pkt_3dstate_depth_buffer;
  namespace hz = pk::pkt_3dstate_hier_depth_buffer;
  namespace sb = pk::pkt_3dstate_stencil_buffer;
  bool ok = xe2_emit_packet(writer_, db::kHeader, db::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
    p.set(db::kSurfaceFormat, kDepthFormatD32Float);
    p.set(db::kMocs, kMocs);
    if (!depth) {
      p.set(db::kSurfaceType, kSurfTypeNull);
      return;
    }
    p.set(db::kSurfaceType, kSurfType2d);
    p.flag(db::kDepthWriteEnable, true);
    p.set(db::kSurfacePitch, depth->layout_.row_pitch - 1);
    p.address(db::kSurfaceBaseAddress, depth->memory_.gpu, kPage);
    p.set(db::kWidth, depth->desc_.extent.width - 1);
    p.set(db::kHeight, depth->desc_.extent.height - 1);
    p.set(db::kTiledMode, kTileModeTile4);
    p.set(db::kMipTailStartLod, depth->layout_.miptail_field);
  });
  ok = ok && zero_packet(writer_, hz::kHeader, hz::kLength);
  ok = ok && xe2_emit_packet(writer_, sb::kHeader, sb::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
    p.set(sb::kSurfaceType, kSurfTypeNull);
    p.set(sb::kMocs, kMocs);
  });
  if (!ok) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  return true;
}

// The binding table (render target 0, null targets 1 to 7, textures from entry 8) and its surface states, in the heap: the table is an
// offset from the binding-table pool base and its entries offsets from the surface-state base, both the heap.
bool IntelXe2GraphicsDevice::emit_surfaces(const DrawSetup& draw, uint64_t* binding_table) {
  namespace rss = ss::st_render_surface_state;
  constexpr uint32_t entries = kXe2GdBindingTableEntries;
  uint64_t table = 0, states = 0;
  if (!heap_alloc(entries * 4, 64, &table) || !heap_alloc(uint64_t{entries} * rss::kLength * 4, 64, &states)) [[unlikely]] return false;
  ArrayView<uint32_t> t = heap_dwords(table, entries);
  if (t.size() != entries) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  for (uint32_t e = 0; e < entries; ++e) {
    const uint64_t offset = states + uint64_t{e} * rss::kLength * 4;
    ArrayView<uint32_t> state = heap_dwords(offset, rss::kLength);
    const IntelXe2GdImage* image = e == 0 ? draw.color
                                   : e >= intel_eu::kShaderTextureBindingBase && e - intel_eu::kShaderTextureBindingBase < draw.texture_count
                                       ? draw.textures[e - intel_eu::kShaderTextureBindingBase]
                                       : nullptr;
    bool fine = pack(state, rss::kLength, [&](Xe2Packer& p) {
      p.set(rss::kMocs, kMocs);
      p.set(rss::kL1CacheControl, kL1WriteBack);
      p.set(rss::kShaderChannelSelectRed, kSelectRed);
      p.set(rss::kShaderChannelSelectGreen, kSelectGreen);
      p.set(rss::kShaderChannelSelectBlue, kSelectBlue);
      p.set(rss::kShaderChannelSelectAlpha, kSelectAlpha);
      if (!image) {
        p.set(rss::kSurfaceType, kSurfTypeNull);
        p.set(rss::kSurfaceFormat, kFmtB8G8R8A8Unorm);
        p.set(rss::kTileMode, kTileModeLinear);
        p.set(rss::kWidth, (draw.width ? draw.width : 1) - 1);
        p.set(rss::kHeight, (draw.height ? draw.height : 1) - 1);
        return;
      }
      const SurfaceLayout& l = image->layout_;
      p.set(rss::kSurfaceType, kSurfType2d);
      p.set(rss::kSurfaceFormat, image->surface_format_);
      p.set(rss::kTileMode, kTileModeTile4);
      p.set(rss::kSurfaceHorizontalAlignment, l.halign_code);
      p.set(rss::kSurfaceVerticalAlignment, l.valign_code);
      p.set(rss::kWidth, image->desc_.extent.width - 1);
      p.set(rss::kHeight, image->desc_.extent.height - 1);
      p.set(rss::kSurfacePitch, l.row_pitch - 1);
      p.set(rss::kMipTailStartLod, l.miptail_field);
      p.address(rss::kSurfaceBaseAddress, image->memory_.gpu, kPage);
    });
    // BINDING_TABLE_STATE: the surface state's offset from the surface-state base (bits 31:6 in place).
    uint32_t entry[1] = {};
    fine = fine && pack(ArrayView<uint32_t>(entry, 1), 1, [&](Xe2Packer& p) { p.address(ss::st_binding_table_state::kSurfaceStatePointer, offset); });
    if (!fine) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
    t[e] = entry[0];
  }
  *binding_table = table;
  return true;
}

bool IntelXe2GraphicsDevice::emit_shaders(const DrawSetup& draw, uint32_t ps_samplers) {
  const uint32_t* vt = draw.vs->metadata_.target;
  const uint32_t* ft = draw.ps->metadata_.target;
  bool ok = true;
  {
    namespace vs = pk::pkt_3dstate_vs;
    const uint32_t elements = vt[st::kVertexElements];
    ok = xe2_emit_packet(writer_, vs::kHeader, vs::kLength, [&](Xe2Packer& p, ArrayView<uint32_t> out) {
      p.address(vs::kKernelStartPointer, draw.vs->kernel_.gpu);
      p.set(vs::kDispatchGrfStartRegisterForUrbData, vt[st::kInputStart]);
      // URB read and output lengths count pairs of 16-byte slots (32 bytes).
      p.set(vs::kVertexUrbEntryReadLength, elements ? (elements + 1) / 2 : 1);
      p.set(vs::kVertexUrbEntryReadOffset, 0);
      p.flag(vs::kEnable, true);
      p.set(vs::kMaximumNumberOfThreads, kXe2GdVsThreads - 1);
      p.set(vs::kVertexUrbEntryOutputReadOffset, 1);
      p.set(vs::kVertexUrbEntryOutputLength, draw.linkage->read_length);
      p.check(set_blocks(out, ShaderState::Vs, *draw.vs));
    });
  }
  // Clip, setup, rasterisation.
  const uint32_t provoking = draw.flat_last ? 2 : 0;
  {
    namespace c = pk::pkt_3dstate_clip;
    ok = ok && xe2_emit_packet(writer_, c::kHeader, c::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.flag(c::kClipEnable, true);
      p.set(c::kApiMode, 1);   // D3D: z from 0 to w
      p.flag(c::kViewportXyClipTestEnable, true);
      p.flag(c::kGuardbandClipTestEnable, true);
      p.set(c::kTriangleStripListProvokingVertexSelect, provoking);
      p.set(c::kTriangleFanProvokingVertexSelect, draw.flat_last ? 2 : 1);
      p.set(c::kMinimumPointWidth, 1);
      p.set(c::kMaximumPointWidth, 2047);
    });
  }
  {
    namespace s = pk::pkt_3dstate_sf;
    ok = ok && xe2_emit_packet(writer_, s::kHeader, s::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.flag(s::kViewportTransformEnable, true);
      p.set(s::kDerefBlockSize, s::kDerefBlockSizePerPolyDerefMode);
      p.set(s::kPointWidth, 8);
      p.set(s::kPointWidthSource, s::kPointWidthSourceState);
      p.set(s::kTriangleStripListProvokingVertexSelect, provoking);
      p.set(s::kTriangleFanProvokingVertexSelect, draw.flat_last ? 2 : 1);
    });
  }
  {
    namespace r = pk::pkt_3dstate_raster;
    ok = ok && xe2_emit_packet(writer_, r::kHeader, r::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(r::kCullMode, draw.cull);
      p.set(r::kFrontWinding, draw.front_ccw ? 1 : 0);
      p.flag(r::kScissorRectangleEnable, true);
      p.flag(r::kViewportZNearClipTestEnable, true);
      p.flag(r::kViewportZFarClipTestEnable, true);
      p.set(r::kApiMode, kApiModeDx101);
    });
  }
  {
    namespace s = pk::pkt_3dstate_sbe;
    namespace sw = pk::pkt_3dstate_sbe_swiz;
    namespace oa = ss::st_sf_output_attribute_detail;
    const Xe2GdLinkage& l = *draw.linkage;
    ok = ok && xe2_emit_packet(writer_, s::kHeader, s::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(s::kVertexUrbEntryReadOffset, 1);
      p.set(s::kVertexUrbEntryReadLength, l.read_length);
      p.flag(s::kForceVertexUrbEntryReadOffset, true);
      p.flag(s::kForceVertexUrbEntryReadLength, true);
      p.flag(s::kAttributeSwizzleEnable, true);
      p.set(s::kNumberOfSfOutputAttributes, l.setup_inputs);
      p.set(s::kConstantInterpolationEnable, l.flat_mask);
      for (uint32_t a = 0; a < l.setup_inputs && a < 32; ++a)
        p.set(cmd::CmdField{static_cast<uint8_t>(s::kGroupDword + a / 16), static_cast<uint8_t>(2 * (a % 16)), 2},
              s::kGroupAttributeActiveComponentFormatXyzw);
    });
    ok = ok && xe2_emit_packet(writer_, sw::kHeader, sw::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      for (uint32_t a = 0; a < l.setup_inputs && a < 16; ++a) {
        uint32_t detail[1] = {};
        const bool fine = pack(ArrayView<uint32_t>(detail, 1), 1, [&](Xe2Packer& d) {
          if (l.source[a] == kNoSource) {
            d.flag(oa::kComponentOverrideX, true);
            d.flag(oa::kComponentOverrideY, true);
            d.flag(oa::kComponentOverrideZ, true);
            d.flag(oa::kComponentOverrideW, true);
            d.set(oa::kConstantSource, 0);   // (0, 0, 0, 0)
          } else {
            d.set(oa::kSourceAttribute, l.source[a]);
          }
        });
        p.check(fine);
        p.set(cmd::CmdField{static_cast<uint8_t>(sw::kGroupDword + a / 2), static_cast<uint8_t>(16 * (a % 2)), 16}, detail[0]);
      }
    });
  }
  // Pixel shader.
  {
    namespace w = pk::pkt_3dstate_wm;
    ok = ok && xe2_emit_packet(writer_, w::kHeader, w::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(w::kBarycentricInterpolationMode, ft[st::kBarycentricModes]);
    });
  }
  {
    namespace ps = pk::pkt_3dstate_ps;
    ok = ok && xe2_emit_packet(writer_, ps::kHeader, ps::kLength, [&](Xe2Packer& p, ArrayView<uint32_t> out) {
      p.flag(ps::kKernel0Enable, true);
      p.set(ps::kKernel0SimdWidth, ft[st::kDispatchSimd] == 32 ? ps::kKernel0SimdWidthSimd32 : ps::kKernel0SimdWidthSimd16);
      p.address(ps::kKernelStartPointer0, draw.ps->kernel_.gpu);
      p.set(ps::kSamplerCount, (ps_samplers + 3) / 4);
      p.set(ps::kBindingTableEntryCount, kXe2GdBindingTableEntries);
      p.set(ps::kMaximumNumberOfThreadsPerPsd, kXe2GdPsThreadsPerPsd - 1);
      p.set(ps::kDispatchGrfStartRegisterForConstantSetupData0, ft[st::kConstantStart]);
      p.check(set_blocks(out, ShaderState::Ps, *draw.ps));
    });
  }
  {
    namespace x = pk::pkt_3dstate_ps_extra;
    ok = ok && xe2_emit_packet(writer_, x::kHeader, x::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.flag(x::kPixelShaderValid, true);
      p.flag(x::kPixelShaderKillsPixel, ft[st::kKills] != 0);
      p.set(x::kPixelShaderComputedDepthMode, ft[st::kComputedDepth] ? x::kPixelShaderComputedDepthModePscdepthOn : 0);
      p.flag(x::kPixelShaderUsesSourceDepth, ft[st::kSourceDepth] != 0);
      p.flag(x::kPixelShaderUsesSourceW, ft[st::kSourceW] != 0);
      p.flag(x::kPixelShaderDoesNotWriteToRt, ft[st::kRenderTargetMask] == 0);
    });
  }
  {
    namespace pb = pk::pkt_3dstate_ps_blend;
    namespace ds = pk::pkt_3dstate_wm_depth_stencil;
    ok = ok && xe2_emit_packet(writer_, pb::kHeader, pb::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.flag(pb::kHasWriteableRt, draw.color != nullptr && draw.blend.write_mask != 0);
      p.flag(pb::kColorBufferBlendEnable, draw.blend.enable);
      p.set(pb::kSourceBlendFactor, draw.blend.enable ? kBlendSrcAlpha : kBlendOne);
      p.set(pb::kDestinationBlendFactor, draw.blend.enable ? kBlendInvSrcAlpha : kBlendZero);
      p.set(pb::kSourceAlphaBlendFactor, kBlendOne);
      p.set(pb::kDestinationAlphaBlendFactor, draw.blend.enable ? kBlendInvSrcAlpha : kBlendZero);
    });
    ok = ok && xe2_emit_packet(writer_, ds::kHeader, ds::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.flag(ds::kDepthTestEnable, draw.depth && draw.depth_test);
      p.flag(ds::kDepthBufferWriteEnable, draw.depth && draw.depth_write);
      p.set(ds::kDepthTestFunction, draw.depth_func);
    });
  }
  if (!ok) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  return true;
}

bool IntelXe2GraphicsDevice::emit_vertex_fetch(const DrawSetup& draw) {
  const uint32_t* vt = draw.vs->metadata_.target;
  bool ok = true;
  {
    namespace t = pk::pkt_3dstate_vf_topology;
    ok = xe2_emit_packet(writer_, t::kHeader, t::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(t::kPrimitiveTopologyType, draw.topology);
    });
  }
  {
    // One VERTEX_BUFFER_STATE (4 dwords) after the header.
    namespace vb = pk::pkt_3dstate_vertex_buffers;
    namespace vs = ss::st_vertex_buffer_state;
    ok = ok && xe2_emit_packet(writer_, vb::kDw0 | (1 + vs::kLength - 2), 1 + vs::kLength, [&](Xe2Packer& p, ArrayView<uint32_t> out) {
      Xe2Packer b(out, 1);
      b.set(vs::kVertexBufferIndex, 0);
      b.set(vs::kMocs, kMocs);
      b.flag(vs::kAddressModifyEnable, true);
      if (draw.vb_address == 0) {
        b.flag(vs::kNullVertexBuffer, true);
      } else {
        b.set(vs::kBufferPitch, draw.stride);
        b.address(vs::kBufferStartingAddress, draw.vb_address);
        b.set(vs::kBufferSize, draw.vb_size);
      }
      p.check(b.ok());
    });
  }
  {
    // The elements (2 dwords each); a program without inputs still gets one (0, 0, 0, 1) element: the fetch needs one.
    namespace ve = pk::pkt_3dstate_vertex_elements;
    namespace es = ss::st_vertex_element_state;
    const uint32_t n = draw.element_count ? draw.element_count : 1;
    ok = ok && xe2_emit_packet(writer_, ve::kDw0 | (1 + 2 * n - 2), 1 + 2 * n, [&](Xe2Packer& p, ArrayView<uint32_t> out) {
      for (uint32_t i = 0; i < n; ++i) {
        const Xe2GdElement el = i < draw.element_count ? draw.elements[i] : Xe2GdElement{};
        Xe2Packer e(out, 1 + 2 * i);
        e.flag(es::kValid, true);
        e.set(es::kVertexBufferIndex, 0);
        e.set(es::kSourceElementFormat, el.components ? el.format : kFmtR32G32B32A32Float);
        e.set(es::kSourceElementOffset, el.offset);
        const uint32_t c = el.components;
        e.set(es::kComponent0Control, c >= 1 ? kComponentStoreSrc : kComponentStore0);
        e.set(es::kComponent1Control, c >= 2 ? kComponentStoreSrc : kComponentStore0);
        e.set(es::kComponent2Control, c >= 3 ? kComponentStoreSrc : kComponentStore0);
        e.set(es::kComponent3Control, c >= 4 ? kComponentStoreSrc : kComponentStore1Fp);
        p.check(e.ok());
      }
      (void)kComponentNoStore;
    });
  }
  {
    namespace sg = pk::pkt_3dstate_vf_sgvs;
    ok = ok && xe2_emit_packet(writer_, sg::kHeader, sg::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      if (vt[st::kSgvElement] == st::kNone) return;
      if (vt[st::kVertexIdComponent] != st::kNone) {
        p.flag(sg::kVertexidEnable, true);
        p.set(sg::kVertexidElementOffset, vt[st::kSgvElement]);
        p.set(sg::kVertexidComponentNumber, vt[st::kVertexIdComponent]);
      }
      if (vt[st::kInstanceIdComponent] != st::kNone) {
        p.flag(sg::kInstanceidEnable, true);
        p.set(sg::kInstanceidElementOffset, vt[st::kSgvElement]);
        p.set(sg::kInstanceidComponentNumber, vt[st::kInstanceIdComponent]);
      }
    });
  }
  {
    namespace vi = pk::pkt_3dstate_vf_instancing;
    const uint32_t n = draw.element_count ? draw.element_count : 1;
    for (uint32_t i = 0; i < n; ++i)
      ok = ok && xe2_emit_packet(writer_, vi::kHeader, vi::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
        p.set(vi::kVertexElementIndex, i);
      });
  }
  if (draw.indexed) {
    namespace ib = pk::pkt_3dstate_index_buffer;
    ok = ok && xe2_emit_packet(writer_, ib::kHeader, ib::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(ib::kMocs, kMocs);
      p.set(ib::kIndexFormat, draw.index_format);
      p.flag(ib::kL3BypassDisable, true);
      p.address(ib::kBufferStartingAddress, draw.ib_address);
      p.set(ib::kBufferSize, draw.ib_size);
    });
  }
  if (!ok) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  return true;
}

bool IntelXe2GraphicsDevice::emit_draw(const DrawSetup& draw) {
  if (!room_for_draw()) [[unlikely]] return false;
  const uint32_t* vt = draw.vs->metadata_.target;
  const uint32_t* ft = draw.ps->metadata_.target;
  uint64_t table = 0;
  if (!emit_surfaces(draw, &table) || !emit_depth_buffer(draw.depth)) [[unlikely]] return false;

  // Dynamic state.
  namespace vp = ss::st_sf_clip_viewport;
  namespace cv = ss::st_cc_viewport;
  namespace sc = ss::st_scissor_rect;
  uint64_t vpo = 0, ccv = 0, sco = 0, bl = 0, smp = 0, cst = 0;
  if (!heap_alloc(vp::kLength * 4, 64, &vpo) || !heap_alloc(cv::kLength * 4, 32, &ccv) || !heap_alloc(sc::kLength * 4, 32, &sco) ||
      !heap_alloc(12, 64, &bl) || !heap_alloc(kXe2GdTextureUnits * 16, 32, &smp) || !heap_alloc(kXe2GdPushConstantBytes, 64, &cst)) [[unlikely]]
    return false;
  const graphics::Viewport& v = draw.viewport;
  if (!finite(v.x) || !finite(v.y) || !finite(v.width) || !finite(v.height) || !finite(v.min_depth) || !finite(v.max_depth) ||
      !(v.width > 0) || !(v.height > 0)) [[unlikely]]
    return fail(Xe2GdFailure::StateRefused);
  const float half_w = v.width * 0.5f, half_h = v.height * 0.5f;
  bool fine = pack(heap_dwords(vpo, vp::kLength), vp::kLength, [&](Xe2Packer& p) {
    p.set(vp::kViewportMatrixElementM00, f32_bits(half_w));
    p.set(vp::kViewportMatrixElementM11, f32_bits(half_h));
    p.set(vp::kViewportMatrixElementM22, f32_bits(v.max_depth - v.min_depth));
    p.set(vp::kViewportMatrixElementM30, f32_bits(v.x + half_w));
    p.set(vp::kViewportMatrixElementM31, f32_bits(v.y + half_h));
    p.set(vp::kViewportMatrixElementM32, f32_bits(v.min_depth));
    p.set(vp::kXMinClipGuardband, kF32MinusOne);
    p.set(vp::kXMaxClipGuardband, kF32One);
    p.set(vp::kYMinClipGuardband, kF32MinusOne);
    p.set(vp::kYMaxClipGuardband, kF32One);
    p.set(vp::kXMinViewport, f32_bits(v.x));
    p.set(vp::kXMaxViewport, f32_bits(v.x + v.width - 1.0f));
    p.set(vp::kYMinViewport, f32_bits(v.y));
    p.set(vp::kYMaxViewport, f32_bits(v.y + v.height - 1.0f));
  });
  const float zmin = v.min_depth < v.max_depth ? v.min_depth : v.max_depth, zmax = v.min_depth < v.max_depth ? v.max_depth : v.min_depth;
  fine = fine && pack(heap_dwords(ccv, cv::kLength), cv::kLength, [&](Xe2Packer& p) {
    p.set(cv::kMinimumDepth, f32_bits(zmin));
    p.set(cv::kMaximumDepth, f32_bits(zmax));
  });
  // SCISSOR_RECT holds inclusive maxima; an empty rectangle is min 1 > max 0.
  const bool empty = draw.scissor[2] <= draw.scissor[0] || draw.scissor[3] <= draw.scissor[1];
  fine = fine && pack(heap_dwords(sco, sc::kLength), sc::kLength, [&](Xe2Packer& p) {
    p.set(sc::kScissorRectangleXMin, empty ? 1 : draw.scissor[0]);
    p.set(sc::kScissorRectangleYMin, empty ? 1 : draw.scissor[1]);
    p.set(sc::kScissorRectangleXMax, empty ? 0 : draw.scissor[2] - 1);
    p.set(sc::kScissorRectangleYMax, empty ? 0 : draw.scissor[3] - 1);
  });
  {
    // BLEND_STATE (1 dword) and its one entry (2 dwords).
    ArrayView<uint32_t> b = heap_dwords(bl, 3);
    BlendStateEntry e;
    e.blend = draw.blend.enable;
    e.source_factor = static_cast<uint8_t>(draw.blend.enable ? kBlendSrcAlpha : kBlendOne);
    e.destination_factor = static_cast<uint8_t>(draw.blend.enable ? kBlendInvSrcAlpha : kBlendZero);
    e.source_alpha_factor = static_cast<uint8_t>(kBlendOne);
    e.destination_alpha_factor = static_cast<uint8_t>(draw.blend.enable ? kBlendInvSrcAlpha : kBlendZero);
    e.write_disable_red = !(draw.blend.write_mask & 1);
    e.write_disable_green = !(draw.blend.write_mask & 2);
    e.write_disable_blue = !(draw.blend.write_mask & 4);
    e.write_disable_alpha = !(draw.blend.write_mask & 8);
    e.pre_blend_clamp = e.post_blend_clamp = true;
    ArrayView<uint32_t> entry;
    fine = fine && b.size() == 3 && b.try_subview(1, 2, &entry) && blend_state_entry(entry, generation_, e);
    if (b.size() == 3) b[0] = 0;
  }
  if (!fine) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  for (uint32_t u = 0; u < draw.texture_count; ++u) {
    const graphics::SamplerDesc& d = *draw.samplers[u];
    const auto mode = [](graphics::AddressMode m, uint8_t* out) {
      // Texture Coordinate Mode: 0 wrap, 1 mirror, 2 clamp (to the edge).
      switch (m) {
        case graphics::AddressMode::Repeat: *out = 0; return true;
        case graphics::AddressMode::MirrorRepeat: *out = 1; return true;
        case graphics::AddressMode::ClampToEdge: *out = 2; return true;
        default: return false;   // border colours and mirror-once: kFeatureAddressModes, not offered
      }
    };
    SamplerState s;
    s.min_filter = s.mag_filter = d.filter == graphics::Filter::Linear ? 1 : 0;
    s.mip_filter = d.mip_filter == graphics::MipFilter::Linear ? 3 : d.mip_filter == graphics::MipFilter::Nearest ? 1 : 0;
    const float lo = d.min_lod < 0 ? 0 : d.min_lod > 14 ? 14 : d.min_lod, hi = d.max_lod < 0 ? 0 : d.max_lod > 14 ? 14 : d.max_lod;
    const float bias = d.lod_bias < -16 ? -16 : d.lod_bias > 15.99f ? 15.99f : d.lod_bias;
    if (!finite(d.min_lod) || !finite(d.max_lod) || !finite(d.lod_bias) || d.compare != graphics::CompareOp::Never) [[unlikely]]
      return fail(Xe2GdFailure::TextureRefused);
    s.min_lod = static_cast<uint32_t>(lo * 256.0f);
    s.max_lod = static_cast<uint32_t>(hi * 256.0f);
    s.lod_bias = static_cast<int32_t>(bias * 256.0f);
    s.address_mode[2] = 2;
    if (!mode(d.address_u, &s.address_mode[0]) || !mode(d.address_v, &s.address_mode[1]) ||
        !sampler_state(heap_dwords(smp + 16 * u, 4), generation_, s)) [[unlikely]]
      return fail(Xe2GdFailure::TextureRefused);
  }
  ByteView constants;
  if (!heap_.view(cst, kXe2GdPushConstantBytes, &constants)) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  constants.fill(0);
  const uint64_t pushed = draw.constants.size() < kXe2GdPushConstantBytes ? draw.constants.size() : kXe2GdPushConstantBytes;
  if (pushed && !constants.first(pushed).copy_from(draw.constants.first(pushed))) [[unlikely]] return fail(Xe2GdFailure::StateRefused);

  bool ok = true;
  // Push constants: one buffer per stage from the heap (constant-buffer addresses are absolute, 11.2 step 5). The read length counts
  // 32-byte units (the 3DSTATE_CONSTANT_ALL_DATA layout is Gen12's): two per 64-byte register.
  {
    namespace ca = pk::pkt_3dstate_constant_all;
    namespace cd = ss::st_3dstate_constant_all_data;
    const auto constant_all = [&](uint32_t stage_bit, uint32_t registers) {
      const uint32_t n = registers ? 1 : 0;
      return xe2_emit_packet(writer_, ca::kDw0 | (2 * n), 2 + 2 * n, [&](Xe2Packer& p, ArrayView<uint32_t> out) {
        p.set(ca::kShaderUpdateEnable, stage_bit);
        p.set(ca::kMocs, kMocs);
        p.set(ca::kPointerBufferMask, n);
        if (!n) return;
        Xe2Packer b(out, 2);
        b.set(cd::kConstantBufferReadLength, registers * 2);
        b.address(cd::kPointerToConstantBuffer, heap_.gpu + cst);
        p.check(b.ok());
      });
    };
    ok = constant_all(1u << 0, vt[st::kConstantRegisters]) && constant_all(1u << 4, ft[st::kConstantRegisters]);
  }
  {
    namespace a = pk::pkt_3dstate_viewport_state_pointers_sf_clip;
    namespace b = pk::pkt_3dstate_viewport_state_pointers_cc;
    namespace c = pk::pkt_3dstate_scissor_state_pointers;
    namespace d = pk::pkt_3dstate_blend_state_pointers;
    namespace e = pk::pkt_3dstate_binding_table_pointers_ps;
    namespace f = pk::pkt_3dstate_sampler_state_pointers_ps;
    ok = ok && xe2_emit_packet(writer_, a::kHeader, a::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) { p.address(a::kSfClipViewportPointer, vpo); });
    ok = ok && xe2_emit_packet(writer_, b::kHeader, b::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) { p.address(b::kCcViewportPointer, ccv); });
    ok = ok && xe2_emit_packet(writer_, c::kHeader, c::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) { p.address(c::kScissorRectPointer, sco); });
    ok = ok && xe2_emit_packet(writer_, d::kHeader, d::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.address(d::kBlendStatePointer, bl);
      p.flag(d::kBlendStatePointerValid, true);
    });
    ok = ok && xe2_emit_packet(writer_, e::kHeader, e::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) { p.address(e::kPointerToPsBindingTable, table); });
    ok = ok && xe2_emit_packet(writer_, f::kHeader, f::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) { p.address(f::kPointerToPsSamplerState, smp); });
  }
  if (!ok) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  if (!emit_shaders(draw, draw.texture_count) || !emit_vertex_fetch(draw)) [[unlikely]] return false;
  {
    namespace pr = pk::pkt_3dprimitive;
    ok = xe2_emit_packet(writer_, pr::kHeader, pr::kLength, [&](Xe2Packer& p, ArrayView<uint32_t>) {
      p.set(pr::kPrimitiveTopologyType, draw.topology);
      p.flag(pr::kVertexAccessType, draw.indexed);
      p.set(pr::kVertexCountPerInstance, draw.count);
      p.set(pr::kStartVertexLocation, draw.first);
      p.set(pr::kInstanceCount, draw.instances);
      p.set(pr::kStartInstanceLocation, draw.first_instance);
      p.set(pr::kBaseVertexLocation, static_cast<uint32_t>(draw.base_vertex));
    });
  }
  if (!ok) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  return true;
}

// The flushes at the end of a pass: render target and depth caches to memory, the texture cache invalidated, so that a later pass may
// sample what this one drew.
bool IntelXe2GraphicsDevice::emit_pass_end() {
  if (!batch_open_) return true;
  PipeControl pc;
  pc.dw1_flags = PipeControlBits::kRenderTargetCacheFlush | PipeControlBits::kDepthCacheFlush | PipeControlBits::kDepthStall |
                 PipeControlBits::kCsStall | PipeControlBits::kTextureCacheInvalidate | PipeControlBits::kStateCacheInvalidate;
  if (!pipe_control(writer_, pc)) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  return true;
}

bool IntelXe2GraphicsDevice::emit_clear(const PassState& pass) {
  const bool color = pass.begin.clear_color && pass.color;
  const bool depth = pass.begin.clear_depth && pass.depth;
  if (!color && !depth) return true;
  if (!room_for_draw()) [[unlikely]] return false;
  // Three vertices of a RECTLIST covering the target (v0 lower right, v1 lower left, v2 upper left), at the clear depth.
  uint64_t vb = 0;
  if (!heap_alloc(48, 64, &vb)) [[unlikely]] return false;
  ArrayView<uint32_t> v = heap_dwords(vb, 12);
  if (v.size() != 12) [[unlikely]] return fail(Xe2GdFailure::StateRefused);
  const uint32_t z = depth ? f32_bits(pass.begin.clear_depth_value) : 0;
  put_vertex(v, 0, kF32One, kF32One, z);
  put_vertex(v, 4, kF32MinusOne, kF32One, z);
  put_vertex(v, 8, kF32MinusOne, kF32MinusOne, z);
  DrawSetup d;
  d.vs = clear_vs_;
  d.ps = clear_ps_;
  d.linkage = &kNoLinkage;
  d.elements = &kPosition;
  d.element_count = clear_vs_->metadata_.target[st::kVertexElements] ? 1 : 0;
  d.stride = 16;
  d.vb_address = heap_.gpu + vb;
  d.vb_size = 48;
  d.topology = kTopoRectList;
  d.count = 3;
  d.depth_test = depth;
  d.depth_write = depth;
  d.depth_func = kCompareAlways;
  d.blend.write_mask = color ? 0xF : 0;
  const uint32_t rgba[4] = {f32_bits(pass.begin.clear_color_value.x), f32_bits(pass.begin.clear_color_value.y),
                            f32_bits(pass.begin.clear_color_value.z), f32_bits(pass.begin.clear_color_value.w)};
  d.constants = words_as_bytes(ArrayView<const uint32_t>(rgba, 4));
  d.color = pass.color;
  d.depth = pass.depth;
  d.width = pass.width;
  d.height = pass.height;
  d.viewport = graphics::Viewport{0, 0, static_cast<float>(pass.width), static_cast<float>(pass.height), 0, 1};
  d.scissor[2] = pass.width;
  d.scissor[3] = pass.height;
  return emit_draw(d);
}

// --- replay --------------------------------------------------------------------------------------------------------------------------

bool IntelXe2GraphicsDevice::run_commands(const IntelXe2GdCommands& commands) {
  const ConstByteView all_constants = commands.constants();
  PassState pass;
  bool in_pass = false;
  const IntelXe2GdPipeline* pipeline = nullptr;
  IntelXe2GdBuffer* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0;
  IntelXe2GdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  IntelXe2GdImage* textures[kXe2GdTextureUnits] = {};
  graphics::SamplerDesc samplers[kXe2GdTextureUnits];
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  bool viewport_set = false, scissor_set = false;
  bool triangles = true;

  for (const graphics::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: {
        if (in_pass) [[unlikely]] return fail(Xe2GdFailure::BadPass);
        pass = PassState{};
        pass.begin = c.pass;
        IntelXe2GdImage* color = static_cast<IntelXe2GdImage*>(c.pass.color);
        IntelXe2GdImage* depth = static_cast<IntelXe2GdImage*>(c.pass.depth);
        if ((color && !images_.contains(color)) || (depth && !images_.contains(depth)) || (!color && !depth)) [[unlikely]]
          return fail(Xe2GdFailure::BadPass);
        if (c.pass.color_target_count > 1) [[unlikely]] return fail(Xe2GdFailure::Unsupported);
        for (graphics::IImage* extra : c.pass.extra_colors)
          if (extra) [[unlikely]] return fail(Xe2GdFailure::Unsupported);
        if (color && (color->desc_.format == graphics::Format::D32Float || !(color->desc_.usage & graphics::kImageColorAttachment))) [[unlikely]]
          return fail(Xe2GdFailure::BadPass);
        if (depth && depth->desc_.format != graphics::Format::D32Float) [[unlikely]] return fail(Xe2GdFailure::BadPass);
        if (color && depth &&
            (color->desc_.extent.width != depth->desc_.extent.width || color->desc_.extent.height != depth->desc_.extent.height)) [[unlikely]]
          return fail(Xe2GdFailure::BadPass);
        pass.color = color;
        pass.depth = depth;
        pass.width = color ? color->desc_.extent.width : depth->desc_.extent.width;
        pass.height = color ? color->desc_.extent.height : depth->desc_.extent.height;
        in_pass = true;
        viewport_set = scissor_set = false;
        if (!open_batch() || !emit_clear(pass)) [[unlikely]] return false;
        break;
      }
      case RecordedCommandType::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(Xe2GdFailure::BadPass);
        in_pass = false;
        if (!emit_pass_end()) [[unlikely]] return false;
        break;
      case RecordedCommandType::BindPipeline: {
        const IntelXe2GdPipeline* p = static_cast<const IntelXe2GdPipeline*>(c.pipeline);
        if (p && !pipelines_.contains(p)) [[unlikely]] return fail(Xe2GdFailure::BadDraw);
        pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelXe2GdBuffer* b = static_cast<IntelXe2GdBuffer*>(c.buffer);
        if (c.unit != 0) [[unlikely]] return fail(Xe2GdFailure::Unsupported);
        if (b && !buffers_.contains(b)) [[unlikely]] return fail(Xe2GdFailure::BadDraw);
        vertex_buffer = b;
        vertex_offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelXe2GdBuffer* b = static_cast<IntelXe2GdBuffer*>(c.buffer);
        if (b && !buffers_.contains(b)) [[unlikely]] return fail(Xe2GdFailure::BadDraw);
        index_buffer = b;
        index_offset = c.offset;
        index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants:
        if (!all_constants.try_subview(c.constants_offset, c.constants_size, &constants)) [[unlikely]] return fail(Xe2GdFailure::NotRecorded);
        break;
      case RecordedCommandType::BindTexture: {
        IntelXe2GdImage* image = static_cast<IntelXe2GdImage*>(c.image);
        if (c.unit >= kXe2GdTextureUnits) [[unlikely]] return fail(Xe2GdFailure::TextureRefused);
        if (image && (!images_.contains(image) || !(image->desc_.usage & graphics::kImageSampled))) [[unlikely]]
          return fail(Xe2GdFailure::TextureRefused);
        textures[c.unit] = image;
        samplers[c.unit] = c.sampler;
        break;
      }
      case RecordedCommandType::SetViewport:
        viewport = c.viewport;
        viewport_set = true;
        break;
      case RecordedCommandType::SetScissor:
        scissor = c.scissor;
        scissor_set = true;
        break;
      case RecordedCommandType::SetTopology:
        triangles = c.topology == graphics::PrimitiveTopology::TriangleList;   // lines and points: kFeatureLines, not offered
        break;
      case RecordedCommandType::Draw:
      case RecordedCommandType::DrawIndexed: {
        const bool indexed = c.type == RecordedCommandType::DrawIndexed;
        if (!in_pass) [[unlikely]] return fail(Xe2GdFailure::BadPass);
        if (!pipeline) [[unlikely]] return fail(Xe2GdFailure::BadDraw);
        if (!triangles) [[unlikely]] return fail(Xe2GdFailure::Unsupported);
        if (c.count == 0 || c.instance_count == 0) break;
        DrawSetup d;
        d.vs = pipeline->vs_;
        d.ps = pipeline->ps_;
        d.linkage = &pipeline->linkage_;
        d.elements = pipeline->elements_;
        d.element_count = pipeline->element_count_;
        d.stride = pipeline->stride_;
        bool fetches = false;
        for (uint32_t i = 0; i < d.element_count; ++i) fetches = fetches || d.elements[i].components != 0;
        if (fetches) {
          if (!vertex_buffer || vertex_offset >= vertex_buffer->size_) [[unlikely]] return fail(Xe2GdFailure::BadDraw);
          d.vb_address = vertex_buffer->memory_.gpu + vertex_offset;
          d.vb_size = vertex_buffer->size_ - vertex_offset;
          d.vb_size = d.vb_size > 0xFFFFFFFFu ? 0xFFFFFFFFu : d.vb_size;
        }
        d.indexed = indexed;
        if (indexed) {
          const uint32_t bytes = index_type == graphics::IndexType::Uint32 ? 4 : 2;
          if (!index_buffer || index_offset >= index_buffer->size_ || (index_offset % bytes) != 0) [[unlikely]] return fail(Xe2GdFailure::BadDraw);
          d.ib_address = index_buffer->memory_.gpu + index_offset;
          d.ib_size = index_buffer->size_ - index_offset;
          d.ib_size = d.ib_size > 0xFFFFFFFFu ? 0xFFFFFFFFu : d.ib_size;
          d.index_format = bytes == 4 ? kIndexDword : kIndexWord;
          d.base_vertex = c.vertex_offset;
        }
        d.count = c.count;
        d.first = c.first;
        d.instances = c.instance_count;
        d.first_instance = c.first_instance;
        d.cull = pipeline->cull_ == graphics::CullMode::Back ? kCullBack : pipeline->cull_ == graphics::CullMode::Front ? kCullFront : kCullNone;
        (void)kCullBoth;
        d.front_ccw = pipeline->front_ == graphics::FrontFace::CounterClockwise;
        d.depth_test = pipeline->depth_test_;
        d.depth_write = pipeline->depth_write_;
        d.depth_func = d.depth_test ? kCompareLequal : kCompareAlways;
        d.blend = pipeline->blend_;
        d.constants = constants;
        d.color = pass.color;
        d.depth = pass.depth;
        d.width = pass.width;
        d.height = pass.height;
        d.texture_count = pipeline->texture_count_;
        for (uint32_t u = 0; u < d.texture_count; ++u) {
          IntelXe2GdImage* t = textures[u];
          if (!t || t == pass.color || t == pass.depth) [[unlikely]] return fail(Xe2GdFailure::TextureRefused);
          d.textures[u] = t;
          d.samplers[u] = &samplers[u];
        }
        d.viewport = viewport_set ? viewport : graphics::Viewport{0, 0, static_cast<float>(pass.width), static_cast<float>(pass.height), 0, 1};
        // The scissor rectangle, inside the target.
        int64_t x0 = 0, y0 = 0, x1 = pass.width, y1 = pass.height;
        if (scissor_set) {
          x0 = scissor.x > 0 ? scissor.x : 0;
          y0 = scissor.y > 0 ? scissor.y : 0;
          const int64_t ex = int64_t{scissor.x} + scissor.width, ey = int64_t{scissor.y} + scissor.height;
          x1 = ex < x1 ? ex : x1;
          y1 = ey < y1 ? ey : y1;
          x1 = x1 < x0 ? x0 : x1;
          y1 = y1 < y0 ? y0 : y1;
        }
        d.scissor[0] = static_cast<uint32_t>(x0), d.scissor[1] = static_cast<uint32_t>(y0);
        d.scissor[2] = static_cast<uint32_t>(x1), d.scissor[3] = static_cast<uint32_t>(y1);
        d.flat_last = pipeline->last_vertex_flat_;
        if (!emit_draw(d)) [[unlikely]] return false;
        break;
      }
      case RecordedCommandType::Dispatch:
      case RecordedCommandType::BindComputePipeline:
      case RecordedCommandType::Resolve:
      case RecordedCommandType::CopyImage:
      case RecordedCommandType::CopySamples:
      case RecordedCommandType::BindStreamOutput:
      case RecordedCommandType::BindStorageBuffer:
      case RecordedCommandType::BindStorageImage:
      case RecordedCommandType::BindStorageTexelBuffer:
      case RecordedCommandType::BeginQuery:
      case RecordedCommandType::EndQuery:
        // Operations of features the device does not offer would leave results that never came: refused, not skipped.
        return fail(Xe2GdFailure::Unsupported);
      default:
        // The state of features the device does not offer (depth bounds, sample positions, shading rate ...) is ignored, as the
        // interface asks of a device without the feature.
        break;
    }
  }
  if (in_pass) [[unlikely]] return fail(Xe2GdFailure::BadPass);
  return true;
}

bool IntelXe2GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = Xe2GdFailure::None;
  failure_line_ = 0;
  IntelXe2GdCommands* c = static_cast<IntelXe2GdCommands*>(commands);
  if (!ready_ || !commands || !recorders_.contains(c) || !c->end()) [[unlikely]] return fail(Xe2GdFailure::NotRecorded);
  const bool ok = run_commands(*c) && flush_batch();
  if (!ok) [[unlikely]] {
    // The batch being written is dropped; what ran before it stays done.
    batch_open_ = false;
    return false;
  }
  return true;
}

}  // namespace hardware::intel_xe2

#endif  // INTEL_XE2_3D_DEVICE
