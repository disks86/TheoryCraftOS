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

// The display device of the unit (docs/Hardware/DriverArchitecture.md 4.2): a linear 32-bit framebuffer in DMA memory (FramebufferGpu) shown on the
// outputs of the display pipeline, and the connectors with their monitors (IMonitorSource). What drives the outputs is an IOutputBackend: the native
// pipeline (HVS, pixel valves and encoders, Vc4DisplayNative.hpp) or the firmware-driven one (Vc4DisplayFkmsOutputs.hpp). The device does what is the
// same for both: the mode lists (the monitor's EDID detailed timings, or the output's fixed modes when there is none), the choice of the primary output,
// the framebuffer (allocated before the old one is given back, so a refused configuration leaves the screen as it was), layouts of one picture over
// several monitors, the cache maintenance that makes drawing visible to the scanout engine (present()), hotplug re-detection, suspend and resume.
//
// Every configuration change is a full modeset of every output (the backend turns all outputs off and the new set on): simpler than a flip and exactly
// what the 12.4 and 12.6 sequences describe.
//
// Locking: the device's kernel::Mutex is held around every backend call, which may sleep. Drawing (FramebufferGpu) is not locked, as for every
// framebuffer device: its callers serialize drawing, and drawing never races a mode change because both run on the desktop's thread. The backends'
// interrupt routines take no lock (see the backends).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayModes.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

inline constexpr uint32_t kMaxOutputs = 8;
inline constexpr uint32_t kMaxOutputModes = 24;
inline constexpr uint64_t kHousekeepingIntervalUs = 100'000;   // present() runs the backend's periodic work at most this often

// One output in a configuration: its mode and the plane that shows the framebuffer on it.
struct Scanout {
  uint32_t output = 0;
  DisplayMode mode;
  PlaneState plane;
};

// What drives the outputs. Calls are serialized by the device (they may sleep).
class IOutputBackend {
 public:
  virtual const char* backend_name() const = 0;
  virtual uint32_t output_count() const = 0;
  virtual ConnectorType output_type(uint32_t output) const = 0;
  virtual const char* output_name(uint32_t output) const = 0;
  // Looks at the connector (may power the controller up for it). True: a monitor is there; edid() then returns what it gave (maybe nothing).
  virtual bool detect(uint32_t output) = 0;
  virtual ConstByteView edid(uint32_t output) const = 0;
  // Modes the output offers when the monitor gave no detailed timing (an HDMI sink without EDID, a TV, a firmware display with a fixed mode).
  virtual ArrayView<const DisplayMode> fallback_modes(uint32_t output) const = 0;
  // Whether the output can show the mode; it may adjust the mode as the encoder's check does (the Wi-Fi clock change). Touches no register.
  [[nodiscard]] virtual bool check_mode(uint32_t output, DisplayMode& mode) const = 0;
  // The bus address at which the scanout engine reads [physical, physical + bytes); empty when the memory lies outside its reach.
  [[nodiscard]] virtual Optional<uint64_t> scanout_address(uint64_t physical, uint64_t bytes) const = 0;
  // Every output in `scanouts` on with its mode and plane, every other output off. False: everything is off again and last_error() says why.
  [[nodiscard]] virtual bool apply(ArrayView<const Scanout> scanouts) = 0;
  virtual void disable_all() = 0;
  // The deferred half of the interrupts and the periodic work (scrambling checks; polled interrupt routines where no line was attached).
  virtual void housekeeping() = 0;
  // A hotplug interrupt came since the last call (the flag is cleared).
  virtual bool take_hotplug() = 0;
  // After detect(): a running output lost a setting the sink keeps (HDMI scrambling after a re-plug) and needs a full modeset (the flag is cleared).
  virtual bool take_retrain() = 0;
  [[nodiscard]] virtual bool suspend() = 0;
  [[nodiscard]] virtual bool resume() = 0;
  virtual const char* last_error() const = 0;

 protected:
  IOutputBackend() = default;
  ~IOutputBackend() = default;
};

enum class DeviceError : uint8_t {
  None,
  NoOutputs,          // the backend has no output
  NoMode,             // the asked mode or size is not offered by the output
  ModeRefused,        // the backend refused the configuration (backend last_error())
  OutOfMemory,        // the framebuffer could not be allocated
  OutsideDmaWindow,   // the framebuffer lies outside what the scanout engine can reach (BCM2711: the low 1 GiB)
  BadLayout,          // a layout placement outside the picture, two on one connector, or an unknown connector
  BadPlane,           // the plane over the framebuffer was refused (plane_error_name)
};
const char* device_error_name(DeviceError error);

