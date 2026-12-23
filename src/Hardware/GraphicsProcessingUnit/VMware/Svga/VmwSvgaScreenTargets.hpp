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
// Screen targets of a VMware SVGA device (Svga.md 12.4; guest-backed objects).
//
// A screen target shows a guest-backed surface created with SVGA3D_SURFACE_SCREENTARGET: B8G8R8X8_UNORM on SM 4 devices, X8R8G8B8 otherwise (Linux's
// 32 bpp choice; no source lists other formats a screen target takes, Svga.md 19), 2D, one mip, the screen's size. create() makes that surface (its
// backing MOB zeroed), DEFINE_GB_SCREENTARGET {stid, width, height, xRoot, yRoot, flags (SVGA_STFLAG_PRIMARY for stid 0), dpi 0}, BIND_GB_SCREENTARGET
// {stid, {sid, face 0, mip 0}}; a failure takes back what was done. The CPU draws into the surface's backing (pixels(), rows pitch() bytes apart);
// present() sends UPDATE_GB_IMAGE for the box (the device loads it from the backing) and UPDATE_GB_SCREENTARGET for the rectangle. blank() binds
// SVGA3D_INVALID_ID (the screen shows black), unblank() binds the surface again. destroy() sends DESTROY_GB_SCREENTARGET, waits for a fence behind it
// (3 s, Svga.md 15), and only then destroys the surface, so the device never shows a surface that is gone.
//
// Sizes: within SVGA_REG_SCREENTARGET_MAX_WIDTH/HEIGHT; root positions within SVGA_SCREEN_ROOT_LIMIT. Thread-safe: one lock; lock order: this lock,
// the surface manager's, the MOB manager's, the fences', the sink's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaModes.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaces.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class TargetStatus : uint8_t {
  Ok,
  NotStarted,    // no guest-backed objects
  BadTarget,     // an id at or above 8, defined twice, or not defined
  BadGeometry,   // a zero size, above the screen-target maximum, a root outside the limit, a rectangle outside the target
  SurfaceFailed, // the surface could not be created, uploaded or destroyed (surface_status() says why)
  SinkFailed,
  SyncFailed,
};
const char* target_status_name(TargetStatus status);

bool write_define_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid, uint32_t width, uint32_t height, int32_t x, int32_t y, uint32_t flags);
bool write_bind_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid, uint32_t sid);   // face 0, mip 0; def::kInvalidId blanks
bool write_update_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
bool write_destroy_gb_screentarget(VmwSvgaCommandWriter& writer, uint32_t stid);

class VmwSvgaScreenTargets {
 public:
  VmwSvgaScreenTargets(IVmwSvgaCommandSink& sink, VmwSvgaFences& fences, VmwSvgaGbSurfaces& surfaces)
      : sink_(sink), fences_(fences), surfaces_(surfaces) {}
  VmwSvgaScreenTargets(const VmwSvgaScreenTargets&) = delete;
  VmwSvgaScreenTargets& operator=(const VmwSvgaScreenTargets&) = delete;

  // After the surfaces were started.
  [[nodiscard]] TargetStatus start(const VmwSvgaDeviceInfo& info);
  void forget_all();   // the device was reset (the surfaces are forgotten by their manager)

  [[nodiscard]] TargetStatus create(uint32_t stid, int32_t x, int32_t y, uint32_t width, uint32_t height);
  [[nodiscard]] TargetStatus destroy(uint32_t stid);
  [[nodiscard]] TargetStatus present(uint32_t stid, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  [[nodiscard]] TargetStatus blank(uint32_t stid);
  [[nodiscard]] TargetStatus unblank(uint32_t stid);

  // The CPU view of the target's image (empty if not defined) and its row pitch.
  ByteView pixels(uint32_t stid) const;
  uint32_t pitch(uint32_t stid) const;
  bool defined(uint32_t stid) const;
  uint32_t defined_count() const;
  uint32_t format() const { return format_; }
  SurfaceOpStatus surface_status() const { return last_surface_; }
  uint32_t surface_id(uint32_t stid) const;

 private:
  struct Target {
    VmwSvgaGbSurface* surface = nullptr;
    uint32_t width = 0, height = 0;
    uint32_t pitch = 0;
    bool defined = false;
  };
  [[nodiscard]] TargetStatus send_locked(ConstByteView commands);
  [[nodiscard]] TargetStatus bind_locked(uint32_t stid, uint32_t sid);

  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  VmwSvgaGbSurfaces& surfaces_;
  mutable kernel::Mutex mutex_;
  Target targets_[kMaxDisplayUnits];
  uint32_t format_ = 0;
  uint32_t max_width_ = 0, max_height_ = 0;
  SurfaceOpStatus last_surface_ = SurfaceOpStatus::Ok;
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
