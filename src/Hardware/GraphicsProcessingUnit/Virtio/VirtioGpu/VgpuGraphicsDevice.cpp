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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGraphicsDevice.hpp"
#if defined(__x86_64__)
#include "Graphics/Graphics3D/Virgl/VirglProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

namespace hardware::virtio_gpu {

using namespace graphics;
namespace gv = graphics::virgl;

namespace {

// virgl formats (VirglCaps companion).
constexpr uint32_t kVirglB8g8r8a8Unorm = 1, kVirglZ32Float = 18, kVirglR8Unorm = 64, kVirglR8g8b8a8Unorm = 67;
constexpr uint32_t kVirglR32Float = 28;   // R32_FLOAT .. R32G32B32A32_FLOAT are 28 .. 31
// virgl bind flags (VirglCaps companion).
constexpr uint32_t kBindDepthStencil = 1, kBindRenderTarget = 2, kBindSamplerView = 8, kBindVertexBuffer = 0x10, kBindIndexBuffer = 0x20;
constexpr uint32_t kMipFilterNone = 2;   // PIPE_TEX_MIPFILTER_NONE

inline uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

// The virgl format of an image format this device makes, 0 for the others.
uint32_t image_format(Format f) {
  switch (f) {
    case Format::B8G8R8A8Unorm: return kVirglB8g8r8a8Unorm;
    case Format::R8G8B8A8Unorm: return kVirglR8g8b8a8Unorm;
    case Format::D32Float: return kVirglZ32Float;
    default: return 0;
  }
}

// 0xAARRGGBB <-> the four bytes of a texel in memory. B8G8R8A8 is B, G, R, A in memory (the word itself on a little-endian guest);
// R8G8B8A8 has red and blue the other way.
inline uint32_t texel_from_argb(uint32_t argb, bool rgba) {
  const uint32_t swapped = (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16);
  return rgba ? swapped : argb;
}
inline uint32_t argb_from_texel(uint32_t texel, bool rgba) { return texel_from_argb(texel, rgba); }   // (the swap is its own inverse)

// Sampler state S0 (VirglProtocol companion): wrap s/t/r, min image filter, min mip filter, mag image filter.
inline uint32_t sampler_s0(uint32_t wrap_s, uint32_t wrap_t, uint32_t filter) {
  return wire::virgl::ObjSampleStateS0WrapS(wrap_s) | wire::virgl::ObjSampleStateS0WrapT(wrap_t) |
         wire::virgl::ObjSampleStateS0WrapR(gv::kWrapClampToEdge) | wire::virgl::ObjSampleStateS0MinImgFilter(filter) |
         wire::virgl::ObjSampleStateS0MinMipFilter(kMipFilterNone) | wire::virgl::ObjSampleStateS0MagImgFilter(filter);
}

// The blend dword of one render target (VirglProtocol companion, OBJ_BLEND_S2).
uint32_t blend_word(const GraphicsPipelineDesc& desc) {
  if (desc.blend.custom) {
    const BlendState& b = desc.blend;
    return wire::virgl::ObjBlendS2RtBlendEnable(b.enable ? 1 : 0) | wire::virgl::ObjBlendS2RtRgbFunc(static_cast<uint32_t>(b.color_op)) |
           wire::virgl::ObjBlendS2RtRgbSrcFactor(gv::kBlendFactors[static_cast<uint32_t>(b.src_color)]) |
           wire::virgl::ObjBlendS2RtRgbDstFactor(gv::kBlendFactors[static_cast<uint32_t>(b.dst_color)]) |
           wire::virgl::ObjBlendS2RtAlphaFunc(static_cast<uint32_t>(b.alpha_op)) |
           wire::virgl::ObjBlendS2RtAlphaSrcFactor(gv::kBlendFactors[static_cast<uint32_t>(b.src_alpha)]) |
           wire::virgl::ObjBlendS2RtAlphaDstFactor(gv::kBlendFactors[static_cast<uint32_t>(b.dst_alpha)]) |
           wire::virgl::ObjBlendS2RtColormask(b.write_mask & 0xFu);
  }
  if (desc.alpha_blend)
    return wire::virgl::ObjBlendS2RtBlendEnable(1) | wire::virgl::ObjBlendS2RtRgbFunc(gv::kBlendAdd) |
           wire::virgl::ObjBlendS2RtRgbSrcFactor(gv::kBlendFactorSrcAlpha) | wire::virgl::ObjBlendS2RtRgbDstFactor(gv::kBlendFactorInvSrcAlpha) |
           wire::virgl::ObjBlendS2RtAlphaFunc(gv::kBlendAdd) | wire::virgl::ObjBlendS2RtAlphaSrcFactor(gv::kBlendFactorSrcAlpha) |
           wire::virgl::ObjBlendS2RtAlphaDstFactor(gv::kBlendFactorInvSrcAlpha) | wire::virgl::ObjBlendS2RtColormask(0xF);
  return wire::virgl::ObjBlendS2RtColormask(0xF);
}

bool valid_blend(const BlendState& b) {
  if (!b.custom) return true;
  const bool factors = static_cast<uint32_t>(b.src_color) < kBlendFactorCount && static_cast<uint32_t>(b.dst_color) < kBlendFactorCount &&
                       static_cast<uint32_t>(b.src_alpha) < kBlendFactorCount && static_cast<uint32_t>(b.dst_alpha) < kBlendFactorCount;
  const bool ops = static_cast<uint32_t>(b.color_op) <= static_cast<uint32_t>(BlendOp::Max) &&
                   static_cast<uint32_t>(b.alpha_op) <= static_cast<uint32_t>(BlendOp::Max);
  return factors && ops && !b.uses_dual_source();   // (Src1 factors: kFeature2DualSourceBlend, not offered)
}

// What a pipeline asks for that this device does not offer (see the header): false refuses it.
bool pipeline_supported(const GraphicsPipelineDesc& d) {
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0) return false;
  if (d.tessellation_stores || d.geometry_stores || d.vertex_stores || d.fragment_stores) return false;
  if (d.color_target_count != 1 || d.independent_blend || d.multisample || d.alpha_to_coverage) return false;
  if (d.stencil.enable || d.separate_back_stencil || d.fill_mode != FillMode::Solid || d.separate_back_fill) return false;
  if (d.depth_bias.enabled() || d.depth_bias_modes != 0 || d.depth_bias_slope != 0.0f || d.depth_bias_units != 0.0f || !d.depth_clip) return false;
  if (d.logic_op_enable || d.line_mode != LineMode::Aliased || d.forced_samples != 0 || d.provoking_last || d.points.enable) return false;
  if (d.clip_distances != 0 || d.cull_distances != 0 || d.conservative) return false;
  if (static_cast<uint32_t>(d.depth_compare) > static_cast<uint32_t>(CompareOp::Always)) return false;
  if (static_cast<uint32_t>(d.cull_mode) > static_cast<uint32_t>(CullMode::Front)) return false;
  return valid_blend(d.blend);
}

bool module_supported(const ShaderModuleDesc& d) {
  if (d.stage != ShaderStage::Vertex && d.stage != ShaderStage::Fragment) return false;
  if (!d.tgsi || d.sampler_constants || d.rasterizer_ordered || d.writes_point_size || d.sample_shading || d.writes_coverage) return false;
  if (d.position_location != kAtCentre) return false;
  for (uint8_t mode : d.interpolation)
    if (mode != 0) return false;   // (kFeature3InterpolationModes)
  const TgsiBindings& b = d.tgsi_bindings;
  return b.storage_count == 0 && b.image_count == 0 && b.texel_count == 0 && b.constant_buffers == 0;
}

}  // namespace

