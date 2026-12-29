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

// Connector detection of R300-R500 / RS4xx-RS7xx boards (docs/Hardware/AMD/RadeonKmsCore.Platform.md 5) behind this unit's own types:
// RadeonKmsCore's AmdRadeonConnectors makes every decision (the hot-plug trust rule, VGA/DVI/HDMI/panel/TV detection, the analogue
// conflict, the load-detection defaults, the floating RS690/RS740 DDC bus, the BIOS EDID fallback, the bits per colour), and this
// wrapper hands it the hardware steps through IAmdR300DetectHardware.
//
// Why a wrapper: RadeonKmsCore declares two different `amd_radeon::ConnectorKind` enums (AmdRadeonCombios.hpp and AmdRadeonConnector.hpp),
// so no file can include both headers, and the mode-set and BIOS headers of this unit include the COMBIOS one. Only AmdR300Detect.cpp
// includes AmdRadeonConnector.hpp (integration request in the status file).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r300 {

// The connector kinds these chips have (no DisplayPort or eDP).
enum class DetectKind : uint8_t { Vga, DviA, DviI, DviD, HdmiA, HdmiB, Lvds, Svideo, Composite, Component, NinePinDin };
const char* detect_kind_name(DetectKind kind);
bool detect_kind_is_tv(DetectKind kind);
enum class DetectStatus : uint8_t { Disconnected, Connected, Unknown };
const char* detect_status_name(DetectStatus status);

struct DetectConnector {
  static constexpr uint8_t kNone = 0xff;
  DetectKind kind = DetectKind::Vga;
  uint8_t hpd = kNone;              // hot-plug pin (0 or 1 on these chips)
  uint8_t ddc = kNone;              // DDC line id
  uint8_t analog_encoder = kNone;   // the DAC used for load detection (connectors sharing it conflict)
  bool shared_ddc = false;          // another connector uses the same DDC line
  bool tmds_encoder = false;        // the digital encoder is a TMDS one (HDMI audio)
  uint16_t native_width = 0, native_height = 0;   // a panel's native mode
};

// What the sink's EDID said (RadeonKmsCore's ConnectorSink).
struct DetectSink {
  bool present = false, digital = false, hdmi = false, audio = false, deep_color_30 = false;
  uint8_t bpc = 0;
  uint32_t max_tmds_khz = 0;
};

class IAmdR300DetectHardware {
 public:
  virtual bool hpd_sense(uint8_t pin) = 0;
  virtual bool ddc_probe(uint32_t connector) = 0;
  virtual uint32_t read_edid(uint32_t connector, ByteView out) = 0;
  virtual DetectStatus load_detect(uint32_t connector, uint8_t encoder) = 0;
  virtual void schedule_reprobe(uint32_t delay_ms) = 0;
  virtual void report_status(uint32_t connector, DetectStatus status, bool digital) = 0;

 protected:
  IAmdR300DetectHardware() = default;
  ~IAmdR300DetectHardware() = default;
};

class AmdR300Detection {
 public:
  static constexpr uint32_t kMaxConnectors = 16;
  static constexpr uint32_t kEdidBytes = 512;

  // `atom`: an AtomBIOS board (the hard-coded EDID rule is COMBIOS's); `bios_edid` the BIOS's hard-coded EDID (empty: none), copied.
  AmdR300Detection(allocators::IAllocator& allocator, const AmdR300Chip& chip, bool atom, ConstByteView bios_edid,
                   IAmdR300DetectHardware& hardware);
  ~AmdR300Detection();
  AmdR300Detection(const AmdR300Detection&) = delete;
  AmdR300Detection& operator=(const AmdR300Detection&) = delete;

  bool valid() const { return impl_.get() != nullptr; }
  // Adds a connector (the load-detection default of Platform 5 is applied); false when full or the description is refused.
  [[nodiscard]] bool add(const DetectConnector& connector);
  uint32_t count() const;
  // Detection of one connector; `force` is a user (or start-up) probe that may run destructive load detection.
  DetectStatus detect(uint32_t index, bool force);
  DetectStatus status(uint32_t index) const;
  bool use_digital(uint32_t index) const;
  DetectSink sink(uint32_t index) const;
  bool audio_sink(uint32_t index) const;
  bool ddc_ignored(uint32_t index) const;
  bool detected_by_load(uint32_t index) const;
  bool load_detect_enabled(uint32_t index) const;
  // The bits per colour to send at a mode of `clock_khz`.
  uint32_t monitor_bpc(uint32_t index, uint32_t clock_khz) const;

 private:
  struct Impl;
  UniquePointer<Impl> impl_;
};

}  // namespace hardware::amd_r300
