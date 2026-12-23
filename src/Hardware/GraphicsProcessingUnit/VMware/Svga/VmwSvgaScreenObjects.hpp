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
// Screen objects of a VMware SVGA device (Svga.md 12.3; SVGA_CAP_SCREEN_OBJECT_2 with GMRs).
//
// A screen is SVGA_CMD_DEFINE_SCREEN {SVGAScreenObject: structSize 44, id 0..7, flags (HAS_ROOT always, IS_PRIMARY for id 0, and FULLSCREEN_HINT,
// DEACTIVATE, BLANKING on request), size, root, backingStore {SVGA_GMR_FRAMEBUFFER, VRAM offset, pitch}, cloneCount 0}. The backing store belongs to the
// device while the screen exists: page-aligned, inside VRAM, pitch at least width * 4. Defining an existing id redefines it. A deactivated screen has no
// backing store (it is optional and ignored there). destroy() sends DESTROY_SCREEN and then waits (3 s, Svga.md 15) for a fence behind it, so the
// caller may reuse the backing store afterwards.
//
// Presenting from guest memory: DEFINE_GMRFB {ptr, bytesPerLine, format} (formats {32, 24}, {24, 24}, {16, 16}, {16, 15}), then BLIT_GMRFB_TO_SCREEN
// {srcOrigin, destRect (screen coordinates, half-open), destScreenId} per rectangle; reading back with BLIT_SCREEN_TO_GMRFB (waited for, so the CPU
// sees the pixels); from a host-backed 3D surface with SVGA_3D_CMD_BLIT_SURFACE_TO_SCREEN (mip 0 face 0, scaling allowed) and clip rectangles
// relative to destRect. The unit keeps every rectangle inside its screen and inside the GMRFB (the device's handling of others is undefined), always
// names a screen (never SVGA_ID_INVALID), and does not send the deprecated annotation commands.
//
// Thread-safe: one lock around the bookkeeping and the commands of one call; lock order: this lock, the fences', the sink's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaModes.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

inline constexpr uint64_t kDisplaySyncUs = 3'000'000;   // Svga.md 15: display sync
inline constexpr uint32_t kScreenPageBytes = 4096;

enum class ScreenStatus : uint8_t {
  Ok,
  NotStarted,     // no SVGA_CAP_SCREEN_OBJECT_2 or no GMRs
  BadScreen,      // an id at or above 8, or a screen that is not defined
  BadGeometry,    // a zero size, a root outside the topology limit, a rectangle outside its screen or the GMRFB
  BadBacking,     // a backing store not page-aligned, outside VRAM, or with a pitch below width * 4
  BadFormat,      // a GMRFB format the device does not have
  NoGmrfb,        // a blit before DEFINE_GMRFB
  SinkFailed,
  SyncFailed,     // the fence behind the command did not pass within the limit
};
const char* screen_status_name(ScreenStatus status);

struct ScreenObjectParams {
  uint32_t id = 0;
  int32_t x = 0, y = 0;                // root: position in the virtual desktop
  uint32_t width = 0, height = 0;
  uint32_t backing_offset = 0;         // in VRAM
  uint32_t backing_pitch = 0;
  uint32_t extra_flags = 0;            // FULLSCREEN_HINT, DEACTIVATE, BLANKING
};

struct ScreenRect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;   // SVGASignedRect, half-open
};

// The commands, written whole or not at all. Flags are written as given (define() adds HAS_ROOT and IS_PRIMARY).
bool write_define_screen(VmwSvgaCommandWriter& writer, const ScreenObjectParams& params, uint32_t flags);
bool write_destroy_screen(VmwSvgaCommandWriter& writer, uint32_t id);
bool write_define_gmrfb(VmwSvgaCommandWriter& writer, uint32_t gmr_id, uint32_t offset, uint32_t bytes_per_line, uint32_t bits_per_pixel,
                        uint32_t color_depth);
