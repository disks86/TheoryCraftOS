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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaces.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t kCommandBytes = 96;   // the largest fixed command here: DEFINE_GB_SURFACE_V4, 8 + 56 bytes
static_assert(layout::SVGA3dCmdDefineGBSurface::kBytes == 36 && layout::SVGA3dCmdDefineGBSurface_v2::kBytes == 44 &&
              layout::SVGA3dCmdDefineGBSurface_v3::kBytes == 52 && layout::SVGA3dCmdDefineGBSurface_v4::kBytes == 56);
static_assert(layout::SVGA3dCmdUpdateGBImage::kBytes == 36 && layout::SVGA3dCmdReadbackGBImagePartial::kBytes == 40);
static_assert(layout::SVGA3dCmdDefineSurface::kBytes == 36 && layout::SVGA3dCmdDefineSurface_v2::kBytes == 44);
static_assert(layout::SVGA3dCmdSurfaceDMA::kBytes == 28 && layout::SVGA3dCopyBox::kBytes == 36 && layout::SVGA3dCmdSurfaceDMASuffix::kBytes == 12);
constexpr uint32_t kMaxMips = 32;
constexpr uint32_t shrink(uint32_t size, uint32_t mip) { return (size >> mip) == 0 ? 1u : size >> mip; }

SurfaceOpStatus from_layout(SurfaceStatus status) {
  switch (status) {
    case SurfaceStatus::Ok: return SurfaceOpStatus::Ok;
    case SurfaceStatus::UnknownFormat:
    case SurfaceStatus::BadSize: return SurfaceOpStatus::BadSize;
    case SurfaceStatus::TooLarge: return SurfaceOpStatus::TooLarge;
  }
  return SurfaceOpStatus::BadSize;
}
}  // namespace

const char* surface_op_status_name(SurfaceOpStatus status) {
  switch (status) {
    case SurfaceOpStatus::Ok: return "ok";
    case SurfaceOpStatus::NotStarted: return "surfaces not available";
    case SurfaceOpStatus::Unsupported: return "surface feature needs a higher shader model";
    case SurfaceOpStatus::BadFlags: return "surface flags not allowed";
    case SurfaceOpStatus::BadSize: return "surface description invalid";
    case SurfaceOpStatus::TooLarge: return "surface too large";
    case SurfaceOpStatus::NoId: return "no free surface id";
    case SurfaceOpStatus::NoMemory: return "out of memory";
    case SurfaceOpStatus::NotLive: return "not a live surface";
    case SurfaceOpStatus::NotBound: return "surface backing not bound";
    case SurfaceOpStatus::SinkFailed: return "surface command could not be written";
    case SurfaceOpStatus::FenceFailed: return "surface fence failed";
  }
  return "unknown";
}

SurfaceOpStatus choose_gb_surface_variant(ShaderModel model, const GbSurfaceParams& params, GbSurfaceVariant& out) {
  const uint64_t flags = params.desc.flags;
  if ((flags & kSurfaceUnknownBits) != 0) [[unlikely]] return SurfaceOpStatus::BadFlags;
  if ((flags & def::kSurfaceScreentarget) != 0 && (flags & kScreenTargetDisallowed) != 0) [[unlikely]] return SurfaceOpStatus::BadFlags;
  const bool multisample = params.desc.multisample_count > 1 || (flags & def::kSurfaceMultisample) != 0;
  const bool sm41_features = (flags >> 32) != 0 || multisample || params.multisample_pattern != 0 || params.quality_level != 0;
  const bool sm5_features = params.buffer_byte_stride != 0;
  if (sm41_features && model < ShaderModel::Sm41) [[unlikely]] return SurfaceOpStatus::Unsupported;
  if (sm5_features && model < ShaderModel::Sm50) [[unlikely]] return SurfaceOpStatus::Unsupported;
  const uint32_t array = params.desc.array_size;
  if (array == 0) {
    // V1 carries 32 flag bits and nothing of V3/V4: a request that needs them is refused rather than shortened.
    if (sm41_features || sm5_features) [[unlikely]] return SurfaceOpStatus::BadFlags;
    out = GbSurfaceVariant::V1;
    return SurfaceOpStatus::Ok;
  }
  if (model == ShaderModel::None) [[unlikely]] return SurfaceOpStatus::Unsupported;
  const uint32_t limit = model == ShaderModel::Sm50 ? reg::kSm5MaxSurfaceArraysize : reg::kSm4MaxSurfaceArraysize;
  if (array > limit) [[unlikely]] return SurfaceOpStatus::TooLarge;
  out = model == ShaderModel::Sm50 ? GbSurfaceVariant::V4 : (model == ShaderModel::Sm41 ? GbSurfaceVariant::V3 : GbSurfaceVariant::V2);
  return SurfaceOpStatus::Ok;
}

