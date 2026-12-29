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

// The display the NV30/NV40 unit offers upward (docs/Hardware/DriverArchitecture.md 4.2): a linear 32-bit XRGB8888 framebuffer in VRAM
// (FramebufferGpu over the CPU's view of BAR1) shown on one head through Nv30Display, and the board's connectors with their monitors
// (IMonitorSource).
//
//   - Connectors are Nv30OutputList's; a connector is connected when Nv30Display::detect() finds a monitor (EDID, DAC load, an LVDS panel).
//   - Modes: the detailed timings of the monitor's EDID (nv30_edid_modes), or the VESA modes for an analog monitor without EDID. A flat
//     panel is driven at its own timings only (no scaler: see the status file), so it offers what its EDID gives.
//   - One monitor at a time (supports_multiple_displays() is false): the first connected connector, or the one set_display_mode() names.
//     The head is the lowest the output may use; a head that drove another output is turned off.
//   - The framebuffer is VRAM from offset 0 (the region the device keeps out of the buffer manager, kNv30FirmwareScanoutBytes), its pitch
//     4 bytes per pixel rounded up to 64.
//
// Locking: the callers serialize the IGraphicsProcessingUnit and IMonitorSource calls (the desktop's thread); Nv30Display locks its
// registers itself.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Display.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"

namespace hardware::nv_nv30 {

class Nv30DisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  static constexpr uint32_t kMaxModes = 24;

  // `framebuffer`: the CPU's view of VRAM from offset 0 (at least the scanout region); `vram_bytes` the board's VRAM. Both outlive the
  // device, as does `display`.
  Nv30DisplayDevice(Nv30Display& display, ByteView framebuffer, uint64_t vram_bytes, const char* name);
  Nv30DisplayDevice(const Nv30DisplayDevice&) = delete;
  Nv30DisplayDevice& operator=(const Nv30DisplayDevice&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Looks at every connector and lights the first connected monitor at its preferred mode. False when no monitor is found or the mode
  // set fails.
  bool initialize() override;
  // Turns the head off; the device owner hands the display back to the VBIOS state (Nv30Display::fini) when it stops.
  void shutdown() override;
  // After a resume (the heads were re-POSTed): the current mode again.
  [[nodiscard]] bool restore();

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override;
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_; }
  bool set_mode(uint32_t index) override;
  IMonitorSource* monitor_source() override { return this; }

  // --- IMonitorSource
  uint32_t connector_count() const override;
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  uint32_t primary_connector() const { return primary_; }
  uint32_t active_head() const { return head_; }
  // The pitch of a framebuffer line for `width` pixels (0 when it would not fit the CRTC's pitch).
  static uint32_t pitch_for(uint32_t width);

 private:
  struct Connector {
    bool connected = false;
    bool has_edid = false;
    uint32_t output = 0;
    uint32_t mode_count = 0;
    Nv30Mode modes[kMaxModes];
  };

  void scan(uint32_t index, Connector& c);
  [[nodiscard]] bool apply(uint32_t connector, uint32_t mode);
  bool fits(const Nv30Mode& mode) const;

  Nv30Display& display_;
  ByteView framebuffer_;
  uint64_t vram_bytes_;
  const char* name_;
  Connector connectors_[Nv30OutputList::kMaxConnectors];
  uint32_t primary_ = 0, current_ = 0, head_ = 0;
  bool lit_ = false;
};

}  // namespace hardware::nv_nv30