// The live element of `hive` that the interface pointer `p` names, or null (a pointer of another device, one already destroyed, null).
// Only the address is compared: the object behind a foreign pointer is never accessed or cast as one of ours. Every class in these hives
// derives from exactly one interface, non-virtually, so the interface is its primary base and shares its address (Itanium C++ ABI); the
// reinterpret_cast computes that address without touching the object, and the hive confirms it is a live element before it is used.
template <typename T, typename B>
static T* own(Hive<T>& hive, const B* p) {
  static_assert(__is_base_of(B, T), "an element of the hive derives from the interface");
  ObjectCursor cursor;
  if (!p || !hive.cursor_of(reinterpret_cast<const T*>(p), &cursor)) return nullptr;
  return hive.element(cursor);
}

uint32_t VgpuGraphicsDevice::token_bound(uint64_t bytes) {
  constexpr uint64_t kHeader = 32, kLimit = 0x7FFFFFFF;
  return bytes > kLimit - kHeader ? static_cast<uint32_t>(kLimit) : static_cast<uint32_t>(bytes + kHeader);
}

VgpuGraphicsDevice::VgpuGraphicsDevice(VgpuDevice& device, VgpuContexts& contexts, VgpuResources& resources, VgpuCapsets& capsets,
                                       VgpuDisplay* display, allocators::IAllocator& allocator)
    : device_(device), contexts_(contexts), resources_(resources), capsets_(capsets), display_(display), allocator_(allocator),
      buffers_(allocator), images_(allocator), shaders_(allocator), pipelines_(allocator), commands_(allocator), held_(allocator) {}

VgpuGraphicsDevice::~VgpuGraphicsDevice() {
  // Everything still alive is released with its commands while the device runs (device_reset() already dropped it otherwise).
  commands_.clear();
  while (pipelines_.count()) {
    ObjectCursor c;
    if (!pipelines_.first(&c)) break;
    destroy_pipeline(pipelines_.element(c));
  }
  while (shaders_.count()) {
    ObjectCursor c;
    if (!shaders_.first(&c)) break;
    destroy_shader_module(shaders_.element(c));
  }
  while (images_.count()) {
    ObjectCursor c;
    if (!images_.first(&c)) break;
    destroy_image(images_.element(c));
  }
  while (buffers_.count()) {
    ObjectCursor c;
    if (!buffers_.first(&c)) break;
    destroy_buffer(buffers_.element(c));
  }
  if (ready_) {
    for (uint32_t i = 0; i < sampler_state_count_; ++i) (void)destroy_object(wire::virgl::kObjectSamplerState, sampler_states_[i].handle);
    (void)flush(true);
    (void)contexts_.destroy(ctx_);
  }
}

VgpuGraphicsDevice::Init VgpuGraphicsDevice::initialize() {
  if (ready_) return Init::Ok;
  if (!device_.has(feature::kVirgl)) [[unlikely]] return Init::NoVirgl;
  if (vgpu_read_virgl_caps(capsets_, caps_) != VgpuCapsets::Result::Ok) [[unlikely]] return Init::NoCaps;
  VgpuContextParams params;
  params.debug_name = StringView("tcos-graphics", 13);
  uint32_t ctx = 0;
  if (contexts_.create(params, &ctx) != VgpuStatus::Ok) [[unlikely]] return Init::NoContext;
  stream_.emplace(allocator_, caps_, kSubContext);
  if (!stream_.value().initialize()) [[unlikely]] {
    stream_.reset();
    (void)contexts_.destroy(ctx);
    return Init::NoMemory;
  }
  ctx_ = ctx;
  ready_ = true;
  // Sub-context 1 (section 11): the first buffer's SET_SUB_CTX names it before it exists, which the host ignores; every later buffer starts
  // with it, so the next commands run in it.
  if (!emit([&] { return stream_.value().create_sub_ctx(kSubContext); }) || !flush(true)) [[unlikely]] {
    ready_ = false;
    stream_.reset();
    (void)contexts_.destroy(ctx);
    ctx_ = 0;
    return Init::Refused;
  }
  failure_ = VgpuGraphicsFailure::None;
  return Init::Ok;
}

void VgpuGraphicsDevice::device_reset() {
  ready_ = false;
  ctx_ = 0;
  sampler_state_count_ = 0;
  stream_.reset();
  // Host objects and resources are gone with the device; the objects keep their memory for their destroy calls, which then send nothing.
  for (Buffer& b : buffers_) {
    b.id_ = 0;
    b.backing_.release();
  }
  for (Image& i : images_) {
    i.id_ = i.surface_ = i.view_ = 0;
    i.backing_.release();
  }
  for (Shader& s : shaders_) s.handle_ = 0;
  held_.clear();   // (backings of resources whose UNREF timed out: the reset device holds none)
  for (Pipeline& p : pipelines_) p.blend = p.dsa = p.rasterizer = p.elements = p.vertex_shader = p.fragment_shader = 0;
}

DeviceInfo VgpuGraphicsDevice::info() const {
  // (limits: the kBase values - 4 attributes, 4 varyings, 2 texture units, 1 vertex buffer -; one colour target, no multisampling)
  return DeviceInfo{"virtio-gpu (virgl)", DeviceKind::VirtualGpu, true, kPushConstantBytes, kFeatureBlendState, 0, DeviceLimits{}, true, 0, 0, 0, false};
}