bool write_define_gb_surface(VmwSvgaCommandWriter& writer, GbSurfaceVariant variant, uint32_t sid, const GbSurfaceParams& params) {
  const SurfaceDescription& d = params.desc;
  const uint32_t lo = static_cast<uint32_t>(d.flags), hi = static_cast<uint32_t>(d.flags >> 32);
  switch (variant) {
    case GbSurfaceVariant::V1: {
      if (hi != 0) [[unlikely]] return false;
      const uint32_t body[9] = {sid, lo, d.format, d.mip_levels, d.multisample_count, params.autogen_filter, d.width, d.height, d.depth};
      return writer.command_3d(cmd::k3dDefineGbSurface, ArrayView<const uint32_t>(body, 9));
    }
    case GbSurfaceVariant::V2: {
      if (hi != 0) [[unlikely]] return false;
      const uint32_t body[11] = {sid, lo, d.format, d.mip_levels, d.multisample_count, params.autogen_filter, d.width, d.height, d.depth,
                                 d.array_size, 0};
      return writer.command_3d(cmd::k3dDefineGbSurfaceV2, ArrayView<const uint32_t>(body, 11));
    }
    case GbSurfaceVariant::V3:
    case GbSurfaceVariant::V4: {
      const uint32_t body[14] = {sid, lo, hi, d.format, d.mip_levels, d.multisample_count, params.multisample_pattern, params.quality_level,
                                 params.autogen_filter, d.width, d.height, d.depth, d.array_size, params.buffer_byte_stride};
      if (variant == GbSurfaceVariant::V3)
        return writer.command_3d(cmd::k3dDefineGbSurfaceV3, ArrayView<const uint32_t>(body, 13));
      return writer.command_3d(cmd::k3dDefineGbSurfaceV4, ArrayView<const uint32_t>(body, 14));
    }
  }
  return false;
}

bool write_bind_gb_surface(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t mob_id) {
  const uint32_t body[2] = {sid, mob_id};
  return writer.command_3d(cmd::k3dBindGbSurface, ArrayView<const uint32_t>(body, 2));
}

bool write_gb_surface_command(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t sid) {
  if (id != cmd::k3dUpdateGbSurface && id != cmd::k3dReadbackGbSurface && id != cmd::k3dInvalidateGbSurface && id != cmd::k3dDestroyGbSurface)
      [[unlikely]]
    return false;
  const uint32_t body[1] = {sid};
  return writer.command_3d(id, ArrayView<const uint32_t>(body, 1));
}

bool write_update_gb_image(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t face, uint32_t mip, const SurfaceBox& box) {
  const uint32_t body[9] = {sid, face, mip, box.x, box.y, box.z, box.w, box.h, box.d};
  return writer.command_3d(cmd::k3dUpdateGbImage, ArrayView<const uint32_t>(body, 9));
}

bool write_gb_image_command(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t sid, uint32_t face, uint32_t mip) {
  if (id != cmd::k3dReadbackGbImage && id != cmd::k3dInvalidateGbImage) [[unlikely]] return false;
  const uint32_t body[3] = {sid, face, mip};
  return writer.command_3d(id, ArrayView<const uint32_t>(body, 3));
}

bool write_readback_gb_image_partial(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t face, uint32_t mip, const SurfaceBox& box, bool invert) {
  const uint32_t body[10] = {sid, face, mip, box.x, box.y, box.z, box.w, box.h, box.d, invert ? 1u : 0u};
  return writer.command_3d(cmd::k3dReadbackGbImagePartial, ArrayView<const uint32_t>(body, 10));
}

// ---- guest-backed ----

