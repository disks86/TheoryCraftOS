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

// The display of a GFX8 GPU as the desktop sees it (docs/Hardware/DriverArchitecture.md 4.2; IDriverInstance::display()): a
// FramebufferGpu over a linear scan-out surface in VRAM, lit through AmdPolarisDisplayEngine::enable_output, and an IMonitorSource over
// the engine's connectors.
//
// - The surface: linear aligned (VolcanicIslandsPolaris.md 12: scan-out surfaces use "linear aligned or the 2D display modes"),
//   ARGB8888 (memory order B, G, R, x), the pitch rounded up to 64 pixels (the linear-aligned pitch rule of 32-bit elements), at the
//   start of VRAM: the area the firmware frame buffer used, below the unit's own block at the top of the CPU window and below every block
//   the video BIOS reserves. Its CPU side is reached through the VRAM window (driver::IRegisterSpace), so drawing goes to a shadow copy
//   in system memory and present() copies the rectangle drawn on since the last present into VRAM (FramebufferGpu::take_dirty).
// - The modes: the primary connector's (AmdPolarisModes: the EDID's detailed timings and its DMT established timings; the DMT modes for a
//   sink without a usable EDID), one per size, the sink's preferred mode first, each one that the connector's signal can carry (DVI mode's
//   TMDS limits, the DP sink's link capabilities), whose surface fits the area and whose timing the CRTC takes.
// - The primary connector: a connected eDP panel first, then the first connected connector in the object table's order; it is driven
//   on CRTC 0. One picture on one monitor: supports_multiple_displays() is false, and set_display_mode() moves the picture to another
//   connector.
// - Hot plug: refresh_connectors() reads every connector's debounced HPD sense (the engine's 12.15 handling keeps it current) and reads
//   a sink's EDID (and a DP sink's receiver capabilities) again when it was plugged in; it changes no mode by itself.
//
// Threads: the drawing calls are FramebufferGpu's (one caller at a time, as the interface requires). Everything else, present()
// included, takes the screen's mutex, so the monitor layer may call the IMonitorSource side from another thread. After
// take_over_for_panic() present() no longer takes the mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisModes.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kScreenPitchAlignPixels = 64;
inline constexpr uint32_t kScreenBytesPerPixel = 4;
inline constexpr uint32_t kMaxScreenModes = 32;
inline constexpr uint32_t kScreenEdidBytes = 1024;   // the EDID kept per connector (8 blocks); a longer one is cut there
inline constexpr uint32_t kScreenCrtc = 0;

// Where the scan-out surface lives.
struct ScreenMemory {
  uint64_t vram_offset = 0;   // its offset in the VRAM window
  uint64_t bytes = 0;         // the room it has there
  uint64_t mc_address = 0;    // the same bytes as the display controller addresses them (MC_VM_FB_LOCATION base + offset; 256-byte aligned)
  uint64_t bus_address = 0;   // the same bytes on the PCI bus (framebuffer_range)
  uint64_t vram_bytes = 0;    // all of VRAM (video_memory)
  bool has_pci = false;
  PciAddress pci;
};

// The room from VRAM offset 0 up to the unit's own block at `kernel_offset` and to the first block the video BIOS reserves below it.
uint64_t scanout_area_bytes(uint64_t kernel_offset, const amd_atom::AtomScratchPlan* plan);
// The pitch in pixels of a scan-out surface `width` pixels wide (0 for a width the rounding would wrap).
uint32_t scanout_pitch(uint32_t width);
// The monitor layer's connector type of an object-table connector.
ConnectorType screen_connector_type(amd_atom::AtomConnectorType type);