uint32_t VgpuGraphicsDevice::max_image_dimension() const {
  const uint32_t host = caps_.max_texture_2d_size();
  return host != 0 && host < kMaxDimension ? host : kMaxDimension;
}

// --- The stream

template <typename F>
bool VgpuGraphicsDevice::emit(F&& encode) {
  if (!ready_) [[unlikely]] {
    fail(VgpuGraphicsFailure::NotReady);
    return false;
  }
  VgpuVirglStatus status = encode();
  if (status == VgpuVirglStatus::Full) {
    if (!flush(false)) [[unlikely]] return false;
    status = encode();
  }
  if (status != VgpuVirglStatus::Ok) [[unlikely]] {
    fail(VgpuGraphicsFailure::Stream);
    return false;
  }
  return true;
}

bool VgpuGraphicsDevice::flush(bool wait) {
  if (!ready_) [[unlikely]] {
    fail(VgpuGraphicsFailure::NotReady);
    return false;
  }
  VgpuVirglStatus status = VgpuVirglStatus::Ok;
  const uint64_t fence = stream_.value().flush(contexts_, ctx_, -1, wait, &status);
  if (status != VgpuVirglStatus::Ok) [[unlikely]] {
    stream_.value().discard();
    fail(VgpuGraphicsFailure::Submit);
    return false;
  }
  if (wait && fence != 0 && contexts_.wait(fence, kWaitUs) != VgpuStatus::Ok) [[unlikely]] {
    fail(VgpuGraphicsFailure::Wait);
    return false;
  }
  return true;
}

uint32_t VgpuGraphicsDevice::new_handle() {
  const uint32_t h = next_handle_;
  next_handle_ = h == 0xFFFFFFFFu ? 0 : h + 1;   // (0 once spent: nothing more is made)
  return h;
}

bool VgpuGraphicsDevice::destroy_object(uint32_t object, uint32_t handle) {
  if (handle == 0 || !ready_) return true;
  return emit([&] { return stream_.value().destroy_object(object, handle); });
}

// --- Resources

uint32_t VgpuGraphicsDevice::create_resource(const VgpuResources::Create3d& desc_in, uint64_t bytes, driver::DmaBuffer& backing) {
  if (!ready_) [[unlikely]] {
    fail(VgpuGraphicsFailure::NotReady);
    return 0;
  }
  if (!backing.allocate(allocator_, bytes, 4096)) [[unlikely]] return 0;
  VgpuResources::Create3d desc = desc_in;
  desc.id = resources_.allocate_id();
  desc.ctx = ctx_;
  if (desc.id == 0) [[unlikely]] {
    backing.release();
    return 0;
  }
  const VgpuMemoryEntry entry{backing.bus(), static_cast<uint32_t>(backing.size())};
  const VgpuStatus created = resources_.create_3d_backed(desc, ArrayView<const VgpuMemoryEntry>(&entry, 1));
  if (created != VgpuStatus::Ok) [[unlikely]] {
    if (created == VgpuStatus::Timeout) (void)resources_.retire(static_cast<driver::DmaBuffer&&>(backing));
    backing.release();
    return 0;
  }
  if (contexts_.attach_resource(ctx_, desc.id) != VgpuStatus::Ok) [[unlikely]] {
    release_resource(desc.id, backing);
    return 0;
  }
  return desc.id;
}

void VgpuGraphicsDevice::release_resource(uint32_t id, driver::DmaBuffer& backing) {
  if (id != 0 && ready_) {
    const VgpuStatus dropped = resources_.unref(id);   // (the host detaches it from the context)
    if (dropped == VgpuStatus::Timeout) [[unlikely]] {
      // The device may still read the backing: it is kept until the device is reset, by the resource layer or else here.
      if (!resources_.retire(static_cast<driver::DmaBuffer&&>(backing)) && !held_.emplace(static_cast<driver::DmaBuffer&&>(backing))) [[unlikely]]
        ++lost_backings_;   // (no memory for even a record of it: the release below cannot be avoided; counted for the status)
    }
  }
  backing.release();
}

IBuffer* VgpuGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = kBufferVertex | kBufferIndex;
  if (size == 0 || size > kMaxBufferBytes || (usage & ~kTaken) != 0 || usage == 0) [[unlikely]] return nullptr;
  Buffer* b = buffers_.emplace(*this, size);
  if (!b) [[unlikely]] return nullptr;
  VgpuResources::Create3d desc;
  desc.target = gv::kTargetBuffer;
  desc.format = kVirglR8Unorm;
  desc.bind = ((usage & kBufferVertex) ? kBindVertexBuffer : 0u) | ((usage & kBufferIndex) ? kBindIndexBuffer : 0u);
  desc.width = static_cast<uint32_t>(size);
  desc.height = desc.depth = desc.array_size = 1;
  b->id_ = create_resource(desc, size, b->backing_);
  if (b->id_ == 0) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void VgpuGraphicsDevice::destroy_buffer(IBuffer* buffer) {
  // (the address alone is compared: a pointer that is not one of ours is ignored)
  Buffer* b = own(buffers_, buffer);
  if (!b) [[unlikely]] return;
  release_resource(b->id_, b->backing_);
  (void)buffers_.erase(b);
}

void VgpuGraphicsDevice::Buffer::unmap_range(uint64_t offset, uint64_t size, bool others_unused) {
  (void)others_unused;
  if (offset >= size_ || size == 0 || id_ == 0) return;
  const uint64_t length = size > size_ - offset ? size_ - offset : size;
  const ConstByteView range = backing_.view().subview(offset, length);
  driver::dma_clean(range);
  VgpuTransfer3d t;
  t.ctx = device_->ctx_;
  t.resource = id_;
  t.box = {static_cast<uint32_t>(offset), 0, 0, static_cast<uint32_t>(length), 1, 1};
  t.offset = offset;
  upload_failed_ = device_->contexts_.transfer_to_host_3d(t) != VgpuStatus::Ok;
  if (upload_failed_) [[unlikely]] device_->fail(VgpuGraphicsFailure::Transfer);
}

