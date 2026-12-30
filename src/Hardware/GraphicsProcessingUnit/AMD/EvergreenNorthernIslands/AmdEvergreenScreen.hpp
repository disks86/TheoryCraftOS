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

// The display of an Evergreen, Northern Islands or Trinity GPU as the desktop sees it (docs/Hardware/DriverArchitecture.md 3.14, 12.2;
// L3): a FramebufferGpu over the CPU view of the scan-out surface in VRAM, and an IMonitorSource over the outputs of AmdEvergreenKms.
//
// The desktop drives one picture: the primary output (a connected panel first, then the first connected output in BIOS order) shows a
// linear XRGB8888 surface at the start of VRAM, the area the firmware frame buffer used, below the driver's own window at the end of
// visible VRAM; its CPU view is the start of BAR 0. A second connected output is not lit (supports_multiple_displays() is false).
//
// The mode list is the primary output's (AmdEvergreenKms::modes): one entry per size, the highest refresh rate kept, the monitor's
// preferred mode first. A mode whose surface does not fit the area is not offered. Each mode set gives the Kms the clocks the GPU runs
// at (for the watermarks of 12.5) through the clock source.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenKms.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"

namespace hardware::amd_evergreen {

inline constexpr uint32_t kMaxScreenModes = 32;

struct AmdEvergreenScreenMemory {
  ByteView cpu;                 // the CPU view of the surface area (BAR 0)
  uint64_t mc_address = 0;      // the same bytes as the display controller addresses them (256-byte aligned)
  uint64_t bus_address = 0;     // the same bytes on the PCI bus (framebuffer_range)
  uint64_t vram_bytes = 0;      // all of VRAM, for video_memory()
};

class AmdEvergreenScreen final : public FramebufferGpu, public IMonitorSource {
 public:
  AmdEvergreenScreen(AmdEvergreenKms& kms, IAmdEvergreenDisplayClocks& clocks, const AmdEvergreenScreenMemory& memory, const char* name);
  AmdEvergreenScreen(const AmdEvergreenScreen&) = delete;
  AmdEvergreenScreen& operator=(const AmdEvergreenScreen&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Encoder init, detection, then the primary output's preferred mode (or the next one that sets). False when no output is connected
  // or no mode could be set.
  bool initialize() override;
  // Switches every CRTC off.
  void shutdown() override;

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override { return mode_count_; }
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_; }
  bool set_mode(uint32_t index) override;
  IMonitorSource* monitor_source() override { return this; }
  bool framebuffer_range(uint64_t* base, uint64_t* bytes) const override;

  // --- IMonitorSource (connectors are the outputs of AmdEvergreenKms)
  uint32_t connector_count() const override { return kms_.output_count(); }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override { return kms_.copy_edid(connector, out); }
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  // Suspend: the CRTCs off with their modes kept; resume: them set again (true when the picture is back).
  void suspend() { kms_.suspend(); }
  [[nodiscard]] bool resume();

  uint32_t primary_output() const { return primary_; }
  KmsStatus last_status() const { return last_; }

 private:
  uint32_t sized_modes(uint32_t connector, DisplayTiming* out, uint32_t capacity) const;
  [[nodiscard]] bool program(uint32_t connector, const DisplayTiming& mode);
  void rebuild_modes();
  bool fits(const DisplayTiming& mode) const;
  static uint32_t pitch_of(uint32_t width) { return (width + kScanoutPitchAlign - 1) & ~(kScanoutPitchAlign - 1); }

  AmdEvergreenKms& kms_;
  IAmdEvergreenDisplayClocks& clocks_;
  AmdEvergreenScreenMemory memory_;
  const char* name_;
  uint32_t primary_ = kMaxOutputs;
  uint32_t crtc_ = 0;
  DisplayTiming modes_[kMaxScreenModes];
  uint32_t mode_count_ = 0;
  uint32_t current_ = 0;
  KmsStatus last_ = KmsStatus::Ok;
};

}  // namespace hardware::amd_evergreen