SurfaceOpStatus VmwSvgaGbSurfaces::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t entries = mobs_.otable_entries(def::kOtableSurface);
  if (!info.mobs_usable || entries == 0) [[unlikely]] return SurfaceOpStatus::NotStarted;
  model_ = info.shader_model;
  if (!started_) ids_.reset(entries);
  started_ = true;
  return SurfaceOpStatus::Ok;
}

void VmwSvgaGbSurfaces::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  surfaces_.clear();
  ids_.reset(0);
  started_ = false;
}

uint32_t VmwSvgaGbSurfaces::live() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(surfaces_.count());
}

SurfaceOpStatus VmwSvgaGbSurfaces::send_locked(ConstByteView commands) {
  if (commands.empty() || !sink_.submit_commands(commands)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  return SurfaceOpStatus::Ok;
}

SurfaceOpStatus VmwSvgaGbSurfaces::wait_locked() {
  uint64_t fence = 0;
  if (fences_.emit(&fence) != FenceEmitStatus::Ok || fences_.wait(fence) != driver::FenceStatus::Done) [[unlikely]] return SurfaceOpStatus::FenceFailed;
  return SurfaceOpStatus::Ok;
}

SurfaceOpStatus VmwSvgaGbSurfaces::create(const GbSurfaceParams& params, VmwSvgaGbSurface** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SurfaceOpStatus::NotStarted;
  GbSurfaceVariant variant;
  const SurfaceOpStatus chosen = choose_gb_surface_variant(model_, params, variant);
  if (chosen != SurfaceOpStatus::Ok) [[unlikely]] return chosen;
  uint64_t bytes = 0;
  const SurfaceOpStatus sized = from_layout(surface_backing_bytes(params.desc, bytes));
  if (sized != SurfaceOpStatus::Ok) [[unlikely]] return sized;
  if (bytes > 0xFFFFFFFFu) [[unlikely]] return SurfaceOpStatus::TooLarge;
  const Optional<uint32_t> sid = ids_.allocate();
  if (!sid.has_value()) [[unlikely]] return SurfaceOpStatus::NoId;
  VmwSvgaGbSurface* surface = surfaces_.emplace();
  if (surface == nullptr) [[unlikely]] {
    (void)ids_.release(sid.value());
    return SurfaceOpStatus::NoMemory;
  }
  surface->sid = sid.value();
  surface->params = params;
  surface->variant = variant;
  surface->backing_bytes = bytes;
  auto fail = [&](SurfaceOpStatus status, bool defined) {
    if (defined) {
      uint8_t undo[kCommandBytes];
      VmwSvgaCommandWriter writer(ByteView(undo, sizeof(undo)));
      if (write_gb_surface_command(writer, cmd::k3dDestroyGbSurface, surface->sid)) (void)send_locked(writer.written());
    }
    if (surface->backing != nullptr) (void)mobs_.destroy(surface->backing);
    (void)ids_.release(surface->sid);
    (void)surfaces_.erase(surface);
    return status;
  };
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter define(ByteView(buffer, sizeof(buffer)));
  if (!write_define_gb_surface(define, variant, surface->sid, params)) [[unlikely]] return fail(SurfaceOpStatus::BadFlags, false);
  const SurfaceOpStatus defined = send_locked(define.written());
  if (defined != SurfaceOpStatus::Ok) [[unlikely]] return fail(defined, false);
  // Step 1: the backing MOB and the bind.
  const MobLifeStatus mob = mobs_.create(bytes, &surface->backing);
  if (mob != MobLifeStatus::Ok) [[unlikely]]
    return fail(mob == MobLifeStatus::NoMemory ? SurfaceOpStatus::NoMemory
                                               : (mob == MobLifeStatus::TooLarge ? SurfaceOpStatus::TooLarge : SurfaceOpStatus::SinkFailed),
                true);
  VmwSvgaCommandWriter bind(ByteView(buffer, sizeof(buffer)));
  if (!write_bind_gb_surface(bind, surface->sid, surface->backing->id)) [[unlikely]] return fail(SurfaceOpStatus::SinkFailed, true);
  const SurfaceOpStatus bound = send_locked(bind.written());
  if (bound != SurfaceOpStatus::Ok) [[unlikely]] return fail(bound, true);
  surface->bound = true;
  *out = surface;
  return SurfaceOpStatus::Ok;
}

SurfaceOpStatus VmwSvgaGbSurfaces::image_check(const VmwSvgaGbSurface& surface, uint32_t layer, uint32_t mip, const SurfaceBox* box, uint64_t* offset,
                                               uint64_t* bytes) const {
  if (layer >= surface_layers(surface.params.desc)) [[unlikely]] return SurfaceOpStatus::BadSize;
  SurfaceMipLayout mip_layout;
  const SurfaceOpStatus sized = from_layout(surface_mip(surface.params.desc, mip, mip_layout));
  if (sized != SurfaceOpStatus::Ok) [[unlikely]] return sized;
  if (box != nullptr) {
    const bool inside = box->w != 0 && box->h != 0 && box->d != 0 && box->x <= mip_layout.width && box->w <= mip_layout.width - box->x &&
                        box->y <= mip_layout.height && box->h <= mip_layout.height - box->y && box->z <= mip_layout.depth &&
                        box->d <= mip_layout.depth - box->z;
    if (!inside) [[unlikely]] return SurfaceOpStatus::BadSize;
  }
  const SurfaceOpStatus placed = from_layout(surface_image_offset(surface.params.desc, layer, mip, *offset));
  if (placed != SurfaceOpStatus::Ok) [[unlikely]] return placed;
  *bytes = mip_layout.image_bytes;
  return SurfaceOpStatus::Ok;
}

SurfaceOpStatus VmwSvgaGbSurfaces::upload(VmwSvgaGbSurface* surface) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  driver::dma_clean(surface->view());
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_gb_surface_command(writer, cmd::k3dUpdateGbSurface, surface->sid)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  return send_locked(writer.written());
}