IImage* VgpuGraphicsDevice::create_image(const ImageDesc& desc) {
  const uint32_t format = image_format(desc.format);
  const bool depth = desc.format == Format::D32Float;
  constexpr uint32_t kTaken = kImageColorAttachment | kImageDepthAttachment | kImagePresent | kImageSampled;
  if (format == 0 || (desc.usage & ~kTaken) != 0 || desc.usage == 0) [[unlikely]] return nullptr;
  if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.width > max_image_dimension() ||
      desc.extent.height > max_image_dimension()) [[unlikely]]
    return nullptr;
  if (desc.kind != TextureKind::Texture2D || desc.mip_levels != 1 || desc.samples != 1 || desc.stencil || desc.centre_samples) [[unlikely]]
    return nullptr;
  // A depth image is a depth attachment and nothing else (sampled depth is DeviceLimits::sampled_depth, not offered); a colour image is not.
  if (depth ? desc.usage != kImageDepthAttachment : (desc.usage & kImageDepthAttachment) != 0) [[unlikely]] return nullptr;
  using Mask = VgpuVirglCaps::Mask;
  if (depth && !caps_.format_supported(Mask::DepthStencil, format)) [[unlikely]] return nullptr;
  if ((desc.usage & kImageColorAttachment) && !caps_.format_supported(Mask::Render, format)) [[unlikely]] return nullptr;
  if ((desc.usage & kImageSampled) && !caps_.format_supported(Mask::Sampler, format)) [[unlikely]] return nullptr;
  Image* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  VgpuResources::Create3d c;
  c.target = gv::kTargetTexture2d;
  c.format = format;
  c.bind = (depth ? kBindDepthStencil : 0u) | ((desc.usage & kImageColorAttachment) ? kBindRenderTarget : 0u) |
           ((desc.usage & kImageSampled) ? kBindSamplerView : 0u);
  c.width = desc.extent.width;
  c.height = desc.extent.height;
  c.depth = c.array_size = 1;
  image->virgl_format_ = format;
  image->id_ = create_resource(c, uint64_t{desc.extent.width} * desc.extent.height * 4, image->backing_);
  bool ok = image->id_ != 0;
  if (ok && (desc.usage & (kImageColorAttachment | kImageDepthAttachment))) {
    image->surface_ = new_handle();
    ok = image->surface_ != 0 && emit([&] { return stream_.value().create_surface(image->surface_, image->id_, format, 0, 0, 0); });
  }
  if (ok && (desc.usage & kImageSampled)) {
    VgpuVirglSamplerView v;
    v.handle = image->view_ = new_handle();
    v.resource = image->id_;
    v.format = format;
    v.target = gv::kTargetTexture2d;
    ok = v.handle != 0 && emit([&] { return stream_.value().create_sampler_view(v); });
  }
  if (!ok) [[unlikely]] {
    destroy_image(image);
    return nullptr;
  }
  return image;
}

void VgpuGraphicsDevice::destroy_image(IImage* image) {
  Image* i = own(images_, image);
  if (!i) [[unlikely]] return;
  if (i->id_ != 0 && ready_) {
    (void)destroy_object(wire::virgl::kObjectSurface, i->surface_);
    (void)destroy_object(wire::virgl::kObjectSamplerView, i->view_);
    (void)flush(true);   // the objects go before the resource they name
  }
  release_resource(i->id_, i->backing_);
  (void)images_.erase(i);
}

ConstByteView VgpuGraphicsDevice::Image::row(uint32_t y) const {
  const uint64_t pitch = uint64_t{desc_.extent.width} * 4;
  ConstByteView out;
  if (!ConstByteView(backing_.view()).try_subview(uint64_t{y} * pitch, pitch, &out)) [[unlikely]] return ConstByteView();
  return out;
}

bool VgpuGraphicsDevice::Image::fetch() {
  if (id_ == 0 || !device_->ready_) [[unlikely]] return false;
  VgpuTransfer3d t;
  t.ctx = device_->ctx_;
  t.resource = id_;
  t.box = {0, 0, 0, desc_.extent.width, desc_.extent.height, 1};
  const ConstByteView bytes = ConstByteView(backing_.view()).first(uint64_t{desc_.extent.width} * desc_.extent.height * 4);
  if (device_->contexts_.transfer_from_host_3d(t, bytes) != VgpuStatus::Ok) [[unlikely]] {
    device_->fail(VgpuGraphicsFailure::Transfer);
    return false;
  }
  return true;
}

bool VgpuGraphicsDevice::Image::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (is_depth() || out.size() < count) [[unlikely]] return false;
  if (!fetch()) [[unlikely]] return false;
  ArrayView<const uint32_t> texels;
  if (!ConstByteView(backing_.view()).first(count * 4).try_cast<const uint32_t>(&texels)) [[unlikely]] return false;   // (page aligned)
  const bool rgba = desc_.format == Format::R8G8B8A8Unorm;
  for (uint64_t i = 0; i < count; ++i) out[i] = argb_from_texel(texels[i], rgba);
  return true;
}

bool VgpuGraphicsDevice::Image::send(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  const uint64_t pitch = uint64_t{desc_.extent.width} * 4;
  driver::dma_clean(ConstByteView(backing_.view()).subview(uint64_t{y} * pitch, uint64_t{height} * pitch));
  VgpuTransfer3d t;
  t.ctx = device_->ctx_;
  t.resource = id_;
  t.box = {x, y, 0, width, height, 1};
  t.offset = uint64_t{y} * pitch + uint64_t{x} * 4;
  if (device_->contexts_.transfer_to_host_3d(t) != VgpuStatus::Ok) [[unlikely]] {
    device_->fail(VgpuGraphicsFailure::Transfer);
    return false;
  }
  return true;
}

bool VgpuGraphicsDevice::Image::write_pixels(ArrayView<const uint32_t> pixels) {
  return write_rect(Rect2D{0, 0, desc_.extent.width, desc_.extent.height}, pixels, desc_.extent.width);
}

bool VgpuGraphicsDevice::Image::write_rect(const Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) {
  if (is_depth() || id_ == 0) [[unlikely]] return false;
  if (area.x < 0 || area.y < 0 || area.width == 0 || area.height == 0 || pitch < area.width) [[unlikely]] return false;
  const uint32_t x = static_cast<uint32_t>(area.x), y = static_cast<uint32_t>(area.y);
  if (x >= desc_.extent.width || area.width > desc_.extent.width - x || y >= desc_.extent.height || area.height > desc_.extent.height - y)
    [[unlikely]]
    return false;
  if (pixels.size() < uint64_t{area.height - 1} * pitch + area.width) [[unlikely]] return false;
  ArrayView<uint32_t> texels;
  if (!backing_.view().try_cast<uint32_t>(&texels)) [[unlikely]] return false;   // (page aligned, a multiple of 4 bytes)
  const bool rgba = desc_.format == Format::R8G8B8A8Unorm;
  for (uint32_t row = 0; row < area.height; ++row) {
    const ArrayView<const uint32_t> from = pixels.subview(uint64_t{row} * pitch, area.width);
    const ArrayView<uint32_t> to = texels.subview(uint64_t{y + row} * desc_.extent.width + x, area.width);
    for (uint64_t i = 0; i < from.size(); ++i) to[i] = texel_from_argb(from[i], rgba);
  }
  return send(x, y, area.width, area.height);
}