bool write_blit_gmrfb_to_screen(VmwSvgaCommandWriter& writer, int32_t src_x, int32_t src_y, const ScreenRect& dest, uint32_t screen);
bool write_blit_screen_to_gmrfb(VmwSvgaCommandWriter& writer, int32_t dest_x, int32_t dest_y, const ScreenRect& src, uint32_t screen);
// SVGA_3D_CMD_BLIT_SURFACE_TO_SCREEN: {srcImage {sid, face 0, mip 0}, srcRect, destScreenId, destRect} + clip rectangles.
bool write_blit_surface_to_screen(VmwSvgaCommandWriter& writer, uint32_t sid, const ScreenRect& src, uint32_t screen, const ScreenRect& dest,
                                  ArrayView<const ScreenRect> clips);

class VmwSvgaScreenObjects {
 public:
  static constexpr uint32_t kMaxClips = 64;   // per BLIT_SURFACE_TO_SCREEN (8 + 48 + 64 * 16 bytes, far below 32 KiB)

  VmwSvgaScreenObjects(IVmwSvgaCommandSink& sink, VmwSvgaFences& fences) : sink_(sink), fences_(fences) {}
  VmwSvgaScreenObjects(const VmwSvgaScreenObjects&) = delete;
  VmwSvgaScreenObjects& operator=(const VmwSvgaScreenObjects&) = delete;

  [[nodiscard]] ScreenStatus start(const VmwSvgaDeviceInfo& info);
  void forget_all();   // the device was reset: no screen exists any more (nothing is sent)

  [[nodiscard]] ScreenStatus define(const ScreenObjectParams& params);
  // DESTROY_SCREEN and the sync.
  [[nodiscard]] ScreenStatus destroy(uint32_t id);
  // The GMRFB: `bytes` of guest memory at {gmr_id, offset} (SVGA_GMR_FRAMEBUFFER: VRAM, checked against its size).
  [[nodiscard]] ScreenStatus define_gmrfb(uint32_t gmr_id, uint32_t offset, uint64_t bytes, uint32_t bytes_per_line, uint32_t bits_per_pixel,
                                          uint32_t color_depth);
  // The GMRFB rectangle at (src_x, src_y), dest.width x dest.height, onto screen `id` at dest (screen coordinates).
  [[nodiscard]] ScreenStatus blit_to_screen(uint32_t id, uint32_t src_x, uint32_t src_y, const ScreenRect& dest);
  // Screen `id`'s rectangle `src` into the GMRFB at (dest_x, dest_y); returns after the device wrote it.
  [[nodiscard]] ScreenStatus read_screen(uint32_t id, const ScreenRect& src, uint32_t dest_x, uint32_t dest_y);
  // Host-backed surface `sid` (`surface_width` x `surface_height` at mip 0) rectangle `src` scaled onto `dest` of screen `id`, clipped to `clips`
  // (relative to dest; none: no clipping).
  [[nodiscard]] ScreenStatus blit_surface(uint32_t sid, uint32_t surface_width, uint32_t surface_height, const ScreenRect& src, uint32_t id,
                                          const ScreenRect& dest, ArrayView<const ScreenRect> clips);

  bool defined(uint32_t id) const;
  uint32_t defined_count() const;

 private:
  struct Screen {
    bool defined = false;
    bool deactivated = false;
    uint32_t width = 0, height = 0;
  };
  struct Gmrfb {
    bool defined = false;
    uint64_t bytes = 0;
    uint32_t pitch = 0;
    uint32_t bytes_per_pixel = 0;
  };
  [[nodiscard]] ScreenStatus send_locked(ConstByteView commands);
  [[nodiscard]] ScreenStatus sync_locked();
  bool rect_in_screen(const Screen& s, const ScreenRect& r) const;
  bool rect_in_gmrfb(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const;

  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  mutable kernel::Mutex mutex_;
  Screen screens_[kMaxDisplayUnits];
  Gmrfb gmrfb_;
  uint64_t vram_bytes_ = 0;
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
