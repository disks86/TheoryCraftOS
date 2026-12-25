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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGraphicsDevice.hpp"
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaceLayout.hpp"

namespace hardware::vmw_svga {

namespace g = graphics;

namespace {
constexpr uint64_t kFlushBytes = 16 * 1024;   // a submit's commands go to the sink in pieces of about this size
constexpr uint32_t kMaxPushBytes = 256;       // registers c0 .. c15 of both stages (c31 is the device's)
constexpr uint32_t kTextureUnits = g::kBaseTextureUnits;
constexpr uint32_t kColorMaskAll = 0xF;       // SVGA3dColorMask: red bit 0 .. alpha bit 3 (assumed: the document names no bit order)

constexpr uint32_t kAllowedImageUsage = g::kImageColorAttachment | g::kImageDepthAttachment | g::kImagePresent | g::kImageSampled;

uint64_t level_bytes(const VmwSvgaGfxSurface& s, uint32_t mip) {
  return uint64_t{g::mip_extent(s.width, mip)} * g::mip_extent(s.height, mip) * s.bpp;
}

// SVGA3D_DECLUSAGE of a vertex shader input location: 0 the position, 1 the colour, 2 and up texture coordinates 0 and up (the convention the
// Direct3D 9 shaders of the graphics layer declare).
void usage_of(uint32_t location, uint32_t* usage, uint32_t* index) {
  *usage = location == 0 ? def::kDeclusagePosition : (location == 1 ? def::kDeclusageColor : def::kDeclusageTexcoord);
  *index = location >= 2 ? location - 2 : 0;
}

// The border colour as SVGA3dColor (0xAARRGGBB, assumed as for CLEAR).
uint32_t border_argb(g::BorderColor b) {
  return b == g::BorderColor::OpaqueWhite ? 0xFFFFFFFFu : (b == g::BorderColor::OpaqueBlack ? 0xFF000000u : 0);
}
}  // namespace

const char* graphics_status_name(GraphicsStatus status) {
  switch (status) {
    case GraphicsStatus::Ok: return "ok";
    case GraphicsStatus::Unsupported: return "no pre-DX 3D context";
    case GraphicsStatus::NoMemory: return "out of memory";
    case GraphicsStatus::DeviceFailed: return "device failed";
    case GraphicsStatus::NotStarted: return "not started";
  }
  return "?";
}

uint64_t VmwSvgaGfxSurface::packed_bytes() const {
  uint64_t total = 0;
  for (uint32_t m = 0; m < mip_levels; ++m) total += level_bytes(*this, m);
  return total;
}

// --- Resources ---

ByteView VmwSvgaGfxBuffer::map() {
  if (!device_.guest_backed()) return guest_.writable_view();
  if (saved_.has_value()) return saved_.value().writable_view();   // (evicted: the copy that goes back at restore)
  return surface_.gb != nullptr ? surface_.gb->view().first(bytes_) : ByteView();
}

void VmwSvgaGfxBuffer::unmap() { unmap_failed_ = !device_.buffer_unmap(*this); }

bool VmwSvgaGfxImage::read_pixels(ArrayView<uint32_t> out) {
  if (depth() || out.size() < uint64_t{desc_.extent.width} * desc_.extent.height) [[unlikely]] return false;
  return device_.image_read(*this, 0, out.first(uint64_t{desc_.extent.width} * desc_.extent.height));
}

bool VmwSvgaGfxImage::read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) {
  if (depth() || level >= desc_.mip_levels) [[unlikely]] return false;
  const uint64_t n = uint64_t{g::mip_extent(desc_.extent.width, level)} * g::mip_extent(desc_.extent.height, level);
  if (out.size() != n) [[unlikely]] return false;
  return device_.image_read(*this, level, out);
}

bool VmwSvgaGfxImage::write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) {
  if (depth() || level >= desc_.mip_levels) [[unlikely]] return false;
  const uint32_t w = g::mip_extent(desc_.extent.width, level), h = g::mip_extent(desc_.extent.height, level);
  if (pixels.size() != uint64_t{w} * h) [[unlikely]] return false;
  return device_.image_write(*this, level, g::Rect2D{0, 0, w, h}, pixels, w);
}

bool VmwSvgaGfxImage::write_rect(const g::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) {
  if (depth() || area.width == 0 || area.height == 0 || area.x < 0 || area.y < 0) [[unlikely]] return false;
  if (uint64_t(area.x) + area.width > desc_.extent.width || uint64_t(area.y) + area.height > desc_.extent.height || pitch < area.width) [[unlikely]]
    return false;
  if (uint64_t{area.height - 1} * pitch + area.width > pixels.size()) [[unlikely]] return false;
  return device_.image_write(*this, 0, area, pixels, pitch);
}

// Level 0 read back, each next level made from the one above by the shared box filter and sent.
bool VmwSvgaGfxImage::generate_mipmaps() {
  if (depth() || (desc_.usage & g::kImageSampled) == 0 || desc_.mip_levels < 2) [[unlikely]] return false;
  List<uint32_t> above(device_.allocator()), below(device_.allocator());
  uint32_t w = desc_.extent.width, h = desc_.extent.height;
  if (!above.resize(uint64_t{w} * h)) [[unlikely]] return false;
  if (!device_.image_read(*this, 0, above.view())) [[unlikely]] return false;
  for (uint32_t level = 1; level < desc_.mip_levels; ++level) {
    const uint32_t lw = g::mip_extent(desc_.extent.width, level), lh = g::mip_extent(desc_.extent.height, level);
    if (!below.resize(uint64_t{lw} * lh)) [[unlikely]] return false;
    g::mip_box_downsample(ArrayView<const uint32_t>(above.view()), w, h, below.view(), lw, lh);
    if (!device_.image_write(*this, level, g::Rect2D{0, 0, lw, lh}, ArrayView<const uint32_t>(below.view()), lw)) [[unlikely]] return false;
    if (!above.swap(below)) [[unlikely]] return false;
    w = lw, h = lh;
  }
  return true;
}

// --- The device ---

VmwSvgaGraphicsDevice::VmwSvgaGraphicsDevice(allocators::IAllocator& allocator)
    : allocator_(allocator), buffers_(allocator), images_(allocator), shaders_(allocator), pipelines_(allocator), recorders_(allocator),
      stream_(allocator) {}

VmwSvgaGraphicsDevice::~VmwSvgaGraphicsDevice() { shutdown(); }

uint32_t VmwSvgaGraphicsDevice::objects() const {
  kernel::ScopedMutex guard(mutex_);
  return uint32_t(buffers_.count() + images_.count() + shaders_.count());
}

uint32_t VmwSvgaGraphicsDevice::handles() const {
  kernel::ScopedMutex guard(mutex_);
  return uint32_t(buffers_.count() + images_.count() + shaders_.count() + pipelines_.count() + recorders_.count());
}

g::DeviceInfo VmwSvgaGraphicsDevice::info() const {
  g::DeviceInfo i{};
  i.name = "VMware SVGA3D";
  i.kind = g::DeviceKind::VirtualGpu;
  i.accelerated = true;
  i.max_push_constant_bytes = kMaxPushBytes;
  i.features = g::kFeatureLines | g::kFeatureBlendState | g::kFeatureAddressModes | g::kFeatureMultipleTargets;
  i.features4 = g::kFeature4ColorTargetGaps;
  i.blend_constant = true;   // SVGA3D_RS_BLENDCOLOR
  i.limits.stencil = true;   // Z_D24S8
  i.limits.color_targets = def::kMaxRtColor;   // SVGA3D_RT_COLOR0 .. COLOR7
  return i;
}