// --- Shaders and pipelines

IShaderModule* VgpuGraphicsDevice::create_shader_module(const ShaderModuleDesc& desc) {
  if (!module_supported(desc) || !ready_) [[unlikely]] return nullptr;
  uint64_t length = 0;
  while (desc.tgsi[length] != 0) ++length;   // (a NUL-terminated text, the interface's contract)
  if (length == 0) [[unlikely]] return nullptr;
  const StringView text(desc.tgsi, length);
  VgpuVirglShader shader;
  shader.handle = new_handle();
  shader.stage = desc.stage == ShaderStage::Vertex ? wire::virgl::kShaderVertex : wire::virgl::kShaderFragment;
  shader.num_tokens = token_bound(length);
  shader.text = text;
  if (shader.handle == 0) [[unlikely]] return nullptr;
  uint32_t sent = 0;
  for (;;) {
    const VgpuVirglStatus status = stream_.value().create_shader(shader, &sent);
    if (status == VgpuVirglStatus::Ok) break;
    if (status != VgpuVirglStatus::Full || !flush(false)) [[unlikely]] {
      if (status != VgpuVirglStatus::Full) fail(VgpuGraphicsFailure::Stream);
      if (sent != 0) (void)destroy_object(wire::virgl::kObjectShader, shader.handle);   // (packets already sent)
      return nullptr;
    }
  }
  Shader* s = shaders_.emplace(desc.stage, shader.handle, desc.tgsi_gl);
  if (!s) [[unlikely]] {
    (void)destroy_object(wire::virgl::kObjectShader, shader.handle);
    return nullptr;
  }
  return s;
}

void VgpuGraphicsDevice::destroy_shader_module(IShaderModule* module) {
  Shader* s = own(shaders_, module);
  if (!s) [[unlikely]] return;
  (void)destroy_object(wire::virgl::kObjectShader, s->handle_);
  (void)shaders_.erase(s);
}

IPipeline* VgpuGraphicsDevice::create_graphics_pipeline(const GraphicsPipelineDesc& desc) {
  if (!ready_ || !pipeline_supported(desc)) [[unlikely]] return nullptr;
  const Shader* vs = own(shaders_, desc.vertex_shader);
  const Shader* fs = own(shaders_, desc.fragment_shader);
  if (!vs || !fs) [[unlikely]] return nullptr;
  if (vs->stage_ != ShaderStage::Vertex || fs->stage_ != ShaderStage::Fragment || vs->handle_ == 0 || fs->handle_ == 0) [[unlikely]] return nullptr;
  const DeviceLimits limits;
  const uint32_t host_attributes = caps_.max_vertex_attribs();
  if (desc.attribute_count > limits.vertex_attributes || (host_attributes != 0 && desc.attribute_count > host_attributes)) [[unlikely]] return nullptr;
  if (desc.varying_count > limits.varyings || desc.texture_count > limits.texture_units) [[unlikely]] return nullptr;
  // Vertex elements: element n feeds input n of the vertex shader, so the locations must be 0 .. count - 1, each once.
  VgpuVirglVertexElement elements[kMaxVertexAttributes];
  uint32_t seen = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const VertexAttribute& a = desc.attributes[i];
    const uint32_t f = static_cast<uint32_t>(a.format);
    if (a.location >= desc.attribute_count || (seen & (1u << a.location)) || a.slot != 0 || a.per_instance || f > 3) [[unlikely]] return nullptr;
    seen |= 1u << a.location;
    elements[a.location] = VgpuVirglVertexElement{a.offset, 0, 0, kVirglR32Float + f};
  }
  if (desc.attribute_count != 0 && desc.vertex_stride == 0) [[unlikely]] return nullptr;
  Pipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  p->vertex_shader = vs->handle_;
  p->fragment_shader = fs->handle_;
  p->vertex_stride = desc.vertex_stride;
  p->attribute_count = desc.attribute_count;
  p->texture_count = desc.texture_count;
  p->blend_constant = desc.blend.custom && desc.blend.uses_constant();
  for (uint32_t i = 0; i < 4; ++i) p->blend_color[i] = fbits(desc.blend.constant[i]);
  p->blend = new_handle();
  p->dsa = new_handle();
  p->rasterizer = new_handle();
  p->elements = desc.attribute_count ? new_handle() : 0;
  bool ok = p->blend && p->dsa && p->rasterizer && (p->elements || desc.attribute_count == 0);
  // BLEND: S0 0 (no independent blend, logic op, dither, alpha to coverage), S1 0, the render targets (one used; the host uses target 0's
  // state for all without independent blend).
  uint32_t blend[10] = {};
  blend[2] = blend_word(desc);
  // DSA: depth enable, write mask and function (CompareOp is numbered as PIPE_FUNC); no stencil, no alpha test.
  const uint32_t func = desc.blend.custom ? static_cast<uint32_t>(desc.depth_compare) : gv::kFuncLequal;
  const uint32_t dsa[4] = {wire::virgl::ObjDsaS0DepthEnable(desc.depth_test ? 1 : 0) | wire::virgl::ObjDsaS0DepthWritemask(desc.depth_write ? 1 : 0) |
                               wire::virgl::ObjDsaS0DepthFunc(desc.depth_test ? func : gv::kFuncAlways),
                           0, 0, 0};
  // RASTERIZER: depth clip with the 0..1 clip volume (Vulkan's), scissor on, GL's pixel centres and edge rule, the cull face and winding; a
  // flat varying takes the first vertex (Direct3D's leading vertex) unless the text is the GL translator's (GL's provoking vertex is the last).
  const uint32_t cull = desc.cull_mode == CullMode::None ? gv::kFaceNone : desc.cull_mode == CullMode::Back ? gv::kFaceBack : gv::kFaceFront;
  const uint32_t s0 = wire::virgl::ObjRsS0DepthClip(1) | wire::virgl::ObjRsS0ClipHalfz(1) | wire::virgl::ObjRsS0FlatshadeFirst(fs->gl_text_ ? 0 : 1) |
                      wire::virgl::ObjRsS0CullFace(cull) | wire::virgl::ObjRsS0Scissor(1) |
                      wire::virgl::ObjRsS0FrontCcw(desc.front_face == FrontFace::CounterClockwise ? 1 : 0) |
                      wire::virgl::ObjRsS0HalfPixelCenter(1) | wire::virgl::ObjRsS0BottomEdgeRule(1);
  const uint32_t rasterizer[8] = {s0, fbits(1.0f), 0, 0, fbits(1.0f), 0, 0, 0};
  ok = ok && emit([&] { return stream_.value().create_object(wire::virgl::kObjectBlend, p->blend, ArrayView<const uint32_t>(blend)); });
  ok = ok && emit([&] { return stream_.value().create_object(wire::virgl::kObjectDsa, p->dsa, ArrayView<const uint32_t>(dsa)); });
  ok = ok && emit([&] { return stream_.value().create_object(wire::virgl::kObjectRasterizer, p->rasterizer, ArrayView<const uint32_t>(rasterizer)); });
  if (ok && p->elements)
    ok = emit([&] {
      return stream_.value().create_vertex_elements(p->elements, ArrayView<const VgpuVirglVertexElement>(elements, desc.attribute_count));
    });
  if (!ok) [[unlikely]] {
    destroy_pipeline(p);
    return nullptr;
  }
  return p;
}

