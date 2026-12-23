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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenTargets.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaceLayout.hpp"

namespace hardware::vmw_svga {

namespace {
static_assert(layout::SVGA3dCmdDefineGBScreenTarget::kBytes == 28 && layout::SVGA3dCmdBindGBScreenTarget::kBytes == 16 &&
              layout::SVGA3dCmdUpdateGBScreenTarget::kBytes == 20 && layout::SVGA3dCmdDestroyGBScreenTarget::kBytes == 4);
constexpr uint32_t kCommandBytes = 8 + 28;
}  // namespace

const char* target_status_name(TargetStatus status) {
  switch (status) {
    case TargetStatus::Ok: return "ok";
    case TargetStatus::NotStarted: return "screen targets not available";
    case TargetStatus::BadTarget: return "no such screen target";
    case TargetStatus::BadGeometry: return "screen target geometry not supported";
    case TargetStatus::SurfaceFailed: return "screen target surface failed";
    case TargetStatus::SinkFailed: return "command could not be written";
    case TargetStatus::SyncFailed: return "display sync timed out";
  }
  return "?";
}

bool write_define_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid, uint32_t width, uint32_t height, int32_t x, int32_t y, uint32_t flags) {
  const uint32_t body[7] = {stid, width, height, static_cast<uint32_t>(x), static_cast<uint32_t>(y), flags, 0};
  return writer.command_3d(cmd::k3dDefineGbScreentarget, ArrayView<const uint32_t>(body, 7));
}

bool write_bind_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid, uint32_t sid) {
  const uint32_t body[4] = {stid, sid, 0, 0};
  return writer.command_3d(cmd::k3dBindGbScreentarget, ArrayView<const uint32_t>(body, 4));
}

bool write_update_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  const uint32_t body[5] = {stid, x, y, width, height};
  return writer.command_3d(cmd::k3dUpdateGbScreentarget, ArrayView<const uint32_t>(body, 5));
}

bool write_destroy_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid) {
  return writer.command_3d(cmd::k3dDestroyGbScreentarget, ArrayView<const uint32_t>(&stid, 1));
}

TargetStatus VmwSvgaScreenTargets::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  started_ = false;
  if (!info.mobs_usable || info.screen_target_max_width == 0 || info.screen_target_max_height == 0) [[unlikely]] return TargetStatus::NotStarted;
  format_ = info.shader_model != ShaderModel::None ? def::kB8g8r8x8Unorm : def::kX8r8g8b8;
  max_width_ = info.screen_target_max_width;
  max_height_ = info.screen_target_max_height;
  for (Target& t : targets_) t = Target{};
  started_ = true;
  return TargetStatus::Ok;
}

void VmwSvgaScreenTargets::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  for (Target& t : targets_) t = Target{};
}

TargetStatus VmwSvgaScreenTargets::send_locked(ConstByteView commands) {
  if (!sink_.submit_commands(commands)) [[unlikely]] return TargetStatus::SinkFailed;
  return TargetStatus::Ok;
}

TargetStatus VmwSvgaScreenTargets::bind_locked(uint32_t stid, uint32_t sid) {
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_bind_gb_screentarget(writer, stid, sid)) [[unlikely]] return TargetStatus::SinkFailed;
  return send_locked(writer.written());
}

TargetStatus VmwSvgaScreenTargets::create(uint32_t stid, int32_t x, int32_t y, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return TargetStatus::NotStarted;
  if (stid >= kMaxDisplayUnits || targets_[stid].defined) [[unlikely]] return TargetStatus::BadTarget;
  if (width == 0 || height == 0 || width > max_width_ || height > max_height_) [[unlikely]] return TargetStatus::BadGeometry;
  if (x < 0 || y < 0 || uint64_t(uint32_t(x)) + width > reg::kScreenRootLimit || uint64_t(uint32_t(y)) + height > reg::kScreenRootLimit) [[unlikely]]
    return TargetStatus::BadGeometry;
  GbSurfaceParams params;
  params.desc.format = format_;
  params.desc.flags = def::kSurfaceScreentarget;
  params.desc.width = width;
  params.desc.height = height;
  params.desc.mip_levels = 1;
  SurfaceMipLayout mip;
  if (surface_mip(params.desc, 0, mip) != SurfaceStatus::Ok || mip.row_pitch > UINT32_MAX) [[unlikely]] return TargetStatus::BadGeometry;
  VmwSvgaGbSurface* surface = nullptr;
  last_surface_ = surfaces_.create(params, &surface);
  if (last_surface_ != SurfaceOpStatus::Ok) [[unlikely]] return TargetStatus::SurfaceFailed;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  TargetStatus st = write_define_gb_screentarget(writer, stid, width, height, x, y, stid == 0 ? def::kStflagPrimary : 0)
                        ? send_locked(writer.written())
                        : TargetStatus::SinkFailed;
  const bool defined = st == TargetStatus::Ok;
  if (st == TargetStatus::Ok) st = bind_locked(stid, surface->sid);
  if (st != TargetStatus::Ok) [[unlikely]] {
    if (defined) {
      VmwSvgaCommandWriter undo(ByteView(buffer, sizeof(buffer)));
      if (write_destroy_gb_screentarget(undo, stid) && send_locked(undo.written()) == TargetStatus::Ok) {
        uint64_t fence = 0;
        if (fences_.emit(&fence) == FenceEmitStatus::Ok) (void)fences_.wait(fence, kDisplaySyncUs);
      }
    }
    (void)surfaces_.destroy(surface);
    return st;
  }
  Target& t = targets_[stid];
  t.surface = surface;
  t.width = width;
  t.height = height;
  t.pitch = static_cast<uint32_t>(mip.row_pitch);
  t.defined = true;
  return TargetStatus::Ok;
}

