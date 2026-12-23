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

// The display of a virtio-gpu as the OS sees one (docs/Hardware/Virtual/VirtioGpu.md section 12; docs/Hardware/DriverArchitecture.md 4.2):
// a FramebufferGpu over one guest-backed 2D resource, with the scanouts as IMonitorSource connectors.
//
// The picture ("desktop") is one 2D resource of format B8G8R8X8 (XRGB8888 on a little-endian guest) backed by one DMA block in guest
// memory; drawing goes into that memory and present() sends the damaged rectangle with TRANSFER_TO_HOST_2D (offset y x pitch + x x 4) and
// RESOURCE_FLUSH. Each connected scanout shows a rectangle of it (SET_SCANOUT); a scanout that shows nothing is disabled with the all-zero
// SET_SCANOUT.
//
// A mode change or a new layout builds the new resource first (CREATE_2D and ATTACH_BACKING queued back to back), points the scanouts at
// it, and only then unreferences the old one, whose memory is freed once UNREF was answered: no scanout ever shows a resource that is gone,
// and the device never reads freed memory.
//
// Connectors are the scanouts ("Virtual-1" ...), connected when GET_DISPLAY_INFO says `enabled`; their EDID and mode lists follow section 12
// (VgpuModes). Display changes (EVENT_DISPLAY) are taken by the device (VgpuDevice) and show here as a new display generation:
// refresh_connectors() reports them and rebuilds the mode lists. The display does not resize itself on a change; the monitor layer decides.
//
// Power: suspend_display() turns the scanouts and the cursor off before the device is suspended; resume_display() re-creates the
// framebuffer resource with its old ID from its own record and memory (the contents survive), re-sends the layout and the cursor, and
// presents the whole picture. restore_display() puts the scanouts back when a suspend failed and the device kept running.
//
// Threads: every call takes lock_ (the desktop draws and presents from its thread, the power path suspends from another). Drawing itself
// (FramebufferGpu) is done by one thread at a time, as for every framebuffer GPU.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCursor.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuModes.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::virtio_gpu {

class VgpuDisplay final : public FramebufferGpu, public IMonitorSource {
 public:
  static constexpr uint32_t kMaxScanouts = VgpuDevice::kMaxScanouts;
  static constexpr uint32_t kMaxModes = VgpuModeLimits::kMaxModes;

  VgpuDisplay(VgpuDevice& device, allocators::IAllocator& allocator)
      : device_(device), allocator_(allocator), resources_(device.control(), allocator, &device.resource_ids()), cursor_(device, resources_, allocator) {}
  VgpuDisplay(const VgpuDisplay&) = delete;
  VgpuDisplay& operator=(const VgpuDisplay&) = delete;
  ~VgpuDisplay() = default;

  // --- IHardware
  const char* name() const override { return "virtio-gpu"; }
  // Shows the preferred mode of the first connected scanout (or of scanout 0), trying the next modes when one cannot be set up. Idempotent.
  bool initialize() override;
  // Cursor off, scanouts disabled, the framebuffer resource unreferenced and its memory freed (kept for the device after a timeout).
  void shutdown() override;

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override;
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override;
  bool set_mode(uint32_t index) override;
  void present() override;
  IMonitorSource* monitor_source() override { return this; }

  // --- IMonitorSource
  uint32_t connector_count() const override { return device_.scanout_count(); }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;
  bool supports_multiple_displays() const override { return device_.scanout_count() > 1; }
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- The hardware cursor (section 12; no upper interface carries a cursor yet: see the status file's integration requests).
  [[nodiscard]] VgpuStatus set_cursor(ArrayView<const uint32_t> pixels, uint32_t hot_x, uint32_t hot_y, uint32_t connector, int32_t x, int32_t y);
  [[nodiscard]] VgpuStatus move_cursor(uint32_t connector, int32_t x, int32_t y);
  [[nodiscard]] VgpuStatus hide_cursor();

  // --- Power (section 15).
  void suspend_display();
  void restore_display();
  // After the device was reset and started again: false if the framebuffer could not be re-created (the display then shows nothing).
  [[nodiscard]] bool resume_display();
  // The device was reset (suspend, stop): nothing on the host any more; the memory the device held is freed.
  void device_reset();

  // --- For the tests and the status texts.
  uint32_t framebuffer_resource() const { return fb_id_; }
  uint32_t present_errors() const { return __atomic_load_n(&present_errors_, __ATOMIC_RELAXED); }
  VgpuResources& resources() { return resources_; }
  VgpuCursor& cursor() { return cursor_; }

 private:
  struct Placement {
    bool active = false;
    VgpuRect rect;   // the part of the picture the scanout shows
  };
  uint32_t primary_locked() const;
  void rebuild_modes_locked();
  bool show_locked(uint32_t desktop_width, uint32_t desktop_height, const Placement (&layout)[kMaxScanouts]);
  bool show_one_locked(uint32_t connector, uint32_t width, uint32_t height);
  VgpuStatus send_layout_locked(uint32_t id);
  void present_locked();

  VgpuDevice& device_;
  allocators::IAllocator& allocator_;
  VgpuResources resources_;
  VgpuCursor cursor_;
  mutable kernel::Mutex lock_;
  driver::DmaBuffer framebuffer_;
  uint32_t fb_id_ = 0;
  uint32_t fb_width_ = 0, fb_height_ = 0;
  Placement layout_[kMaxScanouts];
  MonitorMode modes_[kMaxModes];
  uint32_t mode_count_ = 0;
  uint32_t seen_generation_ = 0;
  bool suspended_ = false;
  bool cursor_was_visible_ = false;
  uint32_t present_errors_ = 0;
};

}  // namespace hardware::virtio_gpu