class Vc4DisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  Vc4DisplayDevice(allocators::IAllocator& allocator, IOutputBackend& backend, driver::ITimeSource& time, const char* name);
  ~Vc4DisplayDevice();
  Vc4DisplayDevice(const Vc4DisplayDevice&) = delete;
  Vc4DisplayDevice& operator=(const Vc4DisplayDevice&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Detects every connector and shows the preferred mode of the first connected one. True also when no monitor is connected yet (nothing is shown
  // until refresh_connectors() finds one); false only when the backend has no output at all or the first configuration failed.
  bool initialize() override;
  void shutdown() override;

  // --- IGraphicsProcessingUnit: the modes of the primary output.
  uint32_t mode_count() const override { return primary_ < output_count_ ? outputs_[primary_].mode_count : 0; }
  bool mode_info(uint32_t index, hardware::DisplayMode* out) const override;
  uint32_t current_mode() const override { return primary_ < output_count_ ? outputs_[primary_].current : 0; }
  bool set_mode(uint32_t index) override;
  void present() override;
  void take_over_for_panic() override { __atomic_store_n(&panicked_, true, __ATOMIC_RELEASE); }
  IMonitorSource* monitor_source() override { return this; }

  // --- IMonitorSource
  uint32_t connector_count() const override { return output_count_; }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool can_set_refresh(uint32_t connector) const override { return connector < output_count_; }
  bool set_refresh(uint32_t connector, uint32_t refresh_millihz) override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;
  bool supports_multiple_displays() const override { return output_count_ > 1; }
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

  // --- For the driver instance
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();
  DeviceError last_error() const { return error_; }
  const char* backend_error() const { return backend_.last_error(); }
  // The outputs now showing the picture, and the full mode of one (tests, status).
  uint32_t active_outputs() const { return active_count_; }
  bool output_active(uint32_t output) const;
  const DisplayMode* output_mode(uint32_t output) const;
  uint32_t primary_output() const { return primary_; }
  uint64_t framebuffer_bus_address() const { return framebuffer_bus_; }
  ConstByteView framebuffer() const { return framebuffer_.view(); }

 private:
  struct Output {
    bool connected = false;
    DisplayMode modes[kMaxOutputModes];
    uint32_t mode_count = 0;
    uint32_t preferred = 0;
    uint32_t current = 0;
  };
  // One output of the configuration being shown or asked for.
  struct Placement {
    uint32_t output = 0;
    uint32_t mode = 0;               // index into the output's modes
    uint32_t x = 0, y = 0;           // top-left of its part of the picture
  };

  // Detects one output and rebuilds its mode list; true when anything changed.
  bool detect_output(uint32_t output);
  // refresh_connectors() with the mutex held.
  bool refresh_locked();
  // Drops the outputs of the configuration that are no longer connected or lost their mode; shows the first connected output when nothing is shown.
  void follow_connectors();
  // Makes the configuration current: a framebuffer of `width` x `height` (reused when the size is the same), the planes, the backend's apply. On failure
  // the previous configuration is shown again (or nothing, if there was none) and the error is kept.
  [[nodiscard]] bool show(const Placement* placements, uint32_t count, uint32_t width, uint32_t height);
  [[nodiscard]] bool apply_current();
  [[nodiscard]] bool build_scanouts(const Placement* placements, uint32_t count, uint64_t bus, uint32_t pitch, uint32_t width, uint32_t height,
                                    Scanout* out);
  int32_t find_mode(uint32_t output, uint32_t width, uint32_t height, uint32_t refresh_millihz) const;
  [[nodiscard]] bool fail(DeviceError error) {
    error_ = error;
    return false;
  }

  allocators::IAllocator& allocator_;
  IOutputBackend& backend_;
  driver::ITimeSource& time_;
  const char* name_;
  kernel::Mutex mutex_;
  Output outputs_[kMaxOutputs];
  uint32_t output_count_ = 0;
  uint32_t primary_ = 0;
  Placement active_[kMaxOutputs];
  uint32_t active_count_ = 0;
  driver::DmaBuffer framebuffer_;
  uint64_t framebuffer_bus_ = 0;
  uint32_t fb_width_ = 0, fb_height_ = 0, fb_pitch_ = 0;
  uint64_t last_housekeeping_us_ = 0;
  DeviceError error_ = DeviceError::None;
  bool suspended_ = false;
  bool panicked_ = false;
};

// The pitch of a framebuffer line: 4 bytes per pixel, rounded up to a cache line (the HVS fetches whole lines; a 64-byte multiple also keeps rows from
// sharing a line in the cache maintenance of present()).
uint32_t framebuffer_pitch(uint32_t width);

}  // namespace hardware::vc4_display