GraphicsStatus VmwSvgaGraphicsDevice::open_context() {
  const VmwSvgaGraphicsParts& p = parts_;
  if (p.sink == nullptr || p.fences == nullptr || p.contexts == nullptr || p.shaders == nullptr) [[unlikely]] return GraphicsStatus::NotStarted;
  ContextKind kind;
  if (p.gb_surfaces != nullptr && p.contexts->has(ContextKind::GuestBacked)) {
    kind = ContextKind::GuestBacked;
  } else if (p.host_surfaces != nullptr && p.gmrs != nullptr && p.contexts->has(ContextKind::Legacy)) {
    kind = ContextKind::Legacy;
  } else [[unlikely]] {
    return GraphicsStatus::Unsupported;
  }
  guest_backed_ = kind == ContextKind::GuestBacked;
  if (!guest_backed_) {
    // The staging area: SURFACE_DMA moves a host surface's contents through it (Svga.md 9.4), one band at a time.
    if (!staging_.allocate(allocator_, kStagingBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] return GraphicsStatus::NoMemory;
    uint64_t ppns[kStagingBytes / 4096];
    for (uint32_t i = 0; i < kStagingBytes / 4096; ++i) ppns[i] = staging_.bus() / 4096 + i;
    if (p.gmrs->define(ArrayView<const uint64_t>(ppns, kStagingBytes / 4096), &staging_gmr_) != GmrStatus::Ok) [[unlikely]] {
      staging_.release();
      staging_gmr_ = def::kInvalidId;
      return GraphicsStatus::DeviceFailed;
    }
  }
  if (p.contexts->create(kind, &context_) != ContextStatus::Ok) [[unlikely]] {
    context_ = nullptr;
    close_context();
    return GraphicsStatus::DeviceFailed;
  }
  // c31 = (1, -1, 1, 1): the factor of the vertex shaders' position that turns Direct3D's +Y up into the interface's +Y down.
  const uint32_t flip[4] = {kFloatOne, kFloatMinusOne, kFloatOne, kFloatOne};
  if (p.shaders->set_constants(context_, def::kShadertypeVs, def::kConstTypeFloat, kFlipRegister, ArrayView<const uint32_t>(flip, 4)) !=
      ShaderStatus::Ok) [[unlikely]] {
    close_context();
    return GraphicsStatus::DeviceFailed;
  }
  return GraphicsStatus::Ok;
}

void VmwSvgaGraphicsDevice::close_context() {
  if (context_ != nullptr && parts_.contexts != nullptr) (void)parts_.contexts->destroy(context_);
  context_ = nullptr;
  if (staging_gmr_ != def::kInvalidId && parts_.gmrs != nullptr) {
    uint64_t fence = 0;
    // The device may still read the pages until the region's destroy passed.
    if (parts_.gmrs->destroy(staging_gmr_, &fence) == GmrStatus::Ok && fence != 0 && parts_.fences != nullptr) (void)parts_.fences->wait(fence);
  }
  staging_gmr_ = def::kInvalidId;
  staging_.release();
}

GraphicsStatus VmwSvgaGraphicsDevice::start(const VmwSvgaGraphicsParts& parts) {
  kernel::ScopedMutex guard(mutex_);
  if (started_ && !lost_) return GraphicsStatus::Ok;
  parts_ = parts;
  const GraphicsStatus opened = open_context();
  if (opened != GraphicsStatus::Ok) [[unlikely]] return opened;
  started_ = true;
  evicted_ = false;
  lost_ = false;
  return GraphicsStatus::Ok;
}

// --- Surfaces ---

bool VmwSvgaGraphicsDevice::define_surface(VmwSvgaGfxSurface& s) {
  if (s.format >= def::kFormatCount || def::kFormats[s.format].bytes_per_block == 0) [[unlikely]] return false;
  s.bpp = def::kFormats[s.format].bytes_per_block;
  if (guest_backed_) {
    GbSurfaceParams params;
    params.desc.format = s.format;
    params.desc.flags = s.flags;
    params.desc.width = s.width;
    params.desc.height = s.height;
    params.desc.mip_levels = s.mip_levels;
    VmwSvgaGbSurface* gb = nullptr;
    if (parts_.gb_surfaces->create(params, &gb) != SurfaceOpStatus::Ok) [[unlikely]] return false;
    s.gb = gb;
    s.sid = gb->sid;
    return true;
  }
  HostSurfaceParams params;
  params.format = s.format;
  params.flags = s.flags;
  params.width = s.width;
  params.height = s.height;
  params.mip_levels = s.mip_levels;
  uint32_t sid = def::kInvalidId;
  if (parts_.host_surfaces->define(params, &sid) != SurfaceOpStatus::Ok) [[unlikely]] return false;
  s.sid = sid;
  return true;
}

void VmwSvgaGraphicsDevice::destroy_surface(VmwSvgaGfxSurface& s) {
  if (!s.live()) return;
  if (s.gb != nullptr) (void)parts_.gb_surfaces->destroy(s.gb);
  else (void)parts_.host_surfaces->destroy(s.sid);
  s.gb = nullptr;
  s.sid = def::kInvalidId;
}

// One band (fitting the staging area, packed rows of w units) between the staging area and the host surface, waited for.
bool VmwSvgaGraphicsDevice::dma_band(VmwSvgaGfxSurface& s, uint32_t mip, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool write) {
  const GuestImage guest{staging_gmr_, 0, w * s.bpp};
  const DmaBox box{x, y, 0, w, h, 1, 0, 0, 0};
  if (write) {
    staging_.clean();
    return parts_.host_surfaces->upload(s.sid, 0, mip, guest, ArrayView<const DmaBox>(&box, 1), kStagingBytes, 0, nullptr) == SurfaceOpStatus::Ok;
  }
  if (parts_.host_surfaces->download(s.sid, 0, mip, guest, ArrayView<const DmaBox>(&box, 1), kStagingBytes, nullptr) != SurfaceOpStatus::Ok) [[unlikely]]
    return false;
  staging_.invalidate();
  return true;
}

bool VmwSvgaGraphicsDevice::write_box(VmwSvgaGfxSurface& s, uint32_t mip, uint32_t x, uint32_t y, uint32_t w, uint32_t h, ConstByteView data, uint64_t pitch) {
  if (!s.live() || mip >= s.mip_levels || w == 0 || h == 0) [[unlikely]] return false;
  const uint64_t row = uint64_t{w} * s.bpp;
  if (pitch < row || uint64_t{h - 1} * pitch + row > data.size()) [[unlikely]] return false;
  if (s.gb != nullptr) {
    const SurfaceDescription& desc = s.gb->params.desc;
    SurfaceMipLayout layout;
    uint64_t base = 0;
    if (surface_mip(desc, mip, layout) != SurfaceStatus::Ok || surface_image_offset(desc, 0, mip, base) != SurfaceStatus::Ok) [[unlikely]] return false;
    if (uint64_t{x} + w > layout.width || uint64_t{y} + h > layout.height) [[unlikely]] return false;
    const ByteView view = s.gb->view();
    for (uint32_t r = 0; r < h; ++r) {
      ByteView out;
      if (!view.try_subview(base + (uint64_t{y} + r) * layout.row_pitch + uint64_t{x} * s.bpp, row, &out)) [[unlikely]] return false;
      (void)out.copy_from(data.subview(uint64_t{r} * pitch, row));
    }
    return parts_.gb_surfaces->upload_image(s.gb, 0, mip, SurfaceBox{x, y, 0, w, h, 1}) == SurfaceOpStatus::Ok;
  }
  const ByteView stage = staging_.view().first(kStagingBytes);
  if (row <= kStagingBytes) {
    const uint32_t rows = uint32_t(kStagingBytes / row);
    for (uint32_t done = 0; done < h; done += rows) {
      const uint32_t n = h - done < rows ? h - done : rows;
      for (uint32_t r = 0; r < n; ++r) (void)stage.subview(uint64_t{r} * row, row).copy_from(data.subview(uint64_t{done + r} * pitch, row));
      if (!dma_band(s, mip, x, y + done, w, n, true)) [[unlikely]] return false;
    }
    return true;
  }
  // A row longer than the staging area (a large buffer): pieces of it.
  const uint32_t units = kStagingBytes / s.bpp;
  for (uint32_t r = 0; r < h; ++r) {
    for (uint32_t done = 0; done < w; done += units) {
      const uint32_t n = w - done < units ? w - done : units;
      (void)stage.copy_from(data.subview(uint64_t{r} * pitch + uint64_t{done} * s.bpp, uint64_t{n} * s.bpp));
      if (!dma_band(s, mip, x + done, y + r, n, 1, true)) [[unlikely]] return false;
    }
  }
  return true;
}

bool VmwSvgaGraphicsDevice::read_box(VmwSvgaGfxSurface& s, uint32_t mip, uint32_t x, uint32_t y, uint32_t w, uint32_t h, ByteView data, uint64_t pitch) {
  if (!s.live() || mip >= s.mip_levels || w == 0 || h == 0) [[unlikely]] return false;
  const uint64_t row = uint64_t{w} * s.bpp;
  if (pitch < row || uint64_t{h - 1} * pitch + row > data.size()) [[unlikely]] return false;
  if (s.gb != nullptr) {
    const SurfaceDescription& desc = s.gb->params.desc;
    SurfaceMipLayout layout;
    uint64_t base = 0;
    if (surface_mip(desc, mip, layout) != SurfaceStatus::Ok || surface_image_offset(desc, 0, mip, base) != SurfaceStatus::Ok) [[unlikely]] return false;
    if (uint64_t{x} + w > layout.width || uint64_t{y} + h > layout.height) [[unlikely]] return false;
    if (parts_.gb_surfaces->readback_image(s.gb, 0, mip) != SurfaceOpStatus::Ok) [[unlikely]] return false;
    const ByteView view = s.gb->view();
    for (uint32_t r = 0; r < h; ++r) {
      ByteView in;
      if (!view.try_subview(base + (uint64_t{y} + r) * layout.row_pitch + uint64_t{x} * s.bpp, row, &in)) [[unlikely]] return false;
      (void)data.subview(uint64_t{r} * pitch, row).copy_from(ArrayView<const uint8_t>(in));
    }
    return true;
  }
  const ByteView stage = staging_.view().first(kStagingBytes);
  if (row <= kStagingBytes) {
    const uint32_t rows = uint32_t(kStagingBytes / row);
    for (uint32_t done = 0; done < h; done += rows) {
      const uint32_t n = h - done < rows ? h - done : rows;
      if (!dma_band(s, mip, x, y + done, w, n, false)) [[unlikely]] return false;
      for (uint32_t r = 0; r < n; ++r)
        (void)data.subview(uint64_t{done + r} * pitch, row).copy_from(ArrayView<const uint8_t>(stage.subview(uint64_t{r} * row, row)));
    }
    return true;
  }
  const uint32_t units = kStagingBytes / s.bpp;
  for (uint32_t r = 0; r < h; ++r) {
    for (uint32_t done = 0; done < w; done += units) {
      const uint32_t n = w - done < units ? w - done : units;
      if (!dma_band(s, mip, x + done, y + r, n, 1, false)) [[unlikely]] return false;
      (void)data.subview(uint64_t{r} * pitch + uint64_t{done} * s.bpp, uint64_t{n} * s.bpp)
          .copy_from(ArrayView<const uint8_t>(stage.first(uint64_t{n} * s.bpp)));
    }
  }
  return true;
}

bool VmwSvgaGraphicsDevice::save_surface(VmwSvgaGfxSurface& s, Optional<ByteBuffer>& out) {
  out.emplace(allocator_);
  if (!out.value().put_zeros(s.packed_bytes())) [[unlikely]] {
    out.reset();
    return false;
  }
  const ByteView all = out.value().writable_view();
  uint64_t at = 0;
  for (uint32_t m = 0; m < s.mip_levels; ++m) {
    const uint32_t w = g::mip_extent(s.width, m), h = g::mip_extent(s.height, m);
    const uint64_t bytes = level_bytes(s, m);
    if (!read_box(s, m, 0, 0, w, h, all.subview(at, bytes), uint64_t{w} * s.bpp)) [[unlikely]] {
      out.reset();
      return false;
    }
    at += bytes;
  }
  return true;
}

bool VmwSvgaGraphicsDevice::load_surface(VmwSvgaGfxSurface& s, ConstByteView packed) {
  if (packed.size() != s.packed_bytes()) [[unlikely]] return false;
  uint64_t at = 0;
  for (uint32_t m = 0; m < s.mip_levels; ++m) {
    const uint32_t w = g::mip_extent(s.width, m), h = g::mip_extent(s.height, m);
    const uint64_t bytes = level_bytes(s, m);
    if (!write_box(s, m, 0, 0, w, h, packed.subview(at, bytes), uint64_t{w} * s.bpp)) [[unlikely]] return false;
    at += bytes;
  }
  return true;
}

// --- Buffers ---

g::IBuffer* VmwSvgaGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  kernel::ScopedMutex guard(mutex_);
  if (!usable() || size == 0 || size > 0x7FFFFFFFu || (usage & ~uint32_t(g::kBufferVertex | g::kBufferIndex)) != 0) [[unlikely]] return nullptr;
  VmwSvgaGfxBuffer* b = buffers_.emplace(*this, allocator_);
  if (b == nullptr) [[unlikely]] return nullptr;
  b->bytes_ = size;
  b->usage_ = usage;
  VmwSvgaGfxSurface& s = b->surface_;
  s.format = def::kBuffer;
  s.flags = ((usage & g::kBufferVertex) != 0 ? def::kSurfaceHintVertexbuffer : 0) | ((usage & g::kBufferIndex) != 0 ? def::kSurfaceHintIndexbuffer : 0);
  s.width = uint32_t(size);
  s.height = 1;
  if ((!guest_backed_ && !b->guest_.put_zeros(size)) || !define_surface(s)) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void VmwSvgaGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  kernel::ScopedMutex guard(mutex_);
  VmwSvgaGfxBuffer* b = static_cast<VmwSvgaGfxBuffer*>(buffer);
  if (!owns(b)) [[unlikely]] return;
  if (!lost_ && !evicted_) destroy_surface(b->surface_);
  (void)buffers_.erase(b);
}

