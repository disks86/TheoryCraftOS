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

// The display of an R600/R700 as the desktop sees it (docs/Hardware/DriverArchitecture.md 3.14, 12.2): a FramebufferGpu over the CPU
// view of the scan-out surface in VRAM, and an IMonitorSource over the outputs of AmdR600Kms.
//
// The desktop drives one picture: the primary output (the first connected one, the panel first) shows a linear XRGB8888 surface at
// the start of the VRAM area the driver keeps for the firmware frame buffer (R600R700.md 9.2: the reserved 16 MiB at the bottom of
// VRAM), whose CPU view is the start of BAR 0. A second connected output is not lit (supports_multiple_displays() is false).
//
// The mode list is the primary output's (AmdR600Kms::modes): one entry per width and height, the highest refresh rate kept, the
// monitor's preferred mode first. A mode that does not fit the surface area is not offered.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Kms.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kMaxScreenModes = 32;

struct AmdR600ScreenMemory {
  ByteView cpu;                 // the CPU view of the surface area (write-combined BAR 0)
  uint64_t mc_address = 0;      // the same bytes as the display controller addresses them
  uint64_t bus_address = 0;     // the same bytes on the PCI bus (framebuffer_range)
  uint64_t vram_bytes = 0;      // all of VRAM, for video_memory()
};

class AmdR600Screen final : public FramebufferGpu, public IMonitorSource {
 public:
  AmdR600Screen(AmdR600Kms& kms, const AmdR600ScreenMemory& memory, const char* name);
  AmdR600Screen(const AmdR600Screen&) = delete;
  AmdR600Screen& operator=(const AmdR600Screen&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Encoder init, detection, then the primary output's preferred mode (or the largest one). False when no output is connected or no
  // mode could be set.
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

  // --- IMonitorSource (connectors are the outputs of AmdR600Kms)
  uint32_t connector_count() const override { return kms_.output_count(); }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override { return kms_.copy_edid(connector, out); }
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  uint32_t primary_output() const { return primary_; }
  AmdR600KmsStatus last_status() const { return last_; }

 private:
  // The connector's modes, one per size, the preferred one first.
  uint32_t sized_modes(uint32_t connector, AmdR600Mode* out, uint32_t capacity) const;
  [[nodiscard]] bool program(uint32_t connector, const AmdR600Mode& mode);
  void rebuild_modes();
  bool fits(const AmdR600Mode& mode) const;

  AmdR600Kms& kms_;
  AmdR600ScreenMemory memory_;
  const char* name_;
  uint32_t primary_ = kMaxOutputs;
  AmdR600Mode modes_[kMaxScreenModes];
  uint32_t mode_count_ = 0;
  uint32_t current_ = 0;
  AmdR600KmsStatus last_ = AmdR600KmsStatus::Ok;
};

}  // namespace hardware::amd_r600