TargetStatus VmwSvgaScreenTargets::destroy(uint32_t stid) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return TargetStatus::NotStarted;
  if (stid >= kMaxDisplayUnits || !targets_[stid].defined) [[unlikely]] return TargetStatus::BadTarget;
  Target& t = targets_[stid];
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_destroy_gb_screentarget(writer, stid)) [[unlikely]] return TargetStatus::SinkFailed;
  const TargetStatus sent = send_locked(writer.written());
  if (sent != TargetStatus::Ok) [[unlikely]] return sent;   // still defined: the caller may try again
  uint64_t fence = 0;
  const bool synced = fences_.emit(&fence) == FenceEmitStatus::Ok && fences_.wait(fence, kDisplaySyncUs) == driver::FenceStatus::Done;
  VmwSvgaGbSurface* surface = t.surface;
  t = Target{};
  if (!synced) [[unlikely]] {
    // The device may still show the surface: it is not destroyed (its MOB stays with the surface manager until it is released after a reset).
    return TargetStatus::SyncFailed;
  }
  last_surface_ = surfaces_.destroy(surface);
  return last_surface_ == SurfaceOpStatus::Ok ? TargetStatus::Ok : TargetStatus::SurfaceFailed;
}

TargetStatus VmwSvgaScreenTargets::present(uint32_t stid, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return TargetStatus::NotStarted;
  if (stid >= kMaxDisplayUnits || !targets_[stid].defined) [[unlikely]] return TargetStatus::BadTarget;
  const Target& t = targets_[stid];
  if (width == 0 || height == 0 || x >= t.width || y >= t.height || width > t.width - x || height > t.height - y) [[unlikely]]
    return TargetStatus::BadGeometry;
  SurfaceBox box;
  box.x = x;
  box.y = y;
  box.w = width;
  box.h = height;
  box.d = 1;
  last_surface_ = surfaces_.upload_image(t.surface, 0, 0, box);
  if (last_surface_ != SurfaceOpStatus::Ok) [[unlikely]] return TargetStatus::SurfaceFailed;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_update_gb_screentarget(writer, stid, x, y, width, height)) [[unlikely]] return TargetStatus::SinkFailed;
  return send_locked(writer.written());
}

TargetStatus VmwSvgaScreenTargets::blank(uint32_t stid) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return TargetStatus::NotStarted;
  if (stid >= kMaxDisplayUnits || !targets_[stid].defined) [[unlikely]] return TargetStatus::BadTarget;
  return bind_locked(stid, def::kInvalidId);
}

TargetStatus VmwSvgaScreenTargets::unblank(uint32_t stid) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return TargetStatus::NotStarted;
  if (stid >= kMaxDisplayUnits || !targets_[stid].defined) [[unlikely]] return TargetStatus::BadTarget;
  return bind_locked(stid, targets_[stid].surface->sid);
}

ByteView VmwSvgaScreenTargets::pixels(uint32_t stid) const {
  kernel::ScopedMutex guard(mutex_);
  if (stid >= kMaxDisplayUnits || !targets_[stid].defined) return ByteView();
  const Target& t = targets_[stid];
  return t.surface->view().first(uint64_t{t.pitch} * t.height);
}

uint32_t VmwSvgaScreenTargets::pitch(uint32_t stid) const {
  kernel::ScopedMutex guard(mutex_);
  return stid < kMaxDisplayUnits && targets_[stid].defined ? targets_[stid].pitch : 0;
}

bool VmwSvgaScreenTargets::defined(uint32_t stid) const {
  kernel::ScopedMutex guard(mutex_);
  return stid < kMaxDisplayUnits && targets_[stid].defined;
}

uint32_t VmwSvgaScreenTargets::defined_count() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (const Target& t : targets_) n += t.defined ? 1 : 0;
  return n;
}

uint32_t VmwSvgaScreenTargets::surface_id(uint32_t stid) const {
  kernel::ScopedMutex guard(mutex_);
  return stid < kMaxDisplayUnits && targets_[stid].defined ? targets_[stid].surface->sid : def::kInvalidId;
}

}  // namespace hardware::vmw_svga