bool VmwSvgaGraphicsDevice::buffer_unmap(VmwSvgaGfxBuffer& b) {
  kernel::ScopedMutex guard(mutex_);
  if (evicted_ && !lost_) return true;   // (the copy kept goes to the device at restore)
  if (!usable()) [[unlikely]] return false;
  if (guest_backed_) return parts_.gb_surfaces->upload(b.surface_.gb) == SurfaceOpStatus::Ok;
  return write_box(b.surface_, 0, 0, 0, b.surface_.width, 1, b.guest_.view(), b.surface_.width);
}

// --- Images ---

g::IImage* VmwSvgaGraphicsDevice::create_image(const g::ImageDesc& desc) {
  kernel::ScopedMutex guard(mutex_);
  if (!usable()) [[unlikely]] return nullptr;
  const bool depth = desc.format == g::Format::D32Float;
  if (desc.format != g::Format::B8G8R8A8Unorm && !depth) [[unlikely]] return nullptr;
  if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.width > kMaxDimension || desc.extent.height > kMaxDimension) [[unlikely]] return nullptr;
  if (desc.kind != g::TextureKind::Texture2D || desc.layers != 1 || desc.samples != 1 || desc.centre_samples) [[unlikely]] return nullptr;
  if (desc.usage == 0 || (desc.usage & ~kAllowedImageUsage) != 0) [[unlikely]] return nullptr;
  if (depth && desc.usage != g::kImageDepthAttachment) [[unlikely]] return nullptr;   // (no sampled depth: DeviceLimits::sampled_depth)
  if (!depth && ((desc.usage & g::kImageDepthAttachment) != 0 || desc.stencil)) [[unlikely]] return nullptr;
  if (desc.mip_levels == 0 || desc.mip_levels > g::mip_level_limit(desc.extent)) [[unlikely]] return nullptr;
  if (desc.mip_levels > 1 && desc.usage != g::kImageSampled) [[unlikely]] return nullptr;   // (only a texture has levels)
  VmwSvgaGfxImage* image = images_.emplace(*this);
  if (image == nullptr) [[unlikely]] return nullptr;
  image->desc_ = desc;
  VmwSvgaGfxSurface& s = image->surface_;
  s.format = depth ? def::kZD24s8 : def::kA8r8g8b8;
  uint32_t flags = depth ? def::kSurfaceHintDepthstencil : 0;
  flags |= (desc.usage & (g::kImageColorAttachment | g::kImagePresent)) != 0 ? def::kSurfaceHintRendertarget : 0;
  flags |= (desc.usage & g::kImageSampled) != 0 ? def::kSurfaceHintTexture : 0;
  s.flags = flags;
  s.width = desc.extent.width;
  s.height = desc.extent.height;
  s.mip_levels = desc.mip_levels;
  if (!define_surface(s)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void VmwSvgaGraphicsDevice::destroy_image(g::IImage* image) {
  kernel::ScopedMutex guard(mutex_);
  VmwSvgaGfxImage* i = static_cast<VmwSvgaGfxImage*>(image);
  if (!owns(i)) [[unlikely]] return;
  if (!lost_ && !evicted_) destroy_surface(i->surface_);
  (void)images_.erase(i);
}

bool VmwSvgaGraphicsDevice::image_write(VmwSvgaGfxImage& image, uint32_t level, const g::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) {
  kernel::ScopedMutex guard(mutex_);
  if (!usable()) [[unlikely]] return false;
  return write_box(image.surface_, level, uint32_t(area.x), uint32_t(area.y), area.width, area.height, words_as_bytes(pixels), uint64_t{pitch} * 4);
}

bool VmwSvgaGraphicsDevice::image_read(VmwSvgaGfxImage& image, uint32_t level, ArrayView<uint32_t> out) {
  kernel::ScopedMutex guard(mutex_);
  if (!usable()) [[unlikely]] return false;
  const uint32_t w = g::mip_extent(image.desc_.extent.width, level), h = g::mip_extent(image.desc_.extent.height, level);
  return read_box(image.surface_, level, 0, 0, w, h, words_as_writable_bytes(out), uint64_t{w} * 4);
}

// --- Shaders and pipelines ---

bool VmwSvgaGraphicsDevice::define_shader(VmwSvgaGfxShader& shader) {
  VmwSvgaShader* created = nullptr;
  const ArrayView<const uint32_t> tokens(shader.tokens_.view());
  const ShaderStatus status = guest_backed_ ? parts_.shaders->create_gb(shader.svga_type(), tokens, &created)
                                            : parts_.shaders->create_host(context_, shader.svga_type(), tokens, &created);
  if (status != ShaderStatus::Ok) [[unlikely]] return false;
  shader.shader_ = created;
  return true;
}

g::IShaderModule* VmwSvgaGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  kernel::ScopedMutex guard(mutex_);
  if (!usable() || desc.d3d9_tokens == nullptr || desc.d3d9_token_count == 0) [[unlikely]] return nullptr;
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  VmwSvgaGfxShader* shader = shaders_.emplace(allocator_);
  if (shader == nullptr) [[unlikely]] return nullptr;
  shader->stage_ = desc.stage;
  if (!shader->tokens_.append(ArrayView<const uint32_t>(desc.d3d9_tokens, desc.d3d9_token_count)) || !define_shader(*shader)) [[unlikely]] {
    (void)shaders_.erase(shader);
    return nullptr;
  }
  return shader;
}

void VmwSvgaGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  kernel::ScopedMutex guard(mutex_);
  VmwSvgaGfxShader* shader = static_cast<VmwSvgaGfxShader*>(module);
  if (shader == nullptr || !shaders_.contains(shader)) [[unlikely]] return;
  if (!lost_ && !evicted_ && shader->shader_ != nullptr) (void)parts_.shaders->destroy(shader->shader_);
  (void)shaders_.erase(shader);
}

bool VmwSvgaGraphicsDevice::build_pipeline(VmwSvgaGfxPipeline& p, const g::GraphicsPipelineDesc& d) {
  const auto* vs = static_cast<const VmwSvgaGfxShader*>(d.vertex_shader);
  const auto* fs = static_cast<const VmwSvgaGfxShader*>(d.fragment_shader);
  if (vs == nullptr || fs == nullptr || !shaders_.contains(vs) || !shaders_.contains(fs)) [[unlikely]] return false;
  if (vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return false;
  // What DeviceInfo leaves out.
  if (d.geometry_shader != nullptr || d.hull_shader != nullptr || d.domain_shader != nullptr || d.stream_output_count != 0) [[unlikely]] return false;
  if (d.attribute_count > g::kBaseVertexAttributes || d.varying_count > g::kBaseVaryings || d.texture_count > kTextureUnits) [[unlikely]] return false;
  if (d.multisample || d.alpha_to_coverage || d.independent_blend || d.color_target_count == 0 || d.color_target_count > def::kMaxRtColor || d.logic_op_enable ||
      d.clip_distances != 0 ||
      d.cull_distances != 0 || d.conservative || d.fill_mode != g::FillMode::Solid || d.separate_back_stencil || d.depth_bias_modes != 0 ||
      d.forced_samples != 0 || d.provoking_last || d.separate_back_fill || !d.depth_clip || d.line_mode != g::LineMode::Aliased || d.fragment_stores ||
      d.vertex_stores || d.geometry_stores || d.tessellation_stores) [[unlikely]]
    return false;
  for (uint32_t a = 0; a < d.attribute_count; ++a) {
    const g::VertexAttribute& at = d.attributes[a];
    if (svga_decl_type(at.format) == 0xFFFFFFFFu || at.slot != 0 || at.per_instance || at.location >= 2 + reg::kMaxTextureCoords) [[unlikely]] return false;
    p.attributes[a] = at;
  }
  const g::BlendState& b = d.blend;
  if (b.custom && (g::is_dual_source_blend_factor(b.src_color) || g::is_dual_source_blend_factor(b.dst_color) ||
                   g::is_dual_source_blend_factor(b.src_alpha) || g::is_dual_source_blend_factor(b.dst_alpha))) [[unlikely]]
    return false;
  p.vertex = vs;
  p.fragment = fs;
  p.vertex_stride = d.vertex_stride;
  p.attribute_count = d.attribute_count;
  p.texture_count = d.texture_count;
  p.color_target_count = d.color_target_count;
  p.stencil = d.stencil.enable;
  uint32_t n = 0;
  auto set = [&](uint32_t name, uint32_t value) { p.states[n++] = RenderState{name, value}; };
  const bool z = d.depth_test || d.depth_write;
  set(def::kRsZenable, z ? 1 : 0);
  set(def::kRsZwriteenable, d.depth_write ? 1 : 0);
  set(def::kRsZfunc, d.depth_test ? svga_compare(d.depth_compare) : def::kCmpAlways);
  set(def::kRsCullmode, svga_cull(d.cull_mode));
  set(def::kRsFrontwinding, svga_winding(d.front_face));
  if (b.custom) {
    set(def::kRsBlendenable, b.enable ? 1 : 0);
    set(def::kRsSrcblend, svga_blend_factor(b.src_color));
    set(def::kRsDstblend, svga_blend_factor(b.dst_color));
    set(def::kRsBlendequation, svga_blend_equation(b.color_op));
    set(def::kRsSeparatealphablendenable, 1);
    set(def::kRsSrcblendalpha, svga_blend_factor(b.src_alpha));
    set(def::kRsDstblendalpha, svga_blend_factor(b.dst_alpha));
    set(def::kRsBlendequationalpha, svga_blend_equation(b.alpha_op));
    set(def::kRsColorwriteenable, b.write_mask & kColorMaskAll);
    set(def::kRsBlendcolor, argb_of_rgba(b.constant));
  } else {
    set(def::kRsBlendenable, d.alpha_blend ? 1 : 0);
    set(def::kRsSrcblend, def::kBlendopSrcalpha);
    set(def::kRsDstblend, def::kBlendopInvsrcalpha);
    set(def::kRsBlendequation, def::kBlendeqAdd);
    set(def::kRsSeparatealphablendenable, 0);
    set(def::kRsColorwriteenable, kColorMaskAll);
  }
  const g::StencilState& st = d.stencil;
  set(def::kRsStencilenable, st.enable ? 1 : 0);
  set(def::kRsStencilref, st.reference);
  set(def::kRsStencilmask, st.compare_mask);
  set(def::kRsStencilwritemask, st.write_mask);
  set(def::kRsStencilfunc, svga_compare(st.compare));
  set(def::kRsStencilfail, svga_stencil_op(st.fail_op));
  set(def::kRsStencilzfail, svga_stencil_op(st.depth_fail_op));
  set(def::kRsStencilpass, svga_stencil_op(st.pass_op));
  p.state_count = n;
  return true;
}

g::IPipeline* VmwSvgaGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  kernel::ScopedMutex guard(mutex_);
  if (lost_) [[unlikely]] return nullptr;
  VmwSvgaGfxPipeline* p = pipelines_.emplace();
  if (p == nullptr) [[unlikely]] return nullptr;
  if (!build_pipeline(*p, desc)) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  return p;
}

void VmwSvgaGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  kernel::ScopedMutex guard(mutex_);
  (void)pipelines_.erase(static_cast<VmwSvgaGfxPipeline*>(pipeline));
}

g::ICommandBuffer* VmwSvgaGraphicsDevice::create_command_buffer() {
  kernel::ScopedMutex guard(mutex_);
  return recorders_.emplace(allocator_, kMaxPushBytes);
}

void VmwSvgaGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  kernel::ScopedMutex guard(mutex_);
  (void)recorders_.erase(static_cast<VmwSvgaGfxCommands*>(commands));
}

// --- Submit ---

template <class F>
bool VmwSvgaGraphicsDevice::emit(F&& write) {
  VmwSvgaCommandWriter writer(ByteView(scratch_, sizeof(scratch_)));
  if (!write(writer) || !writer.ok()) [[unlikely]] return false;
  if (stream_.size() + writer.size() > kFlushBytes && !flush()) [[unlikely]] return false;
  return stream_.append(writer.written());
}

bool VmwSvgaGraphicsDevice::flush() {
  if (stream_.size() == 0) return true;
  const bool sent = parts_.sink->submit_commands(stream_.view());
  stream_.clear();
  return sent;
}

bool VmwSvgaGraphicsDevice::wait_idle() {
  uint64_t fence = 0;
  return parts_.fences->emit(&fence) == FenceEmitStatus::Ok && parts_.fences->wait(fence) == driver::FenceStatus::Done;
}

bool VmwSvgaGraphicsDevice::submit(g::ICommandBuffer* commands) {
  kernel::ScopedMutex guard(mutex_);
  auto* recorder = static_cast<VmwSvgaGfxCommands*>(commands);
  if (recorder == nullptr || !recorders_.contains(recorder)) [[unlikely]] return fail_at(__LINE__);
  if (!usable()) [[unlikely]] return fail_at(__LINE__);
  if (!recorder->end()) [[unlikely]] return fail_at(__LINE__);   // (the recording lost a command: out of memory, or a call out of order)
  stream_.clear();
  const bool ran = run(*recorder);
  // What was written goes out either way (the device state stays consistent with the commands it got), then the work is waited for.
  const bool sent = flush();
  if (!ran) [[unlikely]] return false;
  if (!sent) [[unlikely]] return fail_at(__LINE__);
  if (!wait_idle()) [[unlikely]] return fail_at(__LINE__);
  return true;
}

