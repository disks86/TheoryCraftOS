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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsDevice.hpp"

#if defined(INTEL_XELP_3D_DEVICE)

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurface.hpp"

namespace hardware::intel_xelp {

using graphics::RecordedCommandType;
using intel_mem::MemStatus;
using namespace xcmd;
namespace st = intel_eu::shader_target;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kNoSource = 0xFFFF;
constexpr uint32_t kCullNone = 1, kCullFront = 2, kCullBack = 3;
constexpr uint32_t kResolveFull = 3;
constexpr uint32_t kDepthFormatD32Float = 1, kSurfType2d = 1, kSurfTypeNull = 7;
constexpr uint32_t kIndexWord = 1, kIndexDword = 2;
constexpr uint32_t kScratchThreadsPerEu = 8;   // FFTIDs are counted as if every EU had 8 threads (Gen11IceLake.md, as on Gen11)

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

const char* const kClearVertexText = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
const char* const kClearFragmentText = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

intel_eu::Platform eu_platform(Subplatform s) {
  switch (s) {
    case Subplatform::TigerLake: return intel_eu::Platform::TigerLake;
    case Subplatform::RocketLake: return intel_eu::Platform::RocketLake;
    case Subplatform::Dg1: return intel_eu::Platform::Dg1;
    case Subplatform::AlderLakeS:
    case Subplatform::AlderLakeP:
    case Subplatform::AlderLakeN: return intel_eu::Platform::AlderLake;
    default: return intel_eu::Platform::RaptorLake;
  }
}

intel_eu::DeviceTraits eu_traits(const XeLpIdentity& identity) {
  const Optional<intel_eu::DeviceTraits> t = intel_eu::platform_device_traits(eu_platform(identity.subplatform));
  return t ? *t : intel_eu::default_device_traits(intel_eu::Generation::Gen12);
}

uint32_t color_surface_format(graphics::Format f) {
  return f == graphics::Format::R8G8B8A8Unorm ? pkt::surface_format::kR8G8B8A8UNORM : pkt::surface_format::kB8G8R8A8UNORM;
}

// The clear and resolve rectangles: no varyings, one float4 position element.
constexpr XeLpGdLinkage kNoLinkage{};
constexpr XeLpGdElement kPosition{pkt::surface_format::kR32G32B32A32FLOAT, 0, 4};

// A float4 vertex of a clear or resolve rectangle (clip space).
void put_vertex(ArrayView<uint32_t> out, uint32_t at, uint32_t x, uint32_t y, uint32_t z) {
  out[at] = x;
  out[at + 1] = y;
  out[at + 2] = z;
  out[at + 3] = kF32One;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",           "not recorded",  "bad pass",      "bad draw",    "texture refused",
                                           "state refused",  "unsupported",   "out of memory", "batch failed"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

// ------------------------------------------------------------------------------------------------------------------------------------
// The state of one draw, as the replay or the clear and resolve paths assemble it.

struct IntelXeLpGraphicsDevice::DrawSetup {
  const IntelXeLpGdShader* vs = nullptr;
  const IntelXeLpGdShader* ps = nullptr;
  const XeLpGdLinkage* linkage = nullptr;
  const XeLpGdElement* elements = nullptr;
  uint32_t element_count = 0;
  uint32_t stride = 0;
  uint64_t vb_address = 0, vb_size = 0;   // vb_address 0: a null vertex buffer
  bool indexed = false;
  uint64_t ib_address = 0, ib_size = 0;
  uint32_t index_format = kIndexWord;
  uint32_t topology = pkt::enum_3d_prim_topo_type::kTRILIST;
  uint32_t count = 0, first = 0, instances = 1, first_instance = 0;
  int32_t base_vertex = 0;
  uint32_t cull = kCullNone;
  bool front_ccw = true;
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = pkt::enum_3d_compare_function::kALWAYS;
  XeLpBlend blend;
  ConstByteView constants;
  IntelXeLpGdImage* color = nullptr;
  IntelXeLpGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;   // the target's extent
  IntelXeLpGdImage* textures[kGdTextureUnits] = {};
  const graphics::SamplerDesc* samplers[kGdTextureUnits] = {};
  uint32_t texture_count = 0;
  graphics::Viewport viewport;
  uint32_t scissor[4] = {};   // x0, y0, x1, y1
  uint32_t resolve_type = 0;
  bool flat_last = false;
  uint64_t scratch = 0;
  uint32_t scratch_code = 0;
};

struct IntelXeLpGraphicsDevice::PassState {
  graphics::RenderPassBegin begin;
  IntelXeLpGdImage* color = nullptr;
  IntelXeLpGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
};

// ------------------------------------------------------------------------------------------------------------------------------------

IntelXeLpGraphicsDevice::IntelXeLpGraphicsDevice(allocators::IAllocator& allocator, XeLpRenderQueue& queue)
    : allocator_(allocator),
      queue_(queue),
      backend_(allocator, eu_traits(queue.identity())),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recorders_(allocator),
      batch_(allocator),
      written_(allocator) {}

IntelXeLpGraphicsDevice::~IntelXeLpGraphicsDevice() {
  // Everything mapped goes back to the queue before the objects go (the aux entries first).
  ObjectCursor cursor;
  if (images_.first(&cursor)) {
    do {
      IntelXeLpGdImage* image = images_.element(cursor);
      if (image->ccs_ && aux_) (void)aux_->unmap(image->memory_.gpu, image->main_bytes_);
      queue_.release(image->memory_);
    } while (images_.next(&cursor));
  }
  if (buffers_.first(&cursor)) {
    do queue_.release(buffers_.element(cursor)->memory_);
    while (buffers_.next(&cursor));
  }
  if (modules_.first(&cursor)) {
    do queue_.release(modules_.element(cursor)->kernel_);
    while (modules_.next(&cursor));
  }
  if (pipelines_.first(&cursor)) {
    do queue_.release(pipelines_.element(cursor)->scratch_);
    while (pipelines_.next(&cursor));
  }
  queue_.release(heap_);
  queue_.release(scratch_);
  aux_.reset();   // gives its table blocks back through the queue
}

MemStatus IntelXeLpGraphicsDevice::initialize() {
  if (ready_) return MemStatus::Ok;
  if (!intel_eu::shader_backend_supports(intel_eu::Generation::Gen12, gpu::ShaderBackendStage::Fragment)) [[unlikely]] return MemStatus::NotReady;
  const XeLpFeatures& f = queue_.features();
  const XeLpMocsUsage usage = mocs_usage(f.mocs);
  mocs_internal_ = mocs_field(usage.internal);
  mocs_data_ = mocs_field(usage.data_port);
  color_aux_ = color_ccs_usage(queue_.identity());
  MemStatus status = pixel_hash(queue_.topology(), &hash_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  // The URB split for the device's VUE (11.2): every VS entry holds kGdVueSlots 16-byte slots, in 64-byte rows.
  XeLpL3Config l3;
  if (!l3_config(f, 0, &l3)) [[unlikely]] return MemStatus::Invalid;
  XeLpUrbRequest request;
  request.entry_rows[0] = (kGdVueSlots * 16 + 63) / 64;
  status = urb_layout(urb_bytes(f, l3), request, &urb_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (!batch_.resize(queue_.max_batch_dwords())) [[unlikely]] return MemStatus::OutOfMemory;
  status = queue_.allocate(kGdHeapBytes, kPage, &heap_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = queue_.allocate(kPage, kPage, &scratch_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  aux_ = UniquePointer<XeLpAuxTable>::make(allocator_, allocator_, queue_);
  if (!aux_) [[unlikely]] return MemStatus::OutOfMemory;
  status = aux_->initialize();
  if (status != MemStatus::Ok) [[unlikely]] return status;
  clear_vs_ = compile(graphics::ShaderStage::Vertex, kClearVertexText, false);
  clear_ps_ = compile(graphics::ShaderStage::Fragment, kClearFragmentText, false);
  if (!clear_vs_ || !clear_ps_) [[unlikely]] return MemStatus::OutOfMemory;
  ready_ = true;
  return MemStatus::Ok;
}

graphics::DeviceInfo IntelXeLpGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Intel Xe-LP (Gen12)";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.vertex_buffers = 1;
  return d;
}

// --- buffers -------------------------------------------------------------------------------------------------------------------------

graphics::IBuffer* IntelXeLpGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  if (!ready_ || size == 0 || size > (uint64_t{1} << 32)) [[unlikely]] return nullptr;
  IntelXeLpGdBuffer* b = buffers_.emplace(size, usage);
  if (!b) [[unlikely]] return nullptr;
  if (queue_.allocate(size, kPage, &b->memory_) != MemStatus::Ok) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void IntelXeLpGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  IntelXeLpGdBuffer* b = static_cast<IntelXeLpGdBuffer*>(buffer);
  if (!buffer || !buffers_.contains(b)) return;
  queue_.release(b->memory_);
  (void)buffers_.erase(b);
}

// --- images --------------------------------------------------------------------------------------------------------------------------

graphics::IImage* IntelXeLpGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  using graphics::Format;
  if (!ready_) [[unlikely]] return nullptr;
  const bool color = desc.format == Format::B8G8R8A8Unorm || desc.format == Format::R8G8B8A8Unorm;
  const bool depth = desc.format == Format::D32Float;
  if (!color && !depth) [[unlikely]] return nullptr;
  if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.width > kGdMaxDimension || desc.extent.height > kGdMaxDimension) [[unlikely]]
    return nullptr;
  // One level, one layer, one sample, 2D; no stencil plane and no sampled depth (DeviceLimits says neither).
  if (desc.mip_levels != 1 || desc.layers != 1 || desc.samples != 1 || desc.kind != graphics::TextureKind::Texture2D || desc.stencil) [[unlikely]]
    return nullptr;
  if (depth && (desc.usage & ~graphics::kImageDepthAttachment) != 0) [[unlikely]] return nullptr;
  if (color && (desc.usage & (graphics::kImageDepthAttachment | graphics::kImageStorage)) != 0) [[unlikely]] return nullptr;

  IntelXeLpGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  const uint32_t row_bytes = desc.extent.width * 4;
  image->rows_ = static_cast<uint32_t>(align_up(desc.extent.height, kYTileHeight));
  image->surface_format_ = color_surface_format(desc.format);
  // A colour attachment is compressed where 9.7's rules allow it: Y tiling, a pitch of whole CCS lines, 64 KiB alignment.
  XeLpSurfaceDesc s;
  s.kind = color ? XeLpSurfaceKind::Color : XeLpSurfaceKind::Depth;
  s.width = desc.extent.width;
  s.height = desc.extent.height;
  s.pitch = static_cast<uint32_t>(align_up(row_bytes, kCcsMainPitchAlign));
  s.address = kCcsMainAlign;
  const bool compress = compression_ && color && (desc.usage & graphics::kImageColorAttachment) != 0 && ccs_allowed(s) == XeLpCcsVerdict::Allowed;
  image->pitch_ = compress ? s.pitch : static_cast<uint32_t>(align_up(row_bytes, kYTileWidth));
  const uint64_t main = uint64_t{image->pitch_} * image->rows_;
  MemStatus status = MemStatus::Ok;
  if (compress) {
    image->main_bytes_ = align_up(main, kCompressedBufferAlignment);
    XeLpCompressedLayout layout;
    XeLpAuxFormat fmt;
    status = compressed_layout(image->main_bytes_, 0, 0, false, false, &layout);
    if (status == MemStatus::Ok && !aux_surface_format(desc.format == Format::R8G8B8A8Unorm ? StringView("R8G8B8A8_UNORM") : StringView("B8G8R8A8_UNORM"),
                                                       32, AuxTiling::Y, &fmt)) [[unlikely]]
      status = MemStatus::Invalid;
    if (status == MemStatus::Ok) status = queue_.allocate(layout.total_bytes, kCompressedBufferAlignment, &image->memory_);
    if (status == MemStatus::Ok) {
      image->ccs_offset_ = layout.ccs_offset;
      status = aux_->map(image->memory_.gpu, image->main_bytes_, image->memory_.gpu + layout.ccs_offset, fmt, false);
      if (status == MemStatus::Ok) image->ccs_ = true;
    }
  } else {
    image->main_bytes_ = align_up(main, kPage);
    status = queue_.allocate(image->main_bytes_, kPage, &image->memory_);
  }
  if (status != MemStatus::Ok) [[unlikely]] {
    queue_.release(image->memory_);
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void IntelXeLpGraphicsDevice::destroy_image(graphics::IImage* image) {
  IntelXeLpGdImage* i = static_cast<IntelXeLpGdImage*>(image);
  if (!image || !images_.contains(i)) return;
  // The aux entries go first; the aux TLB is invalidated at the start of every batch (emit_render_invalidate), so the next batch sees it.
  if (i->ccs_) (void)aux_->unmap(i->memory_.gpu, i->main_bytes_);
  queue_.release(i->memory_);
  (void)images_.erase(i);
}

bool IntelXeLpGdImage::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t n = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (desc_.format == graphics::Format::D32Float || out.size() < n) [[unlikely]] return false;
  if (needs_resolve_ && !device_.resolve(*this)) [[unlikely]] return false;
  memory_.memory.invalidate();
  const ConstByteView bytes = memory_.memory.view();
  const bool rgba = desc_.format == graphics::Format::R8G8B8A8Unorm;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    for (uint32_t x = 0; x < desc_.extent.width; ++x) {
      const uint64_t at = y_tiled_offset(x * 4, y, pitch_);
      const uint32_t c0 = bytes[at], c1 = bytes[at + 1], c2 = bytes[at + 2], a = bytes[at + 3];
      // B8G8R8A8: bytes B, G, R, A; R8G8B8A8: R, G, B, A.
      const uint32_t r = rgba ? c0 : c2, b = rgba ? c2 : c0;
      out[uint64_t{y} * desc_.extent.width + x] = (a << 24) | (r << 16) | (c1 << 8) | b;
    }
  }
  return true;
}

bool IntelXeLpGdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  const uint64_t n = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (desc_.format == graphics::Format::D32Float || pixels.size() < n) [[unlikely]] return false;
  // A compressed image is resolved first: its CCS is then all zero, and the bytes written here are what the GPU reads.
  if (needs_resolve_ && !device_.resolve(*this)) [[unlikely]] return false;
  const ByteView bytes = memory_.memory.view();
  const bool rgba = desc_.format == graphics::Format::R8G8B8A8Unorm;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    for (uint32_t x = 0; x < desc_.extent.width; ++x) {
      const uint32_t p = pixels[uint64_t{y} * desc_.extent.width + x];
      const uint64_t at = y_tiled_offset(x * 4, y, pitch_);
      const uint8_t r = static_cast<uint8_t>(p >> 16), g = static_cast<uint8_t>(p >> 8), b = static_cast<uint8_t>(p), a = static_cast<uint8_t>(p >> 24);
      bytes[at] = rgba ? r : b;
      bytes[at + 1] = g;
      bytes[at + 2] = rgba ? b : r;
      bytes[at + 3] = a;
    }
  }
  memory_.memory.clean();
  return true;
}