SurfaceOpStatus VmwSvgaGbSurfaces::upload_image(VmwSvgaGbSurface* surface, uint32_t layer, uint32_t mip, const SurfaceBox& box) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  uint64_t offset = 0, bytes = 0;
  const SurfaceOpStatus checked = image_check(*surface, layer, mip, &box, &offset, &bytes);
  if (checked != SurfaceOpStatus::Ok) [[unlikely]] return checked;
  driver::dma_clean(surface->view().subview(offset, bytes));
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_update_gb_image(writer, surface->sid, layer, mip, box)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  return send_locked(writer.written());
}

SurfaceOpStatus VmwSvgaGbSurfaces::readback(VmwSvgaGbSurface* surface) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_gb_surface_command(writer, cmd::k3dReadbackGbSurface, surface->sid)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  SurfaceOpStatus status = send_locked(writer.written());
  if (status == SurfaceOpStatus::Ok) status = wait_locked();
  if (status == SurfaceOpStatus::Ok) driver::dma_invalidate(surface->view());
  return status;
}

SurfaceOpStatus VmwSvgaGbSurfaces::readback_image(VmwSvgaGbSurface* surface, uint32_t layer, uint32_t mip) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  uint64_t offset = 0, bytes = 0;
  const SurfaceOpStatus checked = image_check(*surface, layer, mip, nullptr, &offset, &bytes);
  if (checked != SurfaceOpStatus::Ok) [[unlikely]] return checked;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_gb_image_command(writer, cmd::k3dReadbackGbImage, surface->sid, layer, mip)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  SurfaceOpStatus status = send_locked(writer.written());
  if (status == SurfaceOpStatus::Ok) status = wait_locked();
  if (status == SurfaceOpStatus::Ok) driver::dma_invalidate(surface->view().subview(offset, bytes));
  return status;
}

SurfaceOpStatus VmwSvgaGbSurfaces::readback_image_partial(VmwSvgaGbSurface* surface, uint32_t layer, uint32_t mip, const SurfaceBox& box, bool invert) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  uint64_t offset = 0, bytes = 0;
  const SurfaceOpStatus checked = image_check(*surface, layer, mip, &box, &offset, &bytes);
  if (checked != SurfaceOpStatus::Ok) [[unlikely]] return checked;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_readback_gb_image_partial(writer, surface->sid, layer, mip, box, invert)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  SurfaceOpStatus status = send_locked(writer.written());
  if (status == SurfaceOpStatus::Ok) status = wait_locked();
  if (status == SurfaceOpStatus::Ok) driver::dma_invalidate(surface->view().subview(offset, bytes));
  return status;
}