void VgpuGraphicsDevice::destroy_pipeline(IPipeline* pipeline) {
  Pipeline* p = own(pipelines_, pipeline);
  if (!p) [[unlikely]] return;
  (void)destroy_object(wire::virgl::kObjectBlend, p->blend);
  (void)destroy_object(wire::virgl::kObjectDsa, p->dsa);
  (void)destroy_object(wire::virgl::kObjectRasterizer, p->rasterizer);
  (void)destroy_object(wire::virgl::kObjectVertexElements, p->elements);
  (void)pipelines_.erase(p);
}

ICommandBuffer* VgpuGraphicsDevice::create_command_buffer() { return commands_.emplace(allocator_); }

void VgpuGraphicsDevice::destroy_command_buffer(ICommandBuffer* commands) {
  Commands* c = own(commands_, commands);
  if (!c) [[unlikely]] return;
  (void)commands_.erase(c);
}

uint32_t VgpuGraphicsDevice::sampler_state(const SamplerDesc& s) {
  // Without kFeatureAddressModes only Repeat and ClampToEdge; one level, so the mip filter is never used; no comparison, anisotropy,
  // custom border, separate filters, reductions, unnormalized coordinates or stencil views (features not offered).
  auto wrap = [](AddressMode m, uint32_t* out) {
    *out = m == AddressMode::Repeat ? gv::kWrapRepeat : gv::kWrapClampToEdge;
    return m == AddressMode::Repeat || m == AddressMode::ClampToEdge;
  };
  uint32_t ws = 0, wt = 0;
  const bool plain = s.compare == CompareOp::Never && s.max_anisotropy <= 1 && !s.custom_border && !s.stencil && sampler_features2(s) == 0;
  if (!wrap(s.address_u, &ws) || !wrap(s.address_v, &wt) || !plain || static_cast<uint32_t>(s.filter) > 1) [[unlikely]] {
    fail(VgpuGraphicsFailure::BadSampler);
    return 0;
  }
  SamplerKey key;
  key.s0 = sampler_s0(ws, wt, s.filter == Filter::Linear ? gv::kFilterLinear : gv::kFilterNearest);
  key.lod[0] = fbits(s.lod_bias);
  key.lod[1] = fbits(s.min_lod);
  key.lod[2] = fbits(s.max_lod);
  for (uint32_t i = 0; i < sampler_state_count_; ++i) {
    const SamplerKey& k = sampler_states_[i];
    if (k.s0 == key.s0 && k.lod[0] == key.lod[0] && k.lod[1] == key.lod[1] && k.lod[2] == key.lod[2]) return k.handle;
  }
  if (sampler_state_count_ == kSamplerStates) [[unlikely]] {
    fail(VgpuGraphicsFailure::BadSampler);
    return 0;
  }
  key.handle = new_handle();
  const uint32_t state[8] = {key.s0, key.lod[0], key.lod[1], key.lod[2], 0, 0, 0, 0};   // border colour 0 (ClampToBorder is not offered)
  if (key.handle == 0 || !emit([&] { return stream_.value().create_object(wire::virgl::kObjectSamplerState, key.handle, ArrayView<const uint32_t>(state)); }))
    [[unlikely]]
    return 0;
  sampler_states_[sampler_state_count_++] = key;
  return key.handle;
}

// --- Submission

bool VgpuGraphicsDevice::submit(ICommandBuffer* commands) {
  Commands* c = own(commands_, commands);
  if (!c) [[unlikely]] {
    fail(VgpuGraphicsFailure::NotOurs);
    return false;
  }
  if (!ready_) [[unlikely]] {
    fail(VgpuGraphicsFailure::NotReady);
    return false;
  }
  failure_ = VgpuGraphicsFailure::None;
  if (!c->end() || !run(*c)) [[unlikely]] {
    if (failure_ == VgpuGraphicsFailure::None) fail(VgpuGraphicsFailure::Recording);
    // What was encoded before the failure still goes (the host state stays consistent with what the device believes); its result is
    // not waited for beyond the fence.
    (void)flush(true);
    return false;
  }
  return flush(true);
}