// --- shaders -------------------------------------------------------------------------------------------------------------------------

IntelXeLpGdShader* IntelXeLpGraphicsDevice::compile(graphics::ShaderStage stage, const char* text, bool tgsi_gl) {
  if (text == nullptr || (stage != graphics::ShaderStage::Vertex && stage != graphics::ShaderStage::Fragment)) [[unlikely]] return nullptr;
  gpu::ShaderSource source;
  source.stage = stage == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(text);
  gpu::ShaderOptions options;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_.compile(source, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    message_ = binary.message;
    return nullptr;
  }
  const gpu::ShaderMetadata& md = binary.metadata;
  if (md.target[st::kDispatchSimd] != 8) [[unlikely]] {
    message_ = "the kernel is not SIMD8";
    return nullptr;
  }
  IntelXeLpGdShader* shader = modules_.emplace(stage);
  if (!shader) [[unlikely]] return nullptr;
  // The kernel and the bytes the instruction prefetcher may read past its end (ExecutionUnitIsa.md section 16).
  const uint64_t bytes = uint64_t{binary.code.size()} + md.target[st::kPrefetchPadding];
  if (queue_.allocate(bytes, kPage, &shader->kernel_) != MemStatus::Ok) [[unlikely]] {
    (void)modules_.erase(shader);
    return nullptr;
  }
  ByteView code;
  if (!shader->kernel_.memory.view().try_subview(0, binary.code.size(), &code) || !code.copy_from(binary.code.view())) [[unlikely]] {
    queue_.release(shader->kernel_);
    (void)modules_.erase(shader);
    return nullptr;
  }
  shader->kernel_.memory.clean();
  shader->metadata_ = md;
  shader->tgsi_gl = tgsi_gl;
  return shader;
}