SurfaceOpStatus VmwSvgaGbSurfaces::invalidate(VmwSvgaGbSurface* surface) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_gb_surface_command(writer, cmd::k3dInvalidateGbSurface, surface->sid)) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  return send_locked(writer.written());
}

SurfaceOpStatus VmwSvgaGbSurfaces::unbind(VmwSvgaGbSurface* surface, bool keep_contents) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (!surface->bound) [[unlikely]] return SurfaceOpStatus::NotBound;
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  const bool written = write_gb_surface_command(writer, keep_contents ? cmd::k3dReadbackGbSurface : cmd::k3dInvalidateGbSurface, surface->sid) &&
                       write_bind_gb_surface(writer, surface->sid, def::kInvalidId);
  if (!written) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  SurfaceOpStatus status = send_locked(writer.written());
  if (status != SurfaceOpStatus::Ok) [[unlikely]] return status;
  surface->bound = false;
  if (!keep_contents) return SurfaceOpStatus::Ok;
  status = wait_locked();
  if (status == SurfaceOpStatus::Ok) driver::dma_invalidate(surface->view());
  return status;
}

SurfaceOpStatus VmwSvgaGbSurfaces::rebind(VmwSvgaGbSurface* surface, bool update) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (surface->bound) return SurfaceOpStatus::Ok;
  if (update) driver::dma_clean(surface->view());
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  bool written = write_bind_gb_surface(writer, surface->sid, surface->backing->id);
  if (update) written = written && write_gb_surface_command(writer, cmd::k3dUpdateGbSurface, surface->sid);
  if (!written) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  const SurfaceOpStatus status = send_locked(writer.written());
  if (status == SurfaceOpStatus::Ok) surface->bound = true;
  return status;
}

SurfaceOpStatus VmwSvgaGbSurfaces::destroy(VmwSvgaGbSurface* surface) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(surface)) [[unlikely]] return SurfaceOpStatus::NotLive;
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  bool written = true;
  if (surface->bound) written = write_bind_gb_surface(writer, surface->sid, def::kInvalidId);
  written = written && write_gb_surface_command(writer, cmd::k3dDestroyGbSurface, surface->sid);
  if (!written) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  const SurfaceOpStatus sent = send_locked(writer.written());
  if (sent != SurfaceOpStatus::Ok) [[unlikely]] return sent;
  // The MOB after the surface: its destroy follows in the stream, its memory waits for the fence.
  const MobLifeStatus mob = mobs_.destroy(surface->backing);
  (void)ids_.release(surface->sid);   // (a later define of this id follows the destroy in the stream)
  (void)surfaces_.erase(surface);
  return mob == MobLifeStatus::Ok ? SurfaceOpStatus::Ok : SurfaceOpStatus::FenceFailed;
}

// ---- host-backed ----

bool write_define_host_surface(VmwSvgaCommandWriter& writer, uint32_t sid, const HostSurfaceParams& p) {
  if (p.mip_levels == 0 || p.mip_levels > kMaxMips || p.width == 0 || p.height == 0 || p.depth == 0) [[unlikely]] return false;
  const bool cube = (p.flags & def::kSurfaceCubemap) != 0;
  const uint32_t faces = cube ? reg::kMaxSurfaceFaces : 1;
  // One SVGA3dSize per mip of each face, in pixels.
  uint8_t sizes[reg::kMaxSurfaceFaces * kMaxMips * layout::SVGA3dSize::kBytes];
  ByteWriter out(ByteView(sizes, sizeof(sizes)));
  for (uint32_t face = 0; face < faces; ++face)
    for (uint32_t mip = 0; mip < p.mip_levels; ++mip) {
      out.le32(shrink(p.width, mip));
      out.le32(shrink(p.height, mip));
      out.le32(shrink(p.depth, mip));
    }
  if (!out.ok()) [[unlikely]] return false;
  const ConstByteView trailing(sizes, out.position());
  uint32_t body[11] = {sid, p.flags, p.format, 0, 0, 0, 0, 0, 0, p.multisample_count, p.autogen_filter};
  for (uint32_t face = 0; face < faces; ++face) body[3 + face] = p.mip_levels;   // with CUBEMAP all six the same, else faces 1..5 are 0
  const bool v2 = p.multisample_count != 0 || p.autogen_filter != 0;
  return writer.command_3d(v2 ? cmd::k3dSurfaceDefineV2 : cmd::k3dSurfaceDefine, ArrayView<const uint32_t>(body, v2 ? 11u : 9u), trailing);
}

