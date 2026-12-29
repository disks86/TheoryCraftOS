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

// The screen of an R300-R500 / RS4xx-RS7xx board (docs/Hardware/AMD/R300.md 12, DriverArchitecture.md 4.2): a linear 32-bit frame buffer
// in video memory that the CPU draws in through the aperture (FramebufferGpu), shown on one connector by the chip's display engine.
//
//   1. The connectors (AmdR300Connectors, from the BIOS) are detected with a forced probe (RadeonKmsCore.Platform.md 5: HPD, DDC and
//      EDID, DAC load detection on the analogue ports, the panel record for LVDS).
//   2. The connector lit is the first connected one by kind: the built-in panel, then a digital sink, then an analogue monitor, then a TV.
//   3. Its modes: an LVDS panel's native timing (COMBIOS LCD_INFO, ATOM LVDS_Info); a TV's 800x600 (the TV-out timing of the legacy
//      engine, the BIOS's TV timing on AVIVO); a monitor's EDID detailed timings, the VESA DMT modes its established and standard timings
//      list, or without an EDID the DMT modes up to 1024x768 (RadeonKmsCore.Platform.md 5: an answer without a readable EDID is still a
//      monitor). Each is kept only when the mode set's own check accepts it (AmdR300LegacyModeSet::check, AmdR300AvivoModeSet::check)
//      on CRTC 0 or 1. The mode started in is the EDID's preferred one, else the largest.
//   4. The mode set of the engine (legacy: CRTC, PLL, encoder, TV-out, watermarks; AVIVO: the ATOM tables, HDMI audio, watermarks), on
//      a frame buffer allocated for the mode (pitch a multiple of 64 pixels, XRGB8888); the old buffer is given back only after the new
//      mode is lit, so a refused mode leaves the screen as it was. A DDC/clock router is switched to the connector first.
//
// IMonitorSource reports every connector, its EDID, and re-detects on refresh_connectors() (after a hot-plug interrupt or a scheduled
// DVI re-probe); when the lit connector loses its monitor and another one has one, the screen moves there.
//
// Threads: the owner's (start, set_mode, refresh, shutdown); drawing follows FramebufferGpu's rules.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300AvivoModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Connectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Detect.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300LegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r300 {

// One mode of the lit connector.
struct ScreenMode {
  LegacyDisplayMode timing;          // the CRTC timing (the AVIVO mode set takes the same fields)
  uint32_t refresh_millihz = 0;
  bool preferred = false;
  uint32_t crtc = 0;                 // the CRTC the check accepted it on
};
uint32_t mode_refresh_millihz(const LegacyDisplayMode& mode);

// The VESA DMT modes the screen knows without an EDID detailed timing (DMT 1.13): 640x480, 800x600, 1024x768 and 1280x1024 at 60 Hz.
[[nodiscard]] bool dmt_mode(uint32_t width, uint32_t height, LegacyDisplayMode* out);
// The modes of an EDID: its detailed timings (AmdMonitor's edid_detailed_timing, the first one preferred) then the DMT modes its
// established and standard timings name at 60 Hz, without repeating a size. Returns how many went into `out`.
uint32_t edid_screen_modes(ConstByteView edid, ArrayView<ScreenMode> out);

// Video memory for the frame buffer.
class IAmdR300ScanoutMemory {
 public:
  struct Block {
    uint64_t gpu_address = 0;
    ByteView cpu;                    // the CPU view through the aperture
    uint64_t token = 0;              // the allocator's own handle
  };
  [[nodiscard]] virtual bool allocate(uint64_t bytes, Block* out) = 0;
  virtual void release(Block& block) = 0;

 protected:
  IAmdR300ScanoutMemory() = default;
  ~IAmdR300ScanoutMemory() = default;
};

// What the screen needs from the device (AmdR300Instance fills it from AmdR300Device).
struct ScreenEnvironment {
  allocators::IAllocator* allocator = nullptr;
  AmdR300Access* access = nullptr;
  AmdR300Irq* irq = nullptr;
  AmdR300Audio* audio = nullptr;                          // null without the HDMI block
  IAmdR300ScanoutMemory* memory = nullptr;
  // The BIOS.
  bool atom = false;
  amd_radeon::IAmdRadeonAtomRunner* runner = nullptr;     // AVIVO: the command tables (required there)
  const amd_atom::AmdAtomImage* atom_image = nullptr;     // AVIVO: LVDS_Info, TV info, PPLL_SS_Info (may be null)
  BiosClocks clocks;                                      // pixel PLL limits and the maximum pixel clock
  uint64_t vram_start = 0;
  BandwidthInputs bandwidth;                              // the watermark inputs besides the CRTCs
  LegacyOutputConfig legacy;                              // legacy: the encoders' BIOS data (screen_legacy_config)
  ConstByteView bios_edid;                                // COMBIOS hard-coded EDID (empty: none)
  ScreenConnectors connectors;
  // Test seams: the DDC buses and load detection (null: the screen's own over the hardware).
  IAmdR300DdcBuses* buses = nullptr;
  IAmdR300LoadDetect* load = nullptr;
};

// The legacy encoders' configuration from a COMBIOS (null: the family defaults and the registers' values).
LegacyOutputConfig screen_legacy_config(const AmdR300Chip& chip, const amd_radeon::AmdRadeonCombios* combios,
                                        amd_radeon::AmdRadeonCombiosScripts* scripts, bool has_panel, const amd_radeon::CombiosPanel& panel);