graphics::IShaderModule* IntelXeLpGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  return compile(desc.stage, desc.tgsi, desc.tgsi_gl);
}

void IntelXeLpGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  IntelXeLpGdShader* s = static_cast<IntelXeLpGdShader*>(module);
  if (!module || !modules_.contains(s) || s == clear_vs_ || s == clear_ps_) return;
  queue_.release(s->kernel_);
  (void)modules_.erase(s);
}

// --- pipelines -----------------------------------------------------------------------------------------------------------------------

bool IntelXeLpGraphicsDevice::prepare_pipeline(const graphics::GraphicsPipelineDesc& desc, IntelXeLpGdPipeline& p) {
  const IntelXeLpGdShader* vs = static_cast<const IntelXeLpGdShader*>(desc.vertex_shader);
  const IntelXeLpGdShader* ps = static_cast<const IntelXeLpGdShader*>(desc.fragment_shader);
  if (!vs || !ps || !modules_.contains(vs) || !modules_.contains(ps)) [[unlikely]] return false;
  if (vs->stage_ != graphics::ShaderStage::Vertex || ps->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] return false;
  // Stages and features the device does not offer.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count) [[unlikely]] return false;
  if (desc.attribute_count > kGdVertexAttributes || desc.texture_count > kGdTextureUnits || desc.varying_count > kGdVaryings) [[unlikely]] return false;
  if (desc.vertex_stride > 2048) [[unlikely]] return false;   // VERTEX_BUFFER_STATE pitch (12 bits)
  const gpu::ShaderMetadata& vm = vs->metadata_;
  const gpu::ShaderMetadata& fm = ps->metadata_;
  if (vm.samplers_used != 0) [[unlikely]] return false;   // vertex textures: kFeatureTexelAccess
  if (desc.texture_count < 32 && (fm.samplers_used >> desc.texture_count) != 0) [[unlikely]] return false;
  if ((fm.target[st::kRenderTargetMask] & ~1u) != 0) [[unlikely]] return false;   // one colour target
  if (vm.constant_rows * 16 > kGdPushConstantBytes || fm.constant_rows * 16 > kGdPushConstantBytes) [[unlikely]] return false;
  if (vm.target[st::kVueSlots] > kGdVueSlots || fm.target[st::kSetupInputs] > kGdVaryings) [[unlikely]] return false;
  // Vertex elements: element e of the fetch is the VS input whose location is e.
  const uint32_t elements = vm.target[st::kVertexElements];
  if (elements > kGdVertexAttributes + 1) [[unlikely]] return false;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    uint32_t fmt = 0, comps = 0;
    if (a.slot != 0 || a.per_instance || a.location >= kGdVertexAttributes || !vertex_float_format(a.format, &fmt, &comps)) [[unlikely]] return false;
    if (a.offset > 2047 || (desc.vertex_stride && a.offset + 4 * comps > desc.vertex_stride)) [[unlikely]] return false;
  }
  p.element_count_ = elements;
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint16_t loc = vm.inputs[i].location;
    if (loc == gpu::ShaderLink::kNoLocation || loc >= elements) continue;
    for (uint32_t k = 0; k < desc.attribute_count; ++k) {
      const graphics::VertexAttribute& a = desc.attributes[k];
      if (a.location != i) continue;
      XeLpGdElement& e = p.elements_[loc];
      if (!vertex_float_format(a.format, &e.format, &e.components)) [[unlikely]] return false;
      e.offset = a.offset;
    }
  }
  // VS output slot to PS setup input (3DSTATE_SBE_SWIZ), by semantic.
  XeLpGdLinkage& l = p.linkage_;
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
  // Scratch for spilled values: a power of two from 1 KiB per thread, for every FFTID the part can have.
  const uint32_t per_thread = vm.target[st::kScratchBytes] > fm.target[st::kScratchBytes] ? vm.target[st::kScratchBytes] : fm.target[st::kScratchBytes];
  if (per_thread) {
    uint32_t code = 0;
    while ((1024u << code) < per_thread && code < 11) ++code;
    if ((1024u << code) < per_thread) [[unlikely]] return false;   // more than 2 MiB a thread
    const XeLpFeatures& f = queue_.features();
    const uint64_t threads = uint64_t{f.max_dss} * f.eus_per_dss * kScratchThreadsPerEu;
    if (queue_.allocate(threads * (1024u << code), kPage, &p.scratch_) != MemStatus::Ok) [[unlikely]] return false;
    p.scratch_code_ = code;
  }
  return true;
}

graphics::IPipeline* IntelXeLpGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelXeLpGdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  if (!prepare_pipeline(desc, *p)) [[unlikely]] {
    queue_.release(p->scratch_);
    (void)pipelines_.erase(p);
    return nullptr;
  }
  return p;
}

void IntelXeLpGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  IntelXeLpGdPipeline* p = static_cast<IntelXeLpGdPipeline*>(pipeline);
  if (!pipeline || !pipelines_.contains(p)) return;
  queue_.release(p->scratch_);
  (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelXeLpGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}

void IntelXeLpGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  IntelXeLpGdCommands* c = static_cast<IntelXeLpGdCommands*>(commands);
  if (commands && recorders_.contains(c)) (void)recorders_.erase(c);
}

bool IntelXeLpGraphicsDevice::present(graphics::IImage* image) {
  (void)image;
  return false;
}

// --- batches -------------------------------------------------------------------------------------------------------------------------

bool IntelXeLpGraphicsDevice::heap_alloc(uint64_t bytes, uint64_t alignment, uint64_t* offset) {
  const uint64_t at = align_up(heap_used_, alignment);
  if (at > kGdHeapBytes || bytes > kGdHeapBytes - at) [[unlikely]] return fail(GdFailure::StateRefused);
  heap_used_ = at + bytes;
  *offset = at;
  return true;
}

ArrayView<uint32_t> IntelXeLpGraphicsDevice::heap_dwords(uint64_t offset, uint64_t dwords) {
  // The heap is page-aligned device memory, so a dword-aligned part of it is a dword view (try_cast checks size and alignment).
  ByteView bytes;
  ArrayView<uint32_t> out;
  if (!heap_.memory.view().try_subview(offset, dwords * 4, &bytes) || !bytes.try_cast<uint32_t>(&out)) [[unlikely]] return ArrayView<uint32_t>();
  return out;
}