bool VmwSvgaGraphicsDevice::run(const g::CommandRecorder& recorder) {
  using Type = g::RecordedCommand::Type;
  const uint32_t cid = context_->cid;
  const bool gb = guest_backed_;
  const VmwSvgaGfxPipeline* pipeline = nullptr;
  VmwSvgaGfxImage* color = nullptr;
  VmwSvgaGfxImage* extra_colors[def::kMaxRtColor - 1] = {};
  uint32_t target_count = 1;
  VmwSvgaGfxImage* depth = nullptr;
  g::Extent2D pass_extent;
  VmwSvgaGfxBuffer* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0;
  VmwSvgaGfxBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  uint32_t constants[kMaxPushBytes / 4] = {};
  uint32_t constant_words = 0;
  bool constants_dirty = false;
  struct Bound {
    const VmwSvgaGfxImage* image = nullptr;
    g::SamplerDesc sampler;
  } textures[kTextureUnits];
  bool textures_dirty = false;
  bool in_pass = false;
  const ConstByteView pool = recorder.constants();

  auto viewport = [&](const RenderRect& rect, uint32_t z_min, uint32_t z_max) {
    return emit([&](VmwSvgaCommandWriter& wr) { return write_set_viewport(wr, cid, rect) && write_set_zrange(wr, cid, z_min, z_max); });
  };

  for (const g::RecordedCommand cmd : recorder.commands()) {
    switch (cmd.type) {
      case Type::BeginRenderPass: {
        if (in_pass) [[unlikely]] return fail_at(__LINE__);
        const g::RenderPassBegin& pass = cmd.pass;
        const uint32_t declared = pass.color_target_count > 0 && pass.color_target_count <= def::kMaxRtColor ? pass.color_target_count : 1;
        color = static_cast<VmwSvgaGfxImage*>(pass.color);
        depth = static_cast<VmwSvgaGfxImage*>(pass.depth);
        for (uint32_t n = 0; n + 1 < def::kMaxRtColor; ++n) extra_colors[n] = n + 1 < declared ? static_cast<VmwSvgaGfxImage*>(pass.extra_colors[n]) : nullptr;
        auto colour_of = [&](uint32_t n) -> VmwSvgaGfxImage* { return n == 0 ? color : extra_colors[n - 1]; };
        // (trailing gaps are not targets: a pass is as long as its last colour image)
        target_count = declared;
        while (target_count > 1 && !colour_of(target_count - 1)) --target_count;
        if (depth != nullptr && (!owns(depth) || !depth->depth())) [[unlikely]] return fail_at(__LINE__);
        // (a leading gap takes the pass's size from the first colour target present, or the depth image)
        VmwSvgaGfxImage* first = nullptr;
        for (uint32_t n = 0; !first && n < target_count; ++n) first = colour_of(n);
        if (first == nullptr && depth == nullptr) [[unlikely]] return fail_at(__LINE__);
        const g::Extent2D e = first != nullptr ? first->extent() : depth->extent();
        pass_extent = e;
        if (depth != nullptr && (depth->extent().width < e.width || depth->extent().height < e.height)) [[unlikely]] return fail_at(__LINE__);
        for (uint32_t n = 0; n < target_count; ++n) {
          VmwSvgaGfxImage* image = colour_of(n);
          if (image == nullptr) continue;      // (a gap: its render target is left invalid)
          if (!owns(image) || image->depth() || (image->desc().usage & g::kImageColorAttachment) == 0 || image == depth || image->extent().width != e.width ||
              image->extent().height != e.height) [[unlikely]]
            return fail_at(__LINE__);
          for (uint32_t k = 0; k < n; ++k)
            if (colour_of(k) == image) [[unlikely]] return fail_at(__LINE__);
        }
        const uint32_t depth_sid = depth != nullptr ? depth->sid() : def::kInvalidId;
        const uint32_t stencil_sid = depth != nullptr && depth->desc().stencil ? depth->sid() : def::kInvalidId;
        if (!emit([&](VmwSvgaCommandWriter& w) {
              for (uint32_t n = 0; n < def::kMaxRtColor; ++n) {
                VmwSvgaGfxImage* image = n < target_count ? colour_of(n) : nullptr;
                if (!write_set_render_target(w, cid, def::kRtColor0 + n, image != nullptr ? image->sid() : def::kInvalidId, 0, 0)) [[unlikely]] return false;
              }
              return write_set_render_target(w, cid, def::kRtDepth, depth_sid, 0, 0) && write_set_render_target(w, cid, def::kRtStencil, stencil_sid, 0, 0);
            })) [[unlikely]]
          return fail_at(__LINE__);
        const RenderState off[1] = {{def::kRsScissortestenable, 0}};
        if (!emit([&](VmwSvgaCommandWriter& w) { return write_set_render_states(w, cid, ArrayView<const RenderState>(off, 1)); })) [[unlikely]]
          return fail_at(__LINE__);
        if (!viewport(RenderRect{0, 0, e.width, e.height}, 0, kFloatOne)) [[unlikely]] return fail_at(__LINE__);
        uint32_t flags = first != nullptr && pass.clear_color ? def::kClearColor : 0;   // (the protocol clears every bound colour target; gaps are not bound)
        flags |= depth != nullptr && pass.clear_depth ? def::kClearDepth : 0;
        flags |= stencil_sid != def::kInvalidId && pass.clear_stencil ? def::kClearStencil : 0;
        if (flags != 0) {
          const RenderRect rect{0, 0, e.width, e.height};
          const uint32_t argb = argb_of(pass.clear_color_value);
          const uint32_t z = float_bits(pass.clear_depth_value);
          if (!emit([&](VmwSvgaCommandWriter& w) {
                return write_clear(w, cid, flags, argb, z, pass.clear_stencil_value, ArrayView<const RenderRect>(&rect, 1));
              })) [[unlikely]]
            return fail_at(__LINE__);
        }
        pipeline = nullptr;
        in_pass = true;
        break;
      }
      case Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail_at(__LINE__);
        in_pass = false;
        break;
      case Type::SetTopology:
        if (cmd.topology != g::PrimitiveTopology::TriangleList && cmd.topology != g::PrimitiveTopology::LineList &&
            cmd.topology != g::PrimitiveTopology::PointList) [[unlikely]]
          return fail_at(__LINE__);
        topology = cmd.topology;
        break;
      case Type::BindPipeline: {
        pipeline = static_cast<const VmwSvgaGfxPipeline*>(cmd.pipeline);
        if (pipeline == nullptr || !pipelines_.contains(pipeline)) [[unlikely]] return fail_at(__LINE__);
        if (pipeline->color_target_count > target_count) [[unlikely]] return fail_at(__LINE__);
        if (pipeline->stencil && (depth == nullptr || !depth->desc().stencil)) [[unlikely]] return fail_at(__LINE__);
        const VmwSvgaShader* vs = pipeline->vertex->shader();
        const VmwSvgaShader* ps = pipeline->fragment->shader();
        if (vs == nullptr || ps == nullptr) [[unlikely]] return fail_at(__LINE__);
        if (!emit([&](VmwSvgaCommandWriter& w) {
              return write_set_render_states(w, cid, ArrayView<const RenderState>(pipeline->states, pipeline->state_count)) &&
                     write_set_shader(w, cid, def::kShadertypeVs, vs->shid) && write_set_shader(w, cid, def::kShadertypePs, ps->shid);
            })) [[unlikely]]
          return fail_at(__LINE__);
        constants_dirty = constant_words != 0;
        textures_dirty = true;
        break;
      }
      case Type::BindVertexBuffer:
        vertex_buffer = static_cast<VmwSvgaGfxBuffer*>(cmd.buffer);
        if (cmd.unit != 0 || !owns(vertex_buffer)) [[unlikely]] return fail_at(__LINE__);
        vertex_offset = cmd.offset;
        break;
      case Type::BindIndexBuffer:
        index_buffer = static_cast<VmwSvgaGfxBuffer*>(cmd.buffer);
        if (!owns(index_buffer)) [[unlikely]] return fail_at(__LINE__);
        index_offset = cmd.offset;
        index_type = cmd.index_type;
        break;
      case Type::BindTexture: {
        const auto* image = static_cast<const VmwSvgaGfxImage*>(cmd.image);
        if (cmd.unit >= kTextureUnits || cmd.has_view || image == nullptr || !images_.contains(image) || image->depth() ||
            (image->desc().usage & g::kImageSampled) == 0) [[unlikely]]
          return fail_at(__LINE__);
        textures[cmd.unit].image = image;
        textures[cmd.unit].sampler = cmd.sampler;
        textures_dirty = true;
        break;
      }
      case Type::PushConstants: {
        ConstByteView block;
        if (cmd.constants_size > kMaxPushBytes || cmd.constants_size % 16 != 0 || !pool.try_subview(cmd.constants_offset, cmd.constants_size, &block)) [[unlikely]]
          return fail_at(__LINE__);
        (void)words_as_writable_bytes(ArrayView<uint32_t>(constants, kMaxPushBytes / 4)).copy_from(block);
        constant_words = cmd.constants_size / 4;
        constants_dirty = constant_words != 0;
        break;
      }
      case Type::SetViewport:
        if (!in_pass) [[unlikely]] return fail_at(__LINE__);
        {
          // (integers from the float bits: the rectangle in whole pixels, clamped to the largest image)
          const g::Viewport& v = cmd.viewport;
          const RenderRect rect{uint32_t(float_bits_round(float_bits(v.x), 0, kMaxDimension)), uint32_t(float_bits_round(float_bits(v.y), 0, kMaxDimension)),
                                uint32_t(float_bits_round(float_bits(v.width), 0, kMaxDimension)),
                                uint32_t(float_bits_round(float_bits(v.height), 0, kMaxDimension))};
          if (!viewport(rect, float_bits(v.min_depth), float_bits(v.max_depth))) [[unlikely]] return fail_at(__LINE__);
        }
        break;
      case Type::SetScissor: {
        if (!in_pass) [[unlikely]] return fail_at(__LINE__);
        const g::Extent2D e = pass_extent;
        const int64_t x0 = cmd.scissor.x > 0 ? cmd.scissor.x : 0, y0 = cmd.scissor.y > 0 ? cmd.scissor.y : 0;
        int64_t x1 = int64_t{cmd.scissor.x} + cmd.scissor.width, y1 = int64_t{cmd.scissor.y} + cmd.scissor.height;
        x1 = x1 > int64_t{e.width} ? int64_t{e.width} : x1;
        y1 = y1 > int64_t{e.height} ? int64_t{e.height} : y1;
        const RenderRect rect{uint32_t(x0), uint32_t(y0), x1 > x0 ? uint32_t(x1 - x0) : 0, y1 > y0 ? uint32_t(y1 - y0) : 0};
        const RenderState on[1] = {{def::kRsScissortestenable, 1}};
        if (!emit([&](VmwSvgaCommandWriter& w) {
              return write_set_scissor_rect(w, cid, rect) && write_set_render_states(w, cid, ArrayView<const RenderState>(on, 1));
            })) [[unlikely]]
          return fail_at(__LINE__);
        break;
      }
      case Type::Draw:
      case Type::DrawIndexed: {
        const bool indexed = cmd.type == Type::DrawIndexed;
        if (!in_pass || pipeline == nullptr || (pipeline->attribute_count != 0 && vertex_buffer == nullptr) || (indexed && index_buffer == nullptr)) [[unlikely]]
          return fail_at(__LINE__);
        if (cmd.instance_count != 1 || cmd.first_instance != 0) [[unlikely]] return fail_at(__LINE__);   // (no kFeatureInstancing)
        if ((vertex_buffer != nullptr && vertex_buffer->unmap_failed_) || (indexed && index_buffer->unmap_failed_)) [[unlikely]] return fail_at(__LINE__);
        uint32_t prim_type = 0, prims = 0;
        if (!svga_primitives(topology, cmd.count, &prim_type, &prims)) [[unlikely]] return fail_at(__LINE__);
        if (constants_dirty) {
          const ArrayView<const uint32_t> values(constants, constant_words);
          if (!emit([&](VmwSvgaCommandWriter& w) {
                const uint32_t types[2] = {def::kShadertypeVs, def::kShadertypePs};
                for (uint32_t type : types) {
                  const bool ok = gb ? write_set_gb_shaderconsts_inline(w, cid, 0, type, def::kConstTypeFloat, values)
                                     : write_set_shader_const(w, cid, 0, type, def::kConstTypeFloat, values);
                  if (!ok) [[unlikely]] return false;
                }
                return true;
              })) [[unlikely]]
            return fail_at(__LINE__);
          constants_dirty = false;
        }
        for (uint32_t u = 0; u < pipeline->texture_count; ++u) {
          if (textures[u].image == nullptr || !images_.contains(textures[u].image) || textures[u].image == depth) [[unlikely]] return fail_at(__LINE__);
          for (uint32_t n = 0; n < target_count; ++n)
            if (textures[u].image == (n == 0 ? color : extra_colors[n - 1])) [[unlikely]] return fail_at(__LINE__);
        }
        if (textures_dirty && pipeline->texture_count != 0) {
          TextureState states[kTextureUnits * 9];
          uint32_t n = 0;
          for (uint32_t u = 0; u < pipeline->texture_count; ++u) {
            const g::SamplerDesc& sd = textures[u].sampler;
            const uint32_t levels = textures[u].image->mip_levels();
            const bool mipped = levels > 1 && sd.mip_filter != g::MipFilter::None;
            const uint32_t most_detailed = uint32_t(float_bits_truncate(float_bits(sd.min_lod), 0, levels - 1));
            const uint32_t entries[9][2] = {
                {def::kTsBindTexture, textures[u].image->sid()},
                {def::kTsAddressu, svga_address(sd.address_u)},
                {def::kTsAddressv, svga_address(sd.address_v)},
                {def::kTsMagfilter, svga_filter(sd.filter)},
                {def::kTsMinfilter, svga_filter(sd.filter)},
                {def::kTsMipfilter, mipped ? svga_mip_filter(sd.mip_filter) : def::kTexFilterNone},
                {def::kTsTextureMipmapLevel, mipped ? most_detailed : 0},
                {def::kTsTextureLodBias, mipped ? float_bits(sd.lod_bias) : 0},
                {def::kTsBordercolor, border_argb(sd.border)},
            };
            for (const auto& e : entries) states[n++] = TextureState{u, e[0], e[1]};
          }
          if (!emit([&](VmwSvgaCommandWriter& w) { return write_set_texture_states(w, cid, ArrayView<const TextureState>(states, n)); })) [[unlikely]]
            return fail_at(__LINE__);
          textures_dirty = false;
        }
        if (prims == 0) break;   // (fewer vertices than one primitive: nothing is drawn)
        VertexDecl decls[g::kBaseVertexAttributes];
        const uint64_t first_vertex = indexed ? 0 : cmd.first;
        for (uint32_t a = 0; a < pipeline->attribute_count; ++a) {
          const g::VertexAttribute& at = pipeline->attributes[a];
          VertexDecl& d = decls[a];
          d.type = svga_decl_type(at.format);
          d.method = def::kDeclmethodDefault;
          usage_of(at.location, &d.usage, &d.usage_index);
          d.sid = vertex_buffer->surface_.sid;
          const uint64_t offset = vertex_offset + first_vertex * pipeline->vertex_stride + at.offset;
          if (offset > 0xFFFFFFFFu) [[unlikely]] return fail_at(__LINE__);
          d.offset = uint32_t(offset);
          d.stride = pipeline->vertex_stride;
        }
        PrimitiveRange range;
        range.prim_type = prim_type;
        range.primitive_count = prims;
        if (indexed) {
          const uint32_t width = index_type == g::IndexType::Uint16 ? 2 : 4;
          const uint64_t offset = index_offset + uint64_t{cmd.first} * width;
          if (offset > 0xFFFFFFFFu) [[unlikely]] return fail_at(__LINE__);
          range.index_sid = index_buffer->surface_.sid;
          range.index_offset = uint32_t(offset);
          range.index_stride = width;
          range.index_width = width;
          range.index_bias = cmd.vertex_offset;
        }
        if (pipeline->attribute_count == 0) [[unlikely]] return fail_at(__LINE__);   // (DRAW_PRIMITIVES needs a declaration)
        if (!emit([&](VmwSvgaCommandWriter& w) {
              return write_draw_primitives(w, cid, ArrayView<const VertexDecl>(decls, pipeline->attribute_count), ArrayView<const PrimitiveRange>(&range, 1));
            })) [[unlikely]]
          return fail_at(__LINE__);
        break;
      }
      default:
        return fail_at(__LINE__);   // (a command of a feature DeviceInfo leaves out)
    }
  }
  if (in_pass) [[unlikely]] return fail_at(__LINE__);
  return true;
}