enum class ScreenStatus : uint8_t {
  Ok,
  NoServices,      // a pointer of the environment is missing
  NoConnectors,    // the BIOS lists no connector these chips can drive
  NoMonitor,       // nothing is connected
  NoModes,         // the connected sink has no mode the engine accepts
  NoMemory,        // the frame buffer could not be allocated (or has no CPU view)
  ModeSetFailed,   // every mode was refused by the mode set
  NotStarted,
};
const char* screen_status_name(ScreenStatus status);

class AmdR300Screen final : public FramebufferGpu, public IMonitorSource {
 public:
  static constexpr uint32_t kMaxModes = 16;
  static constexpr uint32_t kPitchAlignPixels = 64;
  static constexpr uint32_t kMaxDigitalLegacyKhz = 165000;   // single-link TMDS (the legacy encoders have no dual link)

  AmdR300Screen(const AmdR300Chip& chip, const ScreenEnvironment& environment);
  ~AmdR300Screen();
  AmdR300Screen(const AmdR300Screen&) = delete;
  AmdR300Screen& operator=(const AmdR300Screen&) = delete;

  [[nodiscard]] ScreenStatus start();
  ScreenStatus status() const { return status_; }
  bool lit() const { return lit_connector_ >= 0; }
  int32_t lit_connector() const { return lit_connector_; }
  const ScreenConnectors& connectors() const { return env_.connectors; }
  DetectStatus connector_status(uint32_t index) const { return detection_ ? detection_->status(index) : DetectStatus::Unknown; }
  const ScreenMode* mode(uint32_t index) const { return index < mode_count_ ? &modes_[index] : nullptr; }
  uint64_t scanout_address() const { return block_.gpu_address; }
  AmdR300LegacyModeSet* legacy_mode_set() { return legacy_.has_value() ? &legacy_.value() : nullptr; }
  AmdR300AvivoModeSet* avivo_mode_set() { return avivo_.has_value() ? &avivo_.value() : nullptr; }
  // A hot-plug interrupt was taken (the device's counter moved): the next refresh re-detects.
  void note_hotplug() { hotplug_pending_ = true; }

  // --- IHardware
  const char* name() const override { return name_; }
  bool initialize() override { return start() == ScreenStatus::Ok; }
  void shutdown() override;
  void describe(IPropertySink& sink) const override;

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override { return mode_count_; }
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_mode_; }
  bool set_mode(uint32_t index) override;
  IMonitorSource* monitor_source() override { return this; }

  // --- IMonitorSource
  uint32_t connector_count() const override { return env_.connectors.count; }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

 private:
  class OwnLoadDetect final : public IAmdR300LoadDetect {
   public:
    explicit OwnLoadDetect(AmdR300Screen& owner) : owner_(owner) {}
    DetectStatus load_detect(const ScreenConnector& connector) override;

   private:
    AmdR300Screen& owner_;
  };

  [[nodiscard]] ScreenStatus light_best();
  [[nodiscard]] ScreenStatus light(uint32_t connector);
  void build_modes(uint32_t connector);
  [[nodiscard]] bool accept(uint32_t connector, ScreenMode* mode);
  [[nodiscard]] bool program(uint32_t connector, const ScreenMode& mode);
  [[nodiscard]] bool program_legacy(uint32_t connector, const ScreenMode& mode, uint64_t address, uint32_t pitch, bool check_only);
  [[nodiscard]] bool program_avivo(uint32_t connector, const ScreenMode& mode, uint64_t address, uint32_t pitch, bool check_only);
  bool legacy_digital(uint32_t connector) const;
  [[nodiscard]] bool legacy_config(uint32_t connector, LegacyOutputConfig* config, LegacyOutput* output) const;
  [[nodiscard]] bool avivo_config(uint32_t connector, const ScreenMode& mode, AvivoOutputConfig* config) const;
  void darken();

  AmdR300Chip chip_;
  ScreenEnvironment env_;
  OwnLoadDetect own_load_;
  amd_radeon::AmdRadeonBiosScratch scratch_;
  amd_radeon::AmdRadeonI2cDevice i2c_device_;
  Optional<AmdR300DdcBuses> own_buses_;
  IAmdR300DdcBuses* buses_ = nullptr;
  Optional<AmdR300DetectHardware> hardware_;
  UniquePointer<AmdR300Detection> detection_;
  Optional<AmdR300LegacyModeSet> legacy_;
  Optional<AmdR300AvivoModeSet> avivo_;
  Optional<amd_radeon::AmdRadeonAtomEncoder> atom_encoder_;   // AVIVO DAC load detection
  bool has_lcd_ = false;
  amd_atom::AtomLegacyLcd lcd_;                                // AVIVO LVDS_Info
  amd_atom::AtomTvStandard tv_standard_ = amd_atom::AtomTvStandard::Ntsc;
  ScreenMode modes_[kMaxModes];
  uint32_t mode_count_ = 0;
  uint32_t current_mode_ = 0;
  int32_t lit_connector_ = -1;
  uint32_t lit_crtc_ = 0;
  IAmdR300ScanoutMemory::Block block_;
  ScreenStatus status_ = ScreenStatus::NotStarted;
  bool hotplug_pending_ = false;
  bool memory_failed_ = false;
  char name_[48] = {};
};

}  // namespace hardware::amd_r300