bool VgpuGraphicsDevice::run(Commands& commands) {
  VgpuVirglStream& s = stream_.value();
  const ConstByteView constants = commands.constants();
  bool in_pass = false;
  Extent2D extent;
  const Pipeline* pipeline = nullptr;
  Buffer* vertex = nullptr;
  uint64_t vertex_offset = 0;
  bool vertex_dirty = true, index_bound = false, textures_dirty = true;
  TextureBinding textures[kTextureUnits];
  auto failed = [&](VgpuGraphicsFailure why) {
    fail(why);
    return false;
  };
  for (const RecordedCommand& cmd : commands.commands()) {
    switch (cmd.type) {
      case RecordedCommandType::BeginRenderPass: {
        const RenderPassBegin& pass = cmd.pass;
        if (in_pass) [[unlikely]] return failed(VgpuGraphicsFailure::OutsidePass);
        Image* color = own(images_, pass.color);
        Image* depth = own(images_, pass.depth);
        if ((pass.color && !color) || (pass.depth && !depth)) [[unlikely]] return failed(VgpuGraphicsFailure::NotOurs);
        if (!color || color->surface_ == 0 || color->is_depth() || pass.color_target_count != 1) [[unlikely]] return failed(VgpuGraphicsFailure::BadPass);
        for (IImage* extra : pass.extra_colors)
          if (extra) [[unlikely]] return failed(VgpuGraphicsFailure::BadPass);
        extent = color->desc_.extent;
        if (depth && (!depth->is_depth() || depth->surface_ == 0 || depth->desc_.extent.width != extent.width ||
                      depth->desc_.extent.height != extent.height)) [[unlikely]]
          return failed(VgpuGraphicsFailure::BadPass);
        for (uint32_t i = 0; i <= kMaxColorTargets; ++i)
          if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return failed(VgpuGraphicsFailure::BadPass);
        const uint32_t cbuf = color->surface_;
        if (!emit([&] { return s.set_framebuffer_state(depth ? depth->surface_ : 0, ArrayView<const uint32_t>(&cbuf, 1)); })) [[unlikely]] return false;
        // Viewport and scissor: the whole target until the pass sets its own.
        const VgpuVirglViewport vp{{fbits(extent.width * 0.5f), fbits(extent.height * 0.5f), fbits(1.0f)},
                                   {fbits(extent.width * 0.5f), fbits(extent.height * 0.5f), fbits(0.0f)}};
        const VgpuVirglScissor sc{0, 0, extent.width, extent.height};
        if (!emit([&] { return s.set_viewport_states(0, ArrayView<const VgpuVirglViewport>(&vp, 1)); }) ||
            !emit([&] { return s.set_scissor_states(0, ArrayView<const VgpuVirglScissor>(&sc, 1)); })) [[unlikely]]
          return false;
        uint32_t buffers = pass.clear_color ? gv::kClearColor0 : 0u;
        buffers |= depth && pass.clear_depth ? gv::kClearDepth : 0u;
        if (buffers) {
          const uint32_t rgba[4] = {fbits(pass.clear_color_value.x), fbits(pass.clear_color_value.y), fbits(pass.clear_color_value.z),
                                    fbits(pass.clear_color_value.w)};
          const uint64_t depth_bits = __builtin_bit_cast(uint64_t, static_cast<double>(pass.clear_depth_value));
          if (!emit([&] { return s.clear(buffers, rgba, depth_bits, 0); })) [[unlikely]] return false;
        }
        in_pass = true;
        break;
      }
      case RecordedCommandType::EndRenderPass:
        if (!in_pass) [[unlikely]] return failed(VgpuGraphicsFailure::OutsidePass);
        in_pass = false;
        break;
      case RecordedCommandType::BindPipeline: {
        const Pipeline* p = own(pipelines_, cmd.pipeline);
        if (!p) [[unlikely]] return failed(VgpuGraphicsFailure::NotOurs);
        pipeline = p;
        bool ok = emit([&] { return s.bind_object(wire::virgl::kObjectBlend, p->blend); }) &&
                  emit([&] { return s.bind_object(wire::virgl::kObjectDsa, p->dsa); }) &&
                  emit([&] { return s.bind_object(wire::virgl::kObjectRasterizer, p->rasterizer); }) &&
                  emit([&] { return s.bind_shader(p->vertex_shader, wire::virgl::kShaderVertex); }) &&
                  emit([&] { return s.bind_shader(p->fragment_shader, wire::virgl::kShaderFragment); });
        if (ok && p->elements) ok = emit([&] { return s.bind_object(wire::virgl::kObjectVertexElements, p->elements); });
        if (ok && p->blend_constant) ok = emit([&] { return s.set_blend_color(p->blend_color); });
        if (!ok) [[unlikely]] return false;
        vertex_dirty = textures_dirty = true;   // (the stride and the texture count are the pipeline's)
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        Buffer* b = own(buffers_, cmd.buffer);
        if (cmd.unit != 0) [[unlikely]] return failed(VgpuGraphicsFailure::Unsupported);   // (one vertex buffer: DeviceLimits::vertex_buffers)
        if (cmd.buffer && !b) [[unlikely]] return failed(VgpuGraphicsFailure::NotOurs);
        if (cmd.offset > 0xFFFFFFFFu) [[unlikely]] return failed(VgpuGraphicsFailure::Unsupported);
        vertex = b;
        vertex_offset = cmd.offset;
        vertex_dirty = true;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        Buffer* b = own(buffers_, cmd.buffer);
        if (cmd.buffer && !b) [[unlikely]] return failed(VgpuGraphicsFailure::NotOurs);
        if (cmd.offset > 0xFFFFFFFFu) [[unlikely]] return failed(VgpuGraphicsFailure::Unsupported);
        const uint32_t size = cmd.index_type == IndexType::Uint16 ? 2 : 4;
        const uint32_t id = b ? b->id_ : 0;
        if (!emit([&] { return s.set_index_buffer(id, size, static_cast<uint32_t>(cmd.offset)); })) [[unlikely]] return false;
        index_bound = id != 0;
        break;
      }
      case RecordedCommandType::PushConstants: {
        ConstByteView bytes;
        if (cmd.constants_size > kPushConstantBytes || cmd.constants_size % 16 != 0 ||
            !constants.try_subview(cmd.constants_offset, cmd.constants_size, &bytes)) [[unlikely]]
          return failed(VgpuGraphicsFailure::Recording);
        uint32_t words[kPushConstantBytes / 4] = {};
        const uint32_t count = cmd.constants_size / 4;
        for (uint32_t i = 0; i < count; ++i)
          words[i] = uint32_t{bytes[i * 4]} | uint32_t{bytes[i * 4 + 1]} << 8 | uint32_t{bytes[i * 4 + 2]} << 16 | uint32_t{bytes[i * 4 + 3]} << 24;
        const ArrayView<const uint32_t> view(words, count);
        if (!emit([&] { return s.set_constant_buffer(wire::virgl::kShaderVertex, 0, view); }) ||
            !emit([&] { return s.set_constant_buffer(wire::virgl::kShaderFragment, 0, view); })) [[unlikely]]
          return false;
        break;
      }
      case RecordedCommandType::BindTexture: {
        Image* image = own(images_, cmd.image);
        if (cmd.unit >= kTextureUnits || cmd.has_view) [[unlikely]] return failed(VgpuGraphicsFailure::BadTexture);
        if (!image || image->view_ == 0) [[unlikely]] return failed(VgpuGraphicsFailure::BadTexture);
        textures[cmd.unit] = TextureBinding{image, cmd.sampler};
        textures_dirty = true;
        break;
      }
      case RecordedCommandType::SetViewport: {
        if (!in_pass) [[unlikely]] return failed(VgpuGraphicsFailure::OutsidePass);
        const Viewport& v = cmd.viewport;
        const VgpuVirglViewport vp{{fbits(v.width * 0.5f), fbits(v.height * 0.5f), fbits(v.max_depth - v.min_depth)},
                                   {fbits(v.x + v.width * 0.5f), fbits(v.y + v.height * 0.5f), fbits(v.min_depth)}};
        if (!emit([&] { return s.set_viewport_states(0, ArrayView<const VgpuVirglViewport>(&vp, 1)); })) [[unlikely]] return false;
        break;
      }
      case RecordedCommandType::SetScissor: {
        if (!in_pass) [[unlikely]] return failed(VgpuGraphicsFailure::OutsidePass);
        // Clamped to the target (16 bits per coordinate on the wire); an empty rectangle draws nothing.
        const Rect2D& r = cmd.scissor;
        const int64_t x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
        int64_t x1 = int64_t{r.x} + r.width, y1 = int64_t{r.y} + r.height;
        x1 = x1 > extent.width ? extent.width : x1;
        y1 = y1 > extent.height ? extent.height : y1;
        const VgpuVirglScissor sc{static_cast<uint32_t>(x0 < x1 ? x0 : x1), static_cast<uint32_t>(y0 < y1 ? y0 : y1),
                                  static_cast<uint32_t>(x1 > 0 ? x1 : 0), static_cast<uint32_t>(y1 > 0 ? y1 : 0)};
        if (!emit([&] { return s.set_scissor_states(0, ArrayView<const VgpuVirglScissor>(&sc, 1)); })) [[unlikely]] return false;
        break;
      }
      case RecordedCommandType::SetTopology:
        if (cmd.topology != PrimitiveTopology::TriangleList) [[unlikely]] return failed(VgpuGraphicsFailure::Unsupported);   // (kFeatureLines)
        break;
      case RecordedCommandType::Draw:
      case RecordedCommandType::DrawIndexed: {
        const bool indexed = cmd.type == RecordedCommandType::DrawIndexed;
        if (!in_pass) [[unlikely]] return failed(VgpuGraphicsFailure::OutsidePass);
        if (!pipeline) [[unlikely]] return failed(VgpuGraphicsFailure::NoPipeline);
        if (cmd.instance_count != 1 || cmd.first_instance != 0) [[unlikely]] return failed(VgpuGraphicsFailure::Unsupported);   // (kFeatureInstancing)
        if (indexed && !index_bound) [[unlikely]] return failed(VgpuGraphicsFailure::NoIndexBuffer);
        if (pipeline->attribute_count && (!vertex || vertex->id_ == 0)) [[unlikely]] return failed(VgpuGraphicsFailure::NoVertexBuffer);
        if (vertex_dirty && vertex) {
          const VgpuVirglVertexBuffer vb{pipeline->vertex_stride, static_cast<uint32_t>(vertex_offset), vertex->id_};
          if (!emit([&] { return s.set_vertex_buffers(ArrayView<const VgpuVirglVertexBuffer>(&vb, 1)); })) [[unlikely]] return false;
          vertex_dirty = false;
        }
        if (textures_dirty && pipeline->texture_count) {
          uint32_t views[kTextureUnits] = {}, states[kTextureUnits] = {};
          for (uint32_t u = 0; u < pipeline->texture_count; ++u) {
            const TextureBinding& t = textures[u];
            if (!t.image || !images_.contains(t.image) || t.image->view_ == 0) [[unlikely]] return failed(VgpuGraphicsFailure::BadTexture);
            views[u] = t.image->view_;
            states[u] = sampler_state(t.sampler);
            if (states[u] == 0) [[unlikely]] return false;
          }
          const uint32_t n = pipeline->texture_count;
          if (!emit([&] { return s.set_sampler_views(wire::virgl::kShaderFragment, 0, ArrayView<const uint32_t>(views, n)); }) ||
              !emit([&] { return s.bind_sampler_states(wire::virgl::kShaderFragment, 0, ArrayView<const uint32_t>(states, n)); })) [[unlikely]]
            return false;
          textures_dirty = false;
        }
        if (cmd.count == 0) break;
        VgpuVirglDraw d;
        d.start = cmd.first;
        d.count = cmd.count;
        d.mode = gv::kPrimTriangles;
        d.indexed = indexed ? 1 : 0;
        d.instance_count = 1;
        d.index_bias = indexed ? static_cast<uint32_t>(cmd.vertex_offset) : 0;
        d.min_index = 0;
        d.max_index = indexed ? 0xFFFFFFFFu : (cmd.count - 1 > 0xFFFFFFFFu - cmd.first ? 0xFFFFFFFFu : cmd.first + cmd.count - 1);
        if (!emit([&] { return s.draw_vbo(d); })) [[unlikely]] return false;
        break;
      }
      default:
        // Queries, compute, resolves, copies, stream output, storage, several viewports, ...: features this device does not offer.
        return failed(VgpuGraphicsFailure::Unsupported);
    }
  }
  if (in_pass) [[unlikely]] return failed(VgpuGraphicsFailure::OutsidePass);
  return true;
}