// --- Present ---

bool VmwSvgaGraphicsDevice::present_screen_objects(VmwSvgaGfxImage& image) {
  if (parts_.screen_objects == nullptr) [[unlikely]] return false;
  const g::Extent2D e = image.extent();
  bool any = false;
  for (uint32_t unit = 0; unit < kMaxDisplayUnits; ++unit) {
    const VmwSvgaScreen s = parts_.display->screen(unit);
    if (!s.active) continue;
    // The part of the image (placed at the desktop's origin) that this screen shows.
    const int64_t left = s.x > 0 ? s.x : 0, top = s.y > 0 ? s.y : 0;
    int64_t right = int64_t{s.x} + s.width, bottom = int64_t{s.y} + s.height;
    right = right < int64_t{e.width} ? right : int64_t{e.width};
    bottom = bottom < int64_t{e.height} ? bottom : int64_t{e.height};
    if (right <= left || bottom <= top) continue;
    const ScreenRect src{int32_t(left), int32_t(top), int32_t(right), int32_t(bottom)};
    const ScreenRect dest{int32_t(left - s.x), int32_t(top - s.y), int32_t(right - s.x), int32_t(bottom - s.y)};
    if (parts_.screen_objects->blit_surface(image.sid(), e.width, e.height, src, unit, dest, {}) != ScreenStatus::Ok) [[unlikely]] return false;
    any = true;
  }
  return any;
}