bool write_surface_dma(VmwSvgaCommandWriter& writer, const GuestImage& guest, uint32_t sid, uint32_t face, uint32_t mip, uint32_t transfer,
                       ArrayView<const DmaBox> boxes, uint32_t maximum_offset, uint32_t flags) {
  if (boxes.empty() || boxes.size() > VmwSvgaHostSurfaces::kMaxBoxes) [[unlikely]] return false;
  if (transfer != def::kWriteHostVram && transfer != def::kReadHostVram) [[unlikely]] return false;
  if ((flags & ~(kSurfaceDmaDiscard | kSurfaceDmaUnsynchronized)) != 0) [[unlikely]] return false;   // other bits must be 0
  uint8_t trailing[VmwSvgaHostSurfaces::kMaxBoxes * layout::SVGA3dCopyBox::kBytes + layout::SVGA3dCmdSurfaceDMASuffix::kBytes];
  ByteWriter out(ByteView(trailing, sizeof(trailing)));
  for (const DmaBox& b : boxes) {
    out.le32(b.x);
    out.le32(b.y);
    out.le32(b.z);
    out.le32(b.w);
    out.le32(b.h);
    out.le32(b.d);
    out.le32(b.src_x);
    out.le32(b.src_y);
    out.le32(b.src_z);
  }
  out.le32(layout::SVGA3dCmdSurfaceDMASuffix::kBytes);   // suffixSize
  out.le32(maximum_offset);
  out.le32(flags);
  if (!out.ok()) [[unlikely]] return false;
  const uint32_t body[7] = {guest.gmr_id, guest.offset, guest.pitch, sid, face, mip, transfer};
  return writer.command_3d(cmd::k3dSurfaceDma, ArrayView<const uint32_t>(body, 7), ConstByteView(trailing, out.position()));
}

bool write_destroy_host_surface(VmwSvgaCommandWriter& writer, uint32_t sid) {
  const uint32_t body[1] = {sid};
  return writer.command_3d(cmd::k3dSurfaceDestroy, ArrayView<const uint32_t>(body, 1));
}

SurfaceOpStatus VmwSvgaHostSurfaces::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  if (!info.has(reg::kCap3d)) [[unlikely]] return SurfaceOpStatus::NotStarted;
  if (!started_) {
    ids_.reset(kMaxSurfaces);
    for (Record& r : records_) r = Record{};
  }
  started_ = true;
  return SurfaceOpStatus::Ok;
}

uint32_t VmwSvgaHostSurfaces::live() const {
  kernel::ScopedMutex guard(mutex_);
  return ids_.used();
}

SurfaceOpStatus VmwSvgaHostSurfaces::define(const HostSurfaceParams& params, uint32_t* sid) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SurfaceOpStatus::NotStarted;
  // The format and mip count as the layout knows them (a format without a block size cannot be moved by DMA either).
  SurfaceDescription desc;
  desc.format = params.format;
  desc.width = params.width;
  desc.height = params.height;
  desc.depth = params.depth;
  desc.mip_levels = params.mip_levels;
  SurfaceMipLayout mip0;
  const SurfaceOpStatus checked = from_layout(surface_mip(desc, 0, mip0));
  if (checked != SurfaceOpStatus::Ok) [[unlikely]] return checked;
  if (params.mip_levels > kMaxMips) [[unlikely]] return SurfaceOpStatus::BadSize;
  const Optional<uint32_t> id = ids_.allocate();
  if (!id.has_value()) [[unlikely]] return SurfaceOpStatus::NoId;
  uint8_t buffer[8 + 44 + reg::kMaxSurfaceFaces * kMaxMips * layout::SVGA3dSize::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_define_host_surface(writer, id.value(), params) || !sink_.submit_commands(writer.written())) [[unlikely]] {
    (void)ids_.release(id.value());
    return writer.ok() ? SurfaceOpStatus::SinkFailed : SurfaceOpStatus::BadSize;
  }
  records_[id.value()].width = params.width;
  records_[id.value()].height = params.height;
  records_[id.value()].depth = params.depth;
  records_[id.value()].faces = static_cast<uint8_t>((params.flags & def::kSurfaceCubemap) != 0 ? reg::kMaxSurfaceFaces : 1);
  records_[id.value()].mips = static_cast<uint8_t>(params.mip_levels);
  *sid = id.value();
  return SurfaceOpStatus::Ok;
}