bool IntelXeLpGraphicsDevice::open_batch() {
  if (batch_open_) return true;
  writer_ = intel_mem::IntelMemCommandWriter(batch_.view());
  heap_used_ = 0;
  surface_valid_ = false;
  const XeLpFeatures& f = queue_.features();
  XeLpStartup s;
  s.pipeline = XeLpPipeline::Render3d;
  s.l3_config = 0;
  s.bases.general = 0;
  s.bases.indirect = 0;
  s.bases.instruction = 0;
  s.bases.surface = s.bases.dynamic = s.bases.bindless_surface = s.bases.bindless_sampler = heap_.gpu;
  s.bases.mocs = mocs_internal_;
  s.scratch_address = scratch_.gpu;
  s.hash = hash_;
  s.aux_table = aux_->l3_address();
  MemStatus status = emit_context_startup(writer_, f, s);
  if (status == MemStatus::Ok) status = emit_render_invalidate(writer_, false);
  if (status == MemStatus::Ok) status = emit_urb_alloc(writer_, urb_);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  // The stages the device never uses, and the state that is the same for every draw.
  const uint32_t disabled[][2] = {{pkt::state3d_hs::kHeader, pkt::state3d_hs::kDwords},       {pkt::state3d_te::kHeader, pkt::state3d_te::kDwords},
                                  {pkt::state3d_ds::kHeader, pkt::state3d_ds::kDwords},       {pkt::state3d_gs::kHeader, pkt::state3d_gs::kDwords},
                                  {pkt::state3d_streamout::kHeader, pkt::state3d_streamout::kDwords},
                                  {pkt::state3d_vf::kHeader, pkt::state3d_vf::kDwords},
                                  {pkt::state3d_binding_table_pointers_vs::kHeader, pkt::state3d_binding_table_pointers_vs::kDwords},
                                  {pkt::state3d_sampler_state_pointers_vs::kHeader, pkt::state3d_sampler_state_pointers_vs::kDwords}};
  for (const auto& d : disabled)
    if (XeLpDwords::packet(d[0], d[1]).emit(writer_) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);
  XeLpDwords stats(1);
  stats.set_dword(0, pkt::state3d_vf_statistics::kHeader);
  XeLpDwords ms = XeLpDwords::packet(pkt::state3d_multisample::kHeader, pkt::state3d_multisample::kDwords);
  ms.set(pkt::state3d_multisample::kNumberOfMultisamples, 0);
  XeLpDwords mask = XeLpDwords::packet(pkt::state3d_sample_mask::kHeader, pkt::state3d_sample_mask::kDwords);
  mask.set(pkt::state3d_sample_mask::kSampleMask, 1);
  uint64_t cc = 0;
  if (!heap_alloc(pkt::color_calc_state::kDwords * 4, 64, &cc)) [[unlikely]] return false;
  for (uint32_t& d : heap_dwords(cc, pkt::color_calc_state::kDwords)) d = 0;
  XeLpDwords ccp = XeLpDwords::packet(pkt::state3d_cc_state_pointers::kHeader, pkt::state3d_cc_state_pointers::kDwords);
  ccp.set(pkt::state3d_cc_state_pointers::kColorCalcStatePointer, cc >> 6).set(pkt::state3d_cc_state_pointers::kColorCalcStatePointerValid, 1);
  if (stats.emit(writer_) != MemStatus::Ok || ms.emit(writer_) != MemStatus::Ok || mask.emit(writer_) != MemStatus::Ok || ccp.emit(writer_) != MemStatus::Ok)
      [[unlikely]]
    return fail(GdFailure::StateRefused);
  batch_open_ = true;
  return true;
}

bool IntelXeLpGraphicsDevice::flush_batch() {
  if (!batch_open_) return true;
  batch_open_ = false;
  const MemStatus fs = emit_render_flush(writer_);
  if (fs != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, fs);
  heap_.memory.clean();
  const MemStatus status = queue_.run(writer_.written());
  ++batches_;
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::BatchFailed, status);
  heap_.memory.invalidate();
  return true;
}