bool VgpuGraphicsDevice::present(IImage* image) {
  Image* i = own(images_, image);
  if (!i) [[unlikely]] {
    fail(VgpuGraphicsFailure::NotOurs);
    return false;
  }
  if (!display_ || i->is_depth() || !(i->desc_.usage & kImagePresent)) [[unlikely]] {
    fail(VgpuGraphicsFailure::Unsupported);
    return false;
  }
  if (!i->fetch()) [[unlikely]] return false;
  const uint32_t width = i->desc_.extent.width < display_->width() ? i->desc_.extent.width : display_->width();
  const uint32_t height = i->desc_.extent.height < display_->height() ? i->desc_.extent.height : display_->height();
  if (width == 0 || height == 0) [[unlikely]] {
    fail(VgpuGraphicsFailure::Unsupported);
    return false;
  }
  ArrayView<uint32_t> texels;
  if (!i->backing_.view().try_cast<uint32_t>(&texels)) [[unlikely]] return false;   // (page aligned)
  if (i->desc_.format == Format::R8G8B8A8Unorm) {
    // The display takes 0xAARRGGBB words: the fetched backing is turned into them in place (a later fetch brings the texels back).
    for (uint32_t& t : texels.first(uint64_t{i->desc_.extent.width} * i->desc_.extent.height)) t = argb_from_texel(t, true);
  }
  // FramebufferGpu::blit takes the rows `pitch` pixels apart (an ABI of the display layer); the view covers width x height x 4 bytes.
  display_->blit(0, 0, width, height, texels.data(), i->desc_.extent.width);
  display_->present();
  return true;
}

}  // namespace hardware::virtio_gpu
#endif