SurfaceOpStatus VmwSvgaHostSurfaces::dma(uint32_t sid, uint32_t face, uint32_t mip, const GuestImage& guest, ArrayView<const DmaBox> boxes,
                                         uint32_t maximum_offset, uint32_t flags, uint32_t transfer, uint64_t* fence) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SurfaceOpStatus::NotStarted;
  if (!ids_.allocated(sid)) [[unlikely]] return SurfaceOpStatus::NotLive;
  if (face >= records_[sid].faces || mip >= records_[sid].mips || boxes.empty() || boxes.size() > kMaxBoxes) [[unlikely]] return SurfaceOpStatus::BadSize;
  const Record& r = records_[sid];
  const uint32_t mw = shrink(r.width, mip), mh = shrink(r.height, mip), md = shrink(r.depth, mip);
  for (const DmaBox& b : boxes) {
    const bool inside = b.w != 0 && b.h != 0 && b.d != 0 && b.x <= mw && b.w <= mw - b.x && b.y <= mh && b.h <= mh - b.y && b.z <= md && b.d <= md - b.z;
    if (!inside) [[unlikely]] return SurfaceOpStatus::BadSize;
  }
  if (guest.gmr_id == reg::kGmrNull) [[unlikely]] return SurfaceOpStatus::BadSize;
  uint8_t buffer[8 + 28 + kMaxBoxes * layout::SVGA3dCopyBox::kBytes + layout::SVGA3dCmdSurfaceDMASuffix::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_surface_dma(writer, guest, sid, face, mip, transfer, boxes, maximum_offset, flags)) [[unlikely]] return SurfaceOpStatus::BadFlags;
  if (!sink_.submit_commands(writer.written())) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  // SURFACE_DMA runs asynchronously: the guest buffer is the device's until a later fence passed.
  uint64_t done = 0;
  if (fences_.emit(&done) != FenceEmitStatus::Ok) [[unlikely]] return SurfaceOpStatus::FenceFailed;
  if (fence != nullptr) {
    *fence = done;
    return SurfaceOpStatus::Ok;
  }
  return fences_.wait(done) == driver::FenceStatus::Done ? SurfaceOpStatus::Ok : SurfaceOpStatus::FenceFailed;
}

SurfaceOpStatus VmwSvgaHostSurfaces::upload(uint32_t sid, uint32_t face, uint32_t mip, const GuestImage& guest, ArrayView<const DmaBox> boxes,
                                            uint32_t maximum_offset, uint32_t flags, uint64_t* fence) {
  return dma(sid, face, mip, guest, boxes, maximum_offset, flags, def::kWriteHostVram, fence);
}

SurfaceOpStatus VmwSvgaHostSurfaces::download(uint32_t sid, uint32_t face, uint32_t mip, const GuestImage& guest, ArrayView<const DmaBox> boxes,
                                              uint32_t maximum_offset, uint64_t* fence) {
  return dma(sid, face, mip, guest, boxes, maximum_offset, 0, def::kReadHostVram, fence);
}

SurfaceOpStatus VmwSvgaHostSurfaces::destroy(uint32_t sid) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SurfaceOpStatus::NotStarted;
  if (!ids_.allocated(sid)) [[unlikely]] return SurfaceOpStatus::NotLive;
  uint8_t buffer[16];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_destroy_host_surface(writer, sid) || !sink_.submit_commands(writer.written())) [[unlikely]] return SurfaceOpStatus::SinkFailed;
  (void)ids_.release(sid);
  records_[sid] = Record{};
  return SurfaceOpStatus::Ok;
}

}  // namespace hardware::vmw_svga