bool IntelXeLpGraphicsDevice::room_for_draw() {
  if (batch_open_ && writer_.room(kGdDrawDwords + 64) && kGdHeapBytes - heap_used_ >= kGdDrawHeapBytes + 4096) return true;
  if (!flush_batch() || !open_batch()) [[unlikely]] return false;
  if (!writer_.room(kGdDrawDwords + 64)) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

void IntelXeLpGraphicsDevice::note_written(IntelXeLpGdImage* image) {
  if (image && image->ccs_) image->needs_resolve_ = true;
}

bool IntelXeLpGraphicsDevice::emit_depth_buffer(const IntelXeLpGdImage* depth) {
  namespace db = pkt::state3d_depth_buffer;
  XeLpDwords d = XeLpDwords::packet(db::kHeader, db::kDwords);
  if (depth) {
    d.set(db::kSurfaceType, kSurfType2d)
        .set(db::kSurfaceFormat, kDepthFormatD32Float)
        .set(db::kDepthWriteEnable, 1)
        .set(db::kSurfacePitch, depth->pitch_ - 1)
        .set(db::kSurfaceBaseAddress, depth->memory_.gpu)
        .set(db::kWidth, depth->desc_.extent.width - 1)
        .set(db::kHeight, depth->desc_.extent.height - 1)
        .set(db::kMOCS, mocs_data_);
  } else {
    d.set(db::kSurfaceType, kSurfTypeNull).set(db::kSurfaceFormat, kDepthFormatD32Float).set(db::kMOCS, mocs_data_);
  }
  XeLpDwords hier = XeLpDwords::packet(pkt::state3d_hier_depth_buffer::kHeader, pkt::state3d_hier_depth_buffer::kDwords);
  XeLpDwords stencil = XeLpDwords::packet(pkt::state3d_stencil_buffer::kHeader, pkt::state3d_stencil_buffer::kDwords);
  if (!d.ok() || !null_stencil_for_depth(d.view(), stencil.view())) [[unlikely]] return fail(GdFailure::StateRefused);
  stencil.set(pkt::state3d_stencil_buffer::kMOCS, mocs_data_);
  XeLpDwords clear = XeLpDwords::packet(pkt::state3d_clear_params::kHeader, pkt::state3d_clear_params::kDwords);
  if (d.emit(writer_) != MemStatus::Ok || hier.emit(writer_) != MemStatus::Ok || stencil.emit(writer_) != MemStatus::Ok ||
      clear.emit(writer_) != MemStatus::Ok) [[unlikely]]
    return fail(GdFailure::StateRefused);
  const MemStatus status = emit_after_depth_stencil(writer_, false, scratch_.gpu);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  return true;
}

// The binding table (render target 0, null targets 1 to 7, textures from entry 8) and its surface states in a fresh 4 KiB aligned part of
// the heap that becomes the surface-state base, with the depth buffer (both change together), unless the last draw used the same.
bool IntelXeLpGraphicsDevice::emit_surfaces(const DrawSetup& draw) {
  uint64_t key[2 + 2 * kGdTextureUnits] = {};
  key[0] = draw.color ? draw.color->memory_.gpu : uint64_t{draw.width} << 32 | draw.height;
  key[1] = draw.depth ? draw.depth->memory_.gpu : 0;
  key[1] |= uint64_t{draw.resolve_type} << 62;
  for (uint32_t u = 0; u < draw.texture_count; ++u) {
    key[2 + 2 * u] = draw.textures[u] ? draw.textures[u]->memory_.gpu : 0;
    key[3 + 2 * u] = draw.textures[u] && draw.textures[u]->ccs_;   // the sampler states are written per draw, not with the surfaces
  }
  bool same = surface_valid_;
  for (uint32_t i = 0; same && i < 2 + 2 * kGdTextureUnits; ++i) same = key[i] == surface_key_[i];
  if (same) return true;

  namespace rss = pkt::render_surface_state;
  const uint32_t entries = kGdBindingTableEntries;
  const uint64_t table_bytes = align_up(entries * 4, 64);
  uint64_t base = 0;
  if (!heap_alloc(table_bytes + uint64_t{entries} * rss::kDwords * 4, kPage, &base)) [[unlikely]] return false;
  ArrayView<uint32_t> table = heap_dwords(base, entries);
  if (table.size() != entries) [[unlikely]] return fail(GdFailure::StateRefused);
  for (uint32_t e = 0; e < entries; ++e) {
    const uint64_t offset = table_bytes + uint64_t{e} * rss::kDwords * 4;
    ArrayView<uint32_t> state = heap_dwords(base + offset, rss::kDwords);
    if (state.size() != rss::kDwords) [[unlikely]] return fail(GdFailure::StateRefused);
    table[e] = static_cast<uint32_t>(offset);   // BINDING_TABLE_STATE: the offset from the surface-state base (bits 31:6)
    const IntelXeLpGdImage* image = e == 0 ? draw.color : e >= 8 && e - 8 < draw.texture_count ? draw.textures[e - 8] : nullptr;
    if (!image) {
      if (!encode_null_surface(draw.width ? draw.width : 1, draw.height ? draw.height : 1, mocs_data_, state)) [[unlikely]]
        return fail(GdFailure::StateRefused);
      continue;
    }
    XeLpSurface2d s;
    s.address = image->memory_.gpu;
    s.format = image->surface_format_;
    s.width = image->desc_.extent.width;
    s.height = image->desc_.extent.height;
    s.pitch = image->pitch_;
    s.mocs = mocs_data_;
    if (image->ccs_) {
      s.aux.usage = color_aux_ == XeLpColorAux::FcvCcsE ? XeLpAuxUsage::FcvCcsE : XeLpAuxUsage::CcsE;
      s.halign = 3;   // HALIGN_16 / VALIGN_4: the CCS alignment of a 32-bit colour surface (9.7, Gen9 rule)
    }
    const MemStatus status = encode_surface_2d(s, state);
    if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  }
  XeLpStateBases bases;
  bases.general = bases.indirect = bases.instruction = 0;
  bases.surface = heap_.gpu + base;
  bases.bindless_surface = heap_.gpu + base;
  bases.dynamic = bases.bindless_sampler = heap_.gpu;
  bases.mocs = mocs_internal_;
  const MemStatus status = emit_state_base_address(writer_, queue_.features(), XeLpPipeline::Render3d, bases, scratch_.gpu);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  if (!emit_depth_buffer(draw.depth)) [[unlikely]] return false;
  for (uint32_t i = 0; i < 2 + 2 * kGdTextureUnits; ++i) surface_key_[i] = key[i];
  surface_valid_ = true;
  return true;
}

bool IntelXeLpGraphicsDevice::emit_draw(const DrawSetup& draw) {
  if (!room_for_draw() || !emit_surfaces(draw)) [[unlikely]] return false;
  const gpu::ShaderMetadata& vm = draw.vs->metadata_;
  const gpu::ShaderMetadata& fm = draw.ps->metadata_;
  const uint32_t* vt = vm.target;
  const uint32_t* ft = fm.target;

  // Dynamic state.
  uint64_t vp = 0, ccv = 0, sc = 0, bl = 0, smp = 0, cst = 0;
  if (!heap_alloc(pkt::sf_clip_viewport::kDwords * 4, 64, &vp) || !heap_alloc(pkt::cc_viewport::kDwords * 4, 32, &ccv) ||
      !heap_alloc(pkt::scissor_rect::kDwords * 4, 32, &sc) || !heap_alloc(12, 64, &bl) || !heap_alloc(kGdTextureUnits * 16, 32, &smp) ||
      !heap_alloc(kGdPushConstantBytes, 64, &cst)) [[unlikely]]
    return false;
  if (!encode_sf_clip_viewport(draw.viewport, heap_dwords(vp, pkt::sf_clip_viewport::kDwords)) ||
      !encode_cc_viewport(draw.viewport, heap_dwords(ccv, pkt::cc_viewport::kDwords)) ||
      !encode_scissor(draw.scissor[0], draw.scissor[1], draw.scissor[2], draw.scissor[3], heap_dwords(sc, pkt::scissor_rect::kDwords)) ||
      !encode_blend_state(draw.blend, heap_dwords(bl, 3))) [[unlikely]]
    return fail(GdFailure::StateRefused);
  for (uint32_t u = 0; u < draw.texture_count; ++u)
    if (!encode_sampler(*draw.samplers[u], heap_dwords(smp + 16 * u, 4))) [[unlikely]] return fail(GdFailure::TextureRefused);
  ByteView constants;
  if (!heap_.memory.view().try_subview(cst, kGdPushConstantBytes, &constants)) [[unlikely]] return fail(GdFailure::StateRefused);
  constants.fill(0);
  const uint64_t pushed = draw.constants.size() < kGdPushConstantBytes ? draw.constants.size() : kGdPushConstantBytes;
  if (pushed && !constants.first(pushed).copy_from(draw.constants.first(pushed))) [[unlikely]] return fail(GdFailure::StateRefused);

  bool ok = true;
  const auto put = [&](const XeLpDwords& d) { ok = ok && d.emit(writer_) == MemStatus::Ok; };

  // Push constants first (Wa_1604061319), then the pointers.
  const uint32_t vs_regs = vt[st::kConstantRegisters], ps_regs = ft[st::kConstantRegisters];
  const XeLpConstantBuffer vs_buffer{heap_.gpu + cst, vs_regs}, ps_buffer{heap_.gpu + cst, ps_regs};
  ok = ok && emit_constant_all(writer_, 1u << 0, mocs_data_, ArrayView<const XeLpConstantBuffer>(&vs_buffer, vs_regs ? 1 : 0)) == MemStatus::Ok;
  ok = ok && emit_constant_all(writer_, 1u << 4, mocs_data_, ArrayView<const XeLpConstantBuffer>(&ps_buffer, ps_regs ? 1 : 0)) == MemStatus::Ok;
  {
    namespace p = pkt;
    XeLpDwords a = XeLpDwords::packet(p::state3d_viewport_state_pointers_sf_clip::kHeader, p::state3d_viewport_state_pointers_sf_clip::kDwords);
    a.set(p::state3d_viewport_state_pointers_sf_clip::kSFClipViewportPointer, vp >> 6);
    XeLpDwords b = XeLpDwords::packet(p::state3d_viewport_state_pointers_cc::kHeader, p::state3d_viewport_state_pointers_cc::kDwords);
    b.set(p::state3d_viewport_state_pointers_cc::kCCViewportPointer, ccv >> 5);
    XeLpDwords c = XeLpDwords::packet(p::state3d_scissor_state_pointers::kHeader, p::state3d_scissor_state_pointers::kDwords);
    c.set(p::state3d_scissor_state_pointers::kScissorRectPointer, sc >> 5);
    XeLpDwords d = XeLpDwords::packet(p::state3d_blend_state_pointers::kHeader, p::state3d_blend_state_pointers::kDwords);
    d.set(p::state3d_blend_state_pointers::kBlendStatePointer, bl >> 6).set(p::state3d_blend_state_pointers::kBlendStatePointerValid, 1);
    XeLpDwords e = XeLpDwords::packet(p::state3d_binding_table_pointers_ps::kHeader, p::state3d_binding_table_pointers_ps::kDwords);
    e.set(p::state3d_binding_table_pointers_ps::kPointerToPSBindingTable, 0);
    XeLpDwords f = XeLpDwords::packet(p::state3d_sampler_state_pointers_ps::kHeader, p::state3d_sampler_state_pointers_ps::kDwords);
    f.set(p::state3d_sampler_state_pointers_ps::kPointerToPSSamplerState, smp >> 5);
    put(a), put(b), put(c), put(d), put(e), put(f);
  }

  // Vertex shader.
  {
    namespace vs = pkt::state3d_vs;
    XeLpDwords d = XeLpDwords::packet(vs::kHeader, vs::kDwords);
    const uint32_t elements = vt[st::kVertexElements];
    d.set(vs::kKernelStartPointer, draw.vs->kernel_.gpu >> 6)
        .set(vs::kDispatchGRFStartRegisterForURBData, vt[st::kInputStart])
        .set(vs::kVertexURBEntryReadLength, elements ? (elements + 1) / 2 : 1)
        .set(vs::kVertexURBEntryReadOffset, 0)
        .set(vs::kEnable, 1)
        .set(vs::kSIMD8DispatchEnable, 1)
        .set(vs::kMaximumNumberOfThreads, XeLpLimits::kVsThreads - 1)
        .set(vs::kVertexURBEntryOutputReadOffset, 1)
        .set(vs::kVertexURBEntryOutputLength, draw.linkage->read_length);
    if (vt[st::kScratchBytes]) d.set(vs::kPerThreadScratchSpace, draw.scratch_code).set(vs::kScratchSpaceBasePointer, draw.scratch);
    put(d);
  }
  // Clip, setup, rasterisation.
  const uint32_t provoking = draw.flat_last ? 2 : 0;
  {
    namespace c = pkt::state3d_clip;
    XeLpDwords d = XeLpDwords::packet(c::kHeader, c::kDwords);
    d.set(c::kClipEnable, 1)
        .set(c::kAPIMode, 1)
        .set(c::kViewportXYClipTestEnable, 1)
        .set(c::kGuardbandClipTestEnable, 1)
        .set(c::kClipMode, 0)
        .set(c::kTriangleStripListProvokingVertexSelect, provoking)
        .set(c::kTriangleFanProvokingVertexSelect, draw.flat_last ? 2 : 1)
        .set(c::kMinimumPointWidth, 1)
        .set(c::kMaximumPointWidth, 2047);
    put(d);
  }
  {
    namespace s = pkt::state3d_sf;
    XeLpDwords d = XeLpDwords::packet(s::kHeader, s::kDwords);
    d.set(s::kViewportTransformEnable, 1)
        .set(s::kDerefBlockSize, static_cast<uint32_t>(deref_block_size(false, false, urb_.entries[0], 0)))
        .set(s::kPointWidth, 8)
        .set(s::kPointWidthSource, 1)
        .set(s::kTriangleStripListProvokingVertexSelect, provoking)
        .set(s::kTriangleFanProvokingVertexSelect, draw.flat_last ? 2 : 1);
    put(d);
  }
  {
    namespace r = pkt::state3d_raster;
    XeLpDwords d = XeLpDwords::packet(r::kHeader, r::kDwords);
    d.set(r::kCullMode, draw.cull)
        .set(r::kFrontWinding, draw.front_ccw ? 1 : 0)
        .set(r::kScissorRectangleEnable, 1)
        .set(r::kViewportZNearClipTestEnable, 1)
        .set(r::kViewportZFarClipTestEnable, 1)
        .set(r::kAPIMode, 2);
    put(d);
  }
  {
    namespace s = pkt::state3d_sbe;
    namespace sw = pkt::state3d_sbe_swiz;
    namespace oa = pkt::sf_output_attribute_detail;
    const XeLpGdLinkage& l = *draw.linkage;
    XeLpDwords d = XeLpDwords::packet(s::kHeader, s::kDwords);
    d.set(s::kVertexURBEntryReadOffset, 1)
        .set(s::kVertexURBEntryReadLength, l.read_length)
        .set(s::kForceVertexURBEntryReadOffset, 1)
        .set(s::kForceVertexURBEntryReadLength, 1)
        .set(s::kAttributeSwizzleEnable, 1)
        .set(s::kNumberOfSFOutputAttributes, l.setup_inputs)
        .set(s::kConstantInterpolationEnable, l.flat_mask);
    XeLpDwords z = XeLpDwords::packet(sw::kHeader, sw::kDwords);
    for (uint32_t a = 0; a < l.setup_inputs; ++a) {
      d.set(Field{static_cast<uint8_t>(s::kArrayDword + a / 16), static_cast<uint8_t>(2 * (a % 16)), 2, false}, 3);   // XYZW active
      uint32_t detail[1] = {};
      const ArrayView<uint32_t> dv(detail, 1);
      bool fine = l.source[a] == kNoSource
                      ? put_field(dv, oa::kComponentOverrideX, 1) && put_field(dv, oa::kComponentOverrideY, 1) && put_field(dv, oa::kComponentOverrideZ, 1) &&
                            put_field(dv, oa::kComponentOverrideW, 1) && put_field(dv, oa::kConstantSource, 0)
                      : put_field(dv, oa::kSourceAttribute, l.source[a]);
      if (!fine) [[unlikely]] return fail(GdFailure::StateRefused);
      z.set(Field{static_cast<uint8_t>(sw::kArray0Dword + a / 2), static_cast<uint8_t>(16 * (a % 2)), 16, false}, detail[0]);
    }
    put(d), put(z);
  }
  // Pixel shader.
  {
    namespace w = pkt::state3d_wm;
    XeLpDwords d = XeLpDwords::packet(w::kHeader, w::kDwords);
    d.set(w::kBarycentricInterpolationMode, ft[st::kBarycentricModes]);
    put(d);
  }
  {
    namespace ps = pkt::state3d_ps;
    XeLpDwords d = XeLpDwords::packet(ps::kHeader, ps::kDwords);
    const uint32_t samplers = draw.texture_count;
    d.set(ps::kKernelStartPointer0, draw.ps->kernel_.gpu >> 6)
        .set(ps::kSamplerCount, (samplers + 3) / 4)
        .set(ps::kBindingTableEntryCount, 8 + samplers)
        .set(ps::k8PixelDispatchEnable, 1)
        .set(ps::kPushConstantEnable, ps_regs ? 1 : 0)
        .set(ps::kMaximumNumberOfThreadsPerPSD, XeLpLimits::kPsThreadsPerDispatchUnit - 1)
        .set(ps::kDispatchGRFStartRegisterForConstantSetupData0, ft[st::kConstantStart])
        .set(ps::kRenderTargetResolveType, draw.resolve_type);
    if (ft[st::kScratchBytes]) d.set(ps::kPerThreadScratchSpace, draw.scratch_code).set(ps::kScratchSpaceBasePointer, draw.scratch);
    put(d);
  }
  {
    namespace x = pkt::state3d_ps_extra;
    XeLpDwords d = XeLpDwords::packet(x::kHeader, x::kDwords);
    d.set(x::kPixelShaderValid, 1)
        .set(x::kAttributeEnable, draw.linkage->setup_inputs ? 1 : 0)
        .set(x::kPixelShaderKillsPixel, ft[st::kKills] ? 1 : 0)
        .set(x::kPixelShaderComputedDepthMode, ft[st::kComputedDepth] ? 1 : 0)
        .set(x::kPixelShaderUsesSourceDepth, ft[st::kSourceDepth] ? 1 : 0)
        .set(x::kPixelShaderUsesSourceW, ft[st::kSourceW] ? 1 : 0)
        .set(x::kPixelShaderDoesNotWriteToRT, ft[st::kRenderTargetMask] ? 0 : 1);
    put(d);
  }
  {
    namespace pb = pkt::state3d_ps_blend;
    XeLpDwords d = XeLpDwords::packet(pb::kHeader, pb::kDwords);
    d.set_dword(1, ps_blend_dword(draw.blend));
    namespace ds = pkt::state3d_wm_depth_stencil;
    XeLpDwords z = XeLpDwords::packet(ds::kHeader, ds::kDwords);
    z.set(ds::kDepthTestEnable, draw.depth && draw.depth_test ? 1 : 0)
        .set(ds::kDepthBufferWriteEnable, draw.depth && draw.depth_write ? 1 : 0)
        .set(ds::kDepthTestFunction, draw.depth_func);
    put(d), put(z);
  }
  // Vertex fetch.
  {
    namespace t = pkt::state3d_vf_topology;
    XeLpDwords d = XeLpDwords::packet(t::kHeader, t::kDwords);
    d.set(t::kPrimitiveTopologyType, draw.topology);
    put(d);
    XeLpVertexBuffer vb;
    vb.index = 0;
    vb.pitch = draw.stride;
    vb.mocs = mocs_data_;
    vb.address = draw.vb_address;
    vb.size = static_cast<uint32_t>(draw.vb_size);
    vb.null = draw.vb_address == 0;
    ok = ok && emit_vertex_buffers(writer_, ArrayView<const XeLpVertexBuffer>(&vb, 1)) == MemStatus::Ok;
    namespace ve = pkt::state3d_vertex_elements;
    const uint32_t n = draw.element_count ? draw.element_count : 1;
    XeLpDwords e = XeLpDwords::packet(ve::kHeader, 1 + 2 * n);
    for (uint32_t i = 0; i < n; ++i) {
      const XeLpGdElement el = i < draw.element_count ? draw.elements[i] : XeLpGdElement{};
      uint32_t v[2] = {};
      if (!encode_vertex_element(0, el.offset, el.format, el.components, ArrayView<uint32_t>(v, 2))) [[unlikely]] return fail(GdFailure::StateRefused);
      e.set_dword(1 + 2 * i, v[0]).set_dword(2 + 2 * i, v[1]);
    }
    put(e);
    namespace sg = pkt::state3d_vf_sgvs;
    XeLpDwords s = XeLpDwords::packet(sg::kHeader, sg::kDwords);
    if (vt[st::kSgvElement] != st::kNone) {
      if (vt[st::kVertexIdComponent] != st::kNone)
        s.set(sg::kVertexIDEnable, 1).set(sg::kVertexIDElementOffset, vt[st::kSgvElement]).set(sg::kVertexIDComponentNumber, vt[st::kVertexIdComponent]);
      if (vt[st::kInstanceIdComponent] != st::kNone)
        s.set(sg::kInstanceIDEnable, 1)
            .set(sg::kInstanceIDElementOffset, vt[st::kSgvElement])
            .set(sg::kInstanceIDComponentNumber, vt[st::kInstanceIdComponent]);
    }
    put(s);
    ok = ok && emit_vf_sgvs_2(writer_, XeLpSgvs2{}) == MemStatus::Ok;
    namespace vi = pkt::state3d_vf_instancing;
    for (uint32_t i = 0; i < n; ++i) {
      XeLpDwords inst = XeLpDwords::packet(vi::kHeader, vi::kDwords);
      inst.set(vi::kVertexElementIndex, i);
      put(inst);
    }
    if (draw.indexed) {
      namespace ib = pkt::state3d_index_buffer;
      XeLpDwords b = XeLpDwords::packet(ib::kHeader, ib::kDwords);
      b.set(ib::kMOCS, mocs_data_)
          .set(ib::kIndexFormat, draw.index_format)
          .set(ib::kL3BypassDisable, 1)
          .set(ib::kBufferStartingAddress, draw.ib_address)
          .set(ib::kBufferSize, draw.ib_size);
      put(b);
    }
  }
  {
    namespace pr = pkt::cmd3d_primitive;
    XeLpDwords d = XeLpDwords::packet(pr::kHeader, pr::kDwords);
    d.set(pr::kPrimitiveTopologyType, draw.topology)
        .set(pr::kVertexAccessType, draw.indexed ? 1 : 0)
        .set(pr::kVertexCountPerInstance, draw.count)
        .set(pr::kStartVertexLocation, draw.first)
        .set(pr::kInstanceCount, draw.instances)
        .set(pr::kStartInstanceLocation, draw.first_instance)
        .set(pr::kBaseVertexLocation, static_cast<uint32_t>(draw.base_vertex));
    put(d);
  }
  if (!ok) [[unlikely]] return fail(GdFailure::StateRefused);
  note_written(draw.color);
  return true;
}

// The flushes at the end of a pass: render target and depth caches to memory, the texture cache invalidated, so that a later pass may sample
// what this one drew.
bool IntelXeLpGraphicsDevice::emit_pass_end() {
  if (!batch_open_) return true;
  const MemStatus status =
      emit_pipe_control(writer_, 0, kPcRenderTargetFlush | kPcDepthCacheFlush | kPcDepthStall | kPcCsStall | kPcTextureCacheInvalidate | kPcStateCacheInvalidate);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  return true;
}

bool IntelXeLpGraphicsDevice::emit_clear(const PassState& pass) {
  const bool color = pass.begin.clear_color && pass.color;
  const bool depth = pass.begin.clear_depth && pass.depth;
  if (!color && !depth) return true;
  if (!room_for_draw()) [[unlikely]] return false;
  // Three vertices of a RECTLIST covering the target (v0 lower right, v1 lower left, v2 upper left), at the clear depth.
  uint64_t vb = 0;
  if (!heap_alloc(48, 64, &vb)) [[unlikely]] return false;
  ArrayView<uint32_t> v = heap_dwords(vb, 12);
  const uint32_t z = depth ? f32_bits(pass.begin.clear_depth_value) : 0;
  put_vertex(v, 0, kF32One, kF32One, z);
  put_vertex(v, 4, 0xBF800000u, kF32One, z);
  put_vertex(v, 8, 0xBF800000u, 0xBF800000u, z);
  DrawSetup d;
  d.vs = clear_vs_;
  d.ps = clear_ps_;
  d.linkage = &kNoLinkage;
  d.elements = &kPosition;
  d.element_count = clear_vs_->metadata_.target[st::kVertexElements] ? 1 : 0;
  d.stride = 16;
  d.vb_address = heap_.gpu + vb;
  d.vb_size = 48;
  d.topology = pkt::enum_3d_prim_topo_type::kRECTLIST;
  d.count = 3;
  d.depth_test = depth;
  d.depth_write = depth;
  d.depth_func = pkt::enum_3d_compare_function::kALWAYS;
  d.blend.write_mask = color ? 0xF : 0;
  uint32_t rgba[4] = {f32_bits(pass.begin.clear_color_value.x), f32_bits(pass.begin.clear_color_value.y), f32_bits(pass.begin.clear_color_value.z),
                      f32_bits(pass.begin.clear_color_value.w)};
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

// A full resolve of a compressed image (11.4): the RHWO optimisation enabled around it (Wa_1508744258), the render target flushed before
// and after, a rectangle over the whole image with render target resolve type FULL.
bool IntelXeLpGraphicsDevice::emit_resolve(IntelXeLpGdImage& image) {
  if (!room_for_draw()) [[unlikely]] return false;
  MemStatus status = emit_rhwo_optimization(writer_, false);
  if (status == MemStatus::Ok) status = emit_pipe_control(writer_, 0, kPcRenderTargetFlush | kPcCsStall);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  uint64_t vb = 0;
  if (!heap_alloc(48, 64, &vb)) [[unlikely]] return false;
  ArrayView<uint32_t> v = heap_dwords(vb, 12);
  put_vertex(v, 0, kF32One, kF32One, 0);
  put_vertex(v, 4, 0xBF800000u, kF32One, 0);
  put_vertex(v, 8, 0xBF800000u, 0xBF800000u, 0);
  DrawSetup d;
  d.vs = clear_vs_;
  d.ps = clear_ps_;
  d.linkage = &kNoLinkage;
  d.elements = &kPosition;
  d.element_count = clear_vs_->metadata_.target[st::kVertexElements] ? 1 : 0;
  d.stride = 16;
  d.vb_address = heap_.gpu + vb;
  d.vb_size = 48;
  d.topology = pkt::enum_3d_prim_topo_type::kRECTLIST;
  d.count = 3;
  d.color = &image;
  d.width = image.desc_.extent.width;
  d.height = image.desc_.extent.height;
  d.viewport = graphics::Viewport{0, 0, static_cast<float>(d.width), static_cast<float>(d.height), 0, 1};
  d.scissor[2] = d.width;
  d.scissor[3] = d.height;
  d.resolve_type = kResolveFull;
  if (!emit_draw(d)) [[unlikely]] return false;
  status = emit_pipe_control(writer_, 0, kPcRenderTargetFlush | kPcCsStall);
  if (status == MemStatus::Ok) status = emit_rhwo_optimization(writer_, true);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, status);
  surface_valid_ = false;   // the next draw's render target state must not carry the resolve
  return true;
}

bool IntelXeLpGraphicsDevice::resolve(IntelXeLpGdImage& image) {
  failure_ = GdFailure::None;
  if (!image.ccs_) return true;
  if (!open_batch() || !emit_resolve(image) || !flush_batch()) [[unlikely]] {
    batch_open_ = false;
    return false;
  }
  image.needs_resolve_ = false;
  ++resolves_;
  return true;
}

// --- replay --------------------------------------------------------------------------------------------------------------------------

bool IntelXeLpGraphicsDevice::run_commands(const IntelXeLpGdCommands& commands) {
  const ConstByteView all_constants = commands.constants();
  PassState pass;
  bool in_pass = false;
  const IntelXeLpGdPipeline* pipeline = nullptr;
  IntelXeLpGdBuffer* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0;
  IntelXeLpGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  IntelXeLpGdImage* textures[kGdTextureUnits] = {};
  graphics::SamplerDesc samplers[kGdTextureUnits];
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  bool viewport_set = false, scissor_set = false;
  bool triangles = true;

  for (const graphics::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: {
        if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        pass = PassState{};
        pass.begin = c.pass;
        IntelXeLpGdImage* color = static_cast<IntelXeLpGdImage*>(c.pass.color);
        IntelXeLpGdImage* depth = static_cast<IntelXeLpGdImage*>(c.pass.depth);
        if ((color && !images_.contains(color)) || (depth && !images_.contains(depth)) || (!color && !depth)) [[unlikely]] return fail(GdFailure::BadPass);
        if (c.pass.color_target_count > 1) [[unlikely]] return fail(GdFailure::Unsupported);
        for (graphics::IImage* extra : c.pass.extra_colors)
          if (extra) [[unlikely]] return fail(GdFailure::Unsupported);
        if (color && (color->desc_.format == graphics::Format::D32Float || !(color->desc_.usage & graphics::kImageColorAttachment))) [[unlikely]]
          return fail(GdFailure::BadPass);
        if (depth && depth->desc_.format != graphics::Format::D32Float) [[unlikely]] return fail(GdFailure::BadPass);
        if (color && depth && (color->desc_.extent.width != depth->desc_.extent.width || color->desc_.extent.height != depth->desc_.extent.height))
            [[unlikely]]
          return fail(GdFailure::BadPass);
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
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        in_pass = false;
        if (!emit_pass_end()) [[unlikely]] return false;
        break;
      case RecordedCommandType::BindPipeline: {
        const IntelXeLpGdPipeline* p = static_cast<const IntelXeLpGdPipeline*>(c.pipeline);
        if (p && !pipelines_.contains(p)) [[unlikely]] return fail(GdFailure::BadDraw);
        pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelXeLpGdBuffer* b = static_cast<IntelXeLpGdBuffer*>(c.buffer);
        if (c.unit != 0) [[unlikely]] return fail(GdFailure::Unsupported);
        if (b && !buffers_.contains(b)) [[unlikely]] return fail(GdFailure::BadDraw);
        vertex_buffer = b;
        vertex_offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelXeLpGdBuffer* b = static_cast<IntelXeLpGdBuffer*>(c.buffer);
        if (b && !buffers_.contains(b)) [[unlikely]] return fail(GdFailure::BadDraw);
        index_buffer = b;
        index_offset = c.offset;
        index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants:
        if (!all_constants.try_subview(c.constants_offset, c.constants_size, &constants)) [[unlikely]] return fail(GdFailure::NotRecorded);
        break;
      case RecordedCommandType::BindTexture: {
        IntelXeLpGdImage* image = static_cast<IntelXeLpGdImage*>(c.image);
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        if (image && (!images_.contains(image) || !(image->desc_.usage & graphics::kImageSampled))) [[unlikely]] return fail(GdFailure::TextureRefused);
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
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
        if (!triangles) [[unlikely]] return fail(GdFailure::Unsupported);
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
          if (!vertex_buffer || vertex_offset >= vertex_buffer->size_) [[unlikely]] return fail(GdFailure::BadDraw);
          d.vb_address = vertex_buffer->memory_.gpu + vertex_offset;
          d.vb_size = vertex_buffer->size_ - vertex_offset;
          if (d.vb_size > 0xFFFFFFFFu) d.vb_size = 0xFFFFFFFFu;
        }
        d.indexed = indexed;
        if (indexed) {
          const uint32_t bytes = index_type == graphics::IndexType::Uint32 ? 4 : 2;
          if (!index_buffer || index_offset >= index_buffer->size_ || (index_offset % bytes) != 0) [[unlikely]] return fail(GdFailure::BadDraw);
          d.ib_address = index_buffer->memory_.gpu + index_offset;
          d.ib_size = index_buffer->size_ - index_offset;
          if (d.ib_size > 0xFFFFFFFFu) d.ib_size = 0xFFFFFFFFu;
          d.index_format = bytes == 4 ? kIndexDword : kIndexWord;
          d.base_vertex = c.vertex_offset;
        }
        d.count = c.count;
        d.first = c.first;
        d.instances = c.instance_count;
        d.first_instance = c.first_instance;
        d.cull = pipeline->cull_ == graphics::CullMode::Back ? kCullBack : pipeline->cull_ == graphics::CullMode::Front ? kCullFront : kCullNone;
        d.front_ccw = pipeline->front_ == graphics::FrontFace::CounterClockwise;
        d.depth_test = pipeline->depth_test_;
        d.depth_write = pipeline->depth_write_;
        d.depth_func = d.depth_test ? pkt::enum_3d_compare_function::kLEQUAL : pkt::enum_3d_compare_function::kALWAYS;
        d.blend = pipeline->blend_;
        d.constants = constants;
        d.color = pass.color;
        d.depth = pass.depth;
        d.width = pass.width;
        d.height = pass.height;
        d.texture_count = pipeline->texture_count_;
        for (uint32_t u = 0; u < d.texture_count; ++u) {
          IntelXeLpGdImage* t = textures[u];
          if (!t || t == pass.color || t == pass.depth) [[unlikely]] return fail(GdFailure::TextureRefused);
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
        d.scratch = pipeline->scratch_.gpu;
        d.scratch_code = pipeline->scratch_code_;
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
        return fail(GdFailure::Unsupported);
      default:
        // The state of features the device does not offer (depth bounds, sample positions, shading rate ...) is ignored, as the
        // interface asks of a device without the feature.
        break;
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  return true;
}

bool IntelXeLpGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  IntelXeLpGdCommands* c = static_cast<IntelXeLpGdCommands*>(commands);
  if (!ready_ || !commands || !recorders_.contains(c) || !c->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  const bool ok = run_commands(*c) && flush_batch();
  if (!ok) [[unlikely]] {
    // The batch being written is dropped; what ran before it stays done.
    batch_open_ = false;
    return false;
  }
  return true;
}

}  // namespace hardware::intel_xelp

#endif  // INTEL_XELP_3D_DEVICE