// Screen targets show the display's own surfaces: the image is read back into the display's picture, which the display then sends (a CPU copy; a
// SURFACE_COPY into the target's surface would keep it on the host, but would leave the display's picture behind the screen).
bool VmwSvgaGraphicsDevice::present_screen_targets(VmwSvgaGfxImage& image) {
  const g::Extent2D e = image.extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height)) [[unlikely]] return false;
  if (!read_box(image.surface_, 0, 0, 0, e.width, e.height, words_as_writable_bytes(pixels.view()), uint64_t{e.width} * 4)) [[unlikely]] return false;
  parts_.display->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  parts_.display->present();
  return true;
}

bool VmwSvgaGraphicsDevice::present(g::IImage* image) {
  kernel::ScopedMutex guard(mutex_);
  auto* i = static_cast<VmwSvgaGfxImage*>(image);
  if (!usable() || !owns(i) || i->depth() || (i->desc().usage & g::kImagePresent) == 0 || parts_.display == nullptr) [[unlikely]] return false;
  stream_.clear();
  switch (parts_.display->backend()) {
    case DisplayBackend::LegacyUnit: return false;   // (no 3D with the legacy unit, Svga.md 7.3: PRESENT is never needed)
    case DisplayBackend::ScreenObjects: return present_screen_objects(*i);
    case DisplayBackend::ScreenTargets: return present_screen_targets(*i);
  }
  return false;
}

// --- Suspend and resume ---

GraphicsStatus VmwSvgaGraphicsDevice::evict() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_) [[unlikely]] return GraphicsStatus::NotStarted;
  if (evicted_) return GraphicsStatus::Ok;
  // Step 1: the contents into guest memory (a legacy buffer's are there already).
  bool saved = true;
  for (VmwSvgaGfxImage& image : images_) saved = saved && save_surface(image.surface_, image.saved_);
  if (guest_backed_)
    for (VmwSvgaGfxBuffer& buffer : buffers_) saved = saved && save_surface(buffer.surface_, buffer.saved_);
  if (!saved) [[unlikely]] {
    for (VmwSvgaGfxImage& image : images_) image.saved_.reset();
    for (VmwSvgaGfxBuffer& buffer : buffers_) buffer.saved_.reset();
    return GraphicsStatus::DeviceFailed;
  }
  // Then the device's objects: shaders, surfaces, the context.
  for (VmwSvgaGfxShader& shader : shaders_) {
    if (shader.shader_ != nullptr) (void)parts_.shaders->destroy(shader.shader_);
    shader.shader_ = nullptr;
  }
  for (VmwSvgaGfxImage& image : images_) destroy_surface(image.surface_);
  for (VmwSvgaGfxBuffer& buffer : buffers_) destroy_surface(buffer.surface_);
  close_context();
  evicted_ = true;
  return GraphicsStatus::Ok;
}

GraphicsStatus VmwSvgaGraphicsDevice::restore(const VmwSvgaGraphicsParts& parts) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_) [[unlikely]] return GraphicsStatus::NotStarted;
  if (!evicted_) return GraphicsStatus::Ok;
  parts_ = parts;
  const bool was_guest_backed = guest_backed_;
  GraphicsStatus status = open_context();
  // (the device came back as it went: the same kind of context, or the kept contents would not fit)
  if (status == GraphicsStatus::Ok && guest_backed_ != was_guest_backed) [[unlikely]] status = GraphicsStatus::Unsupported;
  for (VmwSvgaGfxShader& shader : shaders_)
    if (status == GraphicsStatus::Ok && !define_shader(shader)) [[unlikely]] status = GraphicsStatus::DeviceFailed;
  for (VmwSvgaGfxImage& image : images_) {
    if (status == GraphicsStatus::Ok && (!define_surface(image.surface_) || !image.saved_.has_value() ||
                                         !load_surface(image.surface_, image.saved_.value().view()))) [[unlikely]]
      status = GraphicsStatus::DeviceFailed;
    image.saved_.reset();
  }
  for (VmwSvgaGfxBuffer& buffer : buffers_) {
    if (status == GraphicsStatus::Ok) {
      const bool loaded = define_surface(buffer.surface_) &&
                          (guest_backed_ ? buffer.saved_.has_value() && load_surface(buffer.surface_, buffer.saved_.value().view())
                                         : load_surface(buffer.surface_, buffer.guest_.view()));
      if (!loaded) [[unlikely]] status = GraphicsStatus::DeviceFailed;
    }
    buffer.saved_.reset();
  }
  evicted_ = false;
  if (status != GraphicsStatus::Ok) [[unlikely]] {
    // The device cannot hold what it held: every object is lost (the caller's objects stay to be destroyed).
    lost_ = true;
  }
  return status;
}

void VmwSvgaGraphicsDevice::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_) {
    lost_ = true;
    return;
  }
  if (!evicted_) {
    for (VmwSvgaGfxShader& shader : shaders_) {
      if (shader.shader_ != nullptr) (void)parts_.shaders->destroy(shader.shader_);
      shader.shader_ = nullptr;
    }
    for (VmwSvgaGfxImage& image : images_) destroy_surface(image.surface_);
    for (VmwSvgaGfxBuffer& buffer : buffers_) destroy_surface(buffer.surface_);
    close_context();
  }
  lost_ = true;
}

}  // namespace hardware::vmw_svga

#endif  // VMW_SVGA_GRAPHICS_DEVICE