class AmdPolarisScreen final : public FramebufferGpu, public IMonitorSource {
 public:
  // `engine` (started) and `vram` must outlive the screen. `name` is kept as given.
  AmdPolarisScreen(allocators::IAllocator& allocator, AmdPolarisDisplayEngine& engine, driver::IRegisterSpace& vram,
                   const ScreenMemory& memory, const char* name);
  ~AmdPolarisScreen() = default;
  AmdPolarisScreen(const AmdPolarisScreen&) = delete;
  AmdPolarisScreen& operator=(const AmdPolarisScreen&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // The connectors' sense and EDIDs, then the primary connector lit at its first mode that lights (preferred first). False when no
  // connector is connected or no mode lit. True at once when already lit.
  bool initialize() override;
  // The output off (the surface stays in VRAM).
  void shutdown() override;

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override;
  bool mode_info(uint32_t index, DisplayMode* out) const override;
  uint32_t current_mode() const override;
  // Lights the primary connector at mode `index` (the screen is cleared to black). On a failure the previous mode is lit again.
  bool set_mode(uint32_t index) override;
  void present() override;
  void take_over_for_panic() override { __atomic_store_n(&panic_, true, __ATOMIC_RELEASE); }
  IMonitorSource* monitor_source() override { return this; }
  bool pci_location(PciAddress* out) const override;
  bool framebuffer_range(uint64_t* base, uint64_t* bytes) const override;
  // All of VRAM, and the scan-out surface as the part in use (0 while nothing is lit).
  bool video_memory(uint64_t* total_bytes, uint64_t* used_bytes) const override;

  // --- IMonitorSource
  uint32_t connector_count() const override;
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  // 15.7: the display engine is stopped by the device (its outputs go dark); resume() lights the same connector and mode again once the
  // engine runs, and shows the shadow copy. True when the picture is back (or nothing was lit).
  void suspend();
  [[nodiscard]] bool resume();

  // For the boot log and the tests.
  bool lit() const;
  uint32_t primary_connector() const;   // kMaxDisplayConnectors when nothing is lit
  DisplayEngineStatus last_status() const;

 private:
  struct Sink {
    bool connected = false;
    bool probed = false;           // the EDID (and DPCD) were read since it was last plugged in
    bool panel = false;
    bool preferred = false;        // modes[0] is the sink's preferred mode
    bool dp_caps = false;          // max_rate_khz / max_lanes came from the DPCD
    uint32_t max_rate_khz = 0;
    uint8_t max_lanes = 0;
    uint32_t edid_bytes = 0;
    uint8_t edid[kScreenEdidBytes] = {};
    HdmiSinkInfo hdmi;             // the EDID's HDMI facts (hdmi false: a DVI sink, or no EDID)
    uint32_t mode_count = 0;
    DisplayOutputMode modes[kMaxScreenModes];
  };

  [[nodiscard]] bool refresh_locked();
  void probe_sink(uint32_t connector);
  void build_modes(uint32_t connector);
  [[nodiscard]] bool mode_usable(uint32_t connector, const DisplayOutputMode& mode) const;
  [[nodiscard]] uint32_t choose_primary() const;
  [[nodiscard]] amd_display::AmdDceSurface surface_for(const DisplayOutputMode& mode) const;
  [[nodiscard]] bool light(uint32_t connector, uint32_t mode);
  [[nodiscard]] bool light_once(uint32_t connector, uint32_t mode);
  void present_locked();
  [[nodiscard]] int32_t find_mode(uint32_t connector, uint32_t width, uint32_t height) const;

  allocators::IAllocator& allocator_;
  AmdPolarisDisplayEngine& engine_;
  driver::IRegisterSpace& vram_;
  ScreenMemory memory_;
  const char* name_;
  ByteBuffer shadow_;

  mutable kernel::Mutex mutex_;
  uint32_t connector_count_ = 0;
  DisplayConnector connectors_[kMaxDisplayConnectors];
  Sink sinks_[kMaxDisplayConnectors];
  bool lit_ = false;
  bool suspended_ = false;
  uint32_t primary_ = kMaxDisplayConnectors;   // the connector shown (kept over a suspend)
  uint32_t current_ = 0;                       // its mode index
  DisplayEngineStatus last_ = DisplayEngineStatus::NotStarted;
  bool panic_ = false;
};

}  // namespace hardware::amd_polaris
