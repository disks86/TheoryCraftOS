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
// The display of a VMware SVGA device as the OS sees one (Svga.md 12; docs/Hardware/DriverArchitecture.md 4.2): a FramebufferGpu over one desktop
// picture, with the display units as IMonitorSource connectors, on the back end identification chose (7.1 step 13).
//
//   Legacy display unit: the picture is the device's own framebuffer in VRAM at SVGA_REG_FB_OFFSET (VmwSvgaLegacyDisplay); drawing shows at once,
//     and present() sends SVGA_CMD_UPDATE for the changed rectangle (nothing with SVGA_REG_TRACES).
//   Screen objects: the picture lies at the start of VRAM (pitch width * 4) and is the GMRFB {SVGA_GMR_FRAMEBUFFER, 0}; each active unit is a screen
//     whose backing store follows the picture in VRAM, page-aligned. present() blits the changed rectangle to every screen it touches
//     (BLIT_GMRFB_TO_SCREEN in screen coordinates). The device owns the backing stores while the screens exist, so a new layout first destroys every
//     screen (with the display sync) before it places memory again.
//   Screen targets: the picture is guest memory of the unit's; each active unit is a screen target over its own surface (VmwSvgaScreenTargets).
//     present() copies the changed rectangle into every surface it touches on the CPU and sends UPDATE_GB_IMAGE and UPDATE_GB_SCREENTARGET (12.4:
//     the path Linux takes for a framebuffer in a plain buffer).
//
// Connectors: one per display unit ("Virtual-N"), connected below SVGA_REG_NUM_DISPLAYS (unit 0 on a device that reads 0); no EDID (the device has
// none). Modes: VmwSvgaModes' list, the device's initial mode preferred. A layout is checked against 12.1's limits and the back end's memory before
// anything changes; when a device step fails the previous layout is put back.
//
// Threads: every call takes lock_ (the desktop draws and presents from its thread, the power path from another). Drawing itself (FramebufferGpu) is
// done by one thread at a time, as for every framebuffer GPU. Lock order: lock_, then the back end's locks.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaLegacyDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaModes.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenTargets.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::vmw_svga {

struct VmwSvgaDisplayParts {
  const VmwSvgaDeviceInfo* info = nullptr;
  VmwSvgaRegisterFile* registers = nullptr;
  ByteView vram;                                  // the CPU mapping of VRAM (legacy unit, screen objects)
  VmwSvgaLegacyDisplay* legacy = nullptr;         // exactly the back end of info->backend is needed
  VmwSvgaScreenObjects* screen_objects = nullptr;
  VmwSvgaScreenTargets* screen_targets = nullptr;
};

class VmwSvgaDisplay final : public FramebufferGpu, public IMonitorSource {
 public:
  static constexpr uint32_t kMaxModes = kMaxListedModes;

  // `allocator`: the picture of the screen-target back end.
  VmwSvgaDisplay(allocators::IAllocator& allocator, const VmwSvgaDisplayParts& parts);
  VmwSvgaDisplay(const VmwSvgaDisplay&) = delete;
  VmwSvgaDisplay& operator=(const VmwSvgaDisplay&) = delete;
  ~VmwSvgaDisplay() = default;

  // --- IHardware
  const char* name() const override { return "vmware-svga"; }
  // Shows the preferred mode on unit 0, trying the next modes when one cannot be shown. False if the parts do not fit the back end or nothing could
  // be shown. Idempotent.
  bool initialize() override;
  // Every screen and screen target taken down (with the display sync), the picture's memory given back.
  void shutdown() override;

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override;
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override;
  bool set_mode(uint32_t index) override;
  void present() override;
  IMonitorSource* monitor_source() override { return this; }

  // --- IMonitorSource
  uint32_t connector_count() const override { return units_; }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;
  bool supports_multiple_displays() const override { return units_ > 1; }
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- Power and life cycle.
  // Suspend (Svga.md 15 step 1, "turn the display units off"): every screen or screen target is destroyed on the device (with the display sync) while
  // the layout is kept for restore_layout(). False if a sync did not finish. Nothing for the legacy unit (hiding the device covers it).
  [[nodiscard]] bool suspend_display();
  // The device was reset (a lost device): every screen is gone on the device's side; nothing is sent.
  void device_reset();
  // After the device came back (resume): shows the last layout again and presents the whole picture (its contents survive only for the screen-target
  // back end, whose picture is guest memory; VRAM pictures are cleared). False if it could not be shown.
  [[nodiscard]] bool restore_layout();

  // --- For the tests and the status texts.
  bool shown() const;
  bool suspended() const;
  uint32_t present_errors() const { return __atomic_load_n(&present_errors_, __ATOMIC_RELAXED); }
  uint32_t num_displays() const { return __atomic_load_n(&num_displays_, __ATOMIC_RELAXED); }
  ByteView picture() const;
  VmwSvgaScreen screen(uint32_t unit) const;
  DisplayBackend backend() const { return backend_; }

 private:
  using Layout = VmwSvgaScreen[kMaxDisplayUnits];
  // The memory the picture of a layout needs on the back end; false if it cannot have it.
  bool memory_fits(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height) const;
  bool layout_ok(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height) const;
  bool show_locked(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height);
  bool show_backend_locked(const Layout& layout, uint32_t desktop_width, uint32_t desktop_height);
  // Every screen or screen target destroyed; false if a sync did not finish (the device may still read their memory).
  [[nodiscard]] bool take_down_locked();
  void present_locked(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  void rebuild_modes_locked();
  bool single_locked(uint32_t connector, uint32_t width, uint32_t height);

  VmwSvgaDisplayParts parts_;
  DisplayBackend backend_;
  VmwSvgaDisplayLimits limits_;
  uint32_t units_ = 1;
  mutable kernel::Mutex lock_;
  ByteBuffer picture_;              // the screen-target back end's picture
  ByteView picture_view_;           // what the FramebufferGpu draws into
  Layout layout_ = {};
  uint32_t desktop_width_ = 0, desktop_height_ = 0;
  uint32_t picture_pitch_ = 0;
  uint32_t screen_offset_[kMaxDisplayUnits] = {};   // screen objects: each backing store's VRAM offset
  MonitorMode modes_[kMaxModes];
  uint32_t mode_count_ = 0;
  uint32_t num_displays_ = 0;
  uint32_t present_errors_ = 0;
  bool shown_ = false;
  bool suspended_ = false;          // suspend_display() ran: no command is sent until restore_layout()
};

}  // namespace hardware::vmw_svga
