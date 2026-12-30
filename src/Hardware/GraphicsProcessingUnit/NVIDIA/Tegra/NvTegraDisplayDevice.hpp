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

// The display of the platform display instance (D15; docs/Hardware/DriverArchitecture.md 4.2): a linear XRGB8888 framebuffer in DMA memory
// (FramebufferGpu) scanned out by window 0 (A) of one head (NvTegraDc: 7.2, 12.2 or 12.4) through one of the SoC's connectors (INvTegraDisplayOutput),
// with every connector and its monitor offered through IMonitorSource. The modes of a connector are the detailed timings of its monitor's EDID that the
// output carries, plus the 640x480 fail-safe mode on DisplayPort and HDMI; the preferred one is shown when a monitor appears.
//
// Showing a mode (in the order of Tegra.md 7.2 step 13 and 12): the new framebuffer is allocated before anything is taken down (a refused allocation
// leaves the screen as it was); the old output, window and head are disabled; the head is enabled with the output's DC clock (12.6); the output's own
// enable runs; the window is set up over the framebuffer. A step that fails is undone and the previous mode shown again. On nvdisplay heads the output
// LUT (1025 entries, Tegra.Tables.md) lives in DMA memory of its own and is handed to the SOR.
//
// present() writes the drawn rows out of the CPU's caches (the DC fetches from memory) and, at most every 100 ms, polls the outputs and looks at the
// connectors again (hot plug: a monitor that appears is shown, the shown one that disappears is taken down).
//
// Locking: one kernel::Mutex around every connector and mode operation and present() (they sleep); the outputs and the head are called only under it.
// Drawing is not locked (FramebufferGpu's callers serialise it, on the thread that also changes modes); the IMonitorSource queries may come from any thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayOutput.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

enum class NvTegraDisplayError : uint8_t { None, NotConnected, NoMode, OutOfMemory, Head, Output, Window };
const char* display_error_name(NvTegraDisplayError error);

class NvTegraDisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  static constexpr uint32_t kMaxOutputs = 6;
  static constexpr uint32_t kMaxModes = kSinkMaxModes + 1;
  static constexpr uint64_t kServiceIntervalUs = 100'000;
  static constexpr uint32_t kBytesPerPixel = 4;
  static constexpr uint32_t kLutEntries = 1025;
  static constexpr uint32_t kNone = 0xFFFF'FFFF;

  NvTegraDisplayDevice(allocators::IAllocator& allocator, driver::ITimeSource& time, NvTegraDc& head, const char* name);
  ~NvTegraDisplayDevice();
  NvTegraDisplayDevice(const NvTegraDisplayDevice&) = delete;
  NvTegraDisplayDevice& operator=(const NvTegraDisplayDevice&) = delete;

  // Before initialize(); false when the list is full.
  [[nodiscard]] bool add_output(INvTegraDisplayOutput& output);
  // Before initialize(): the head is attached to the shared domain (9.1), so the framebuffer is mapped among the GEM objects and the output LUT in the
  // carveout, and the head is given those addresses. `space` outlives the device.
  void use_shared_domain(NvTegraIovaSpace* space);

  // --- IHardware
  const char* name() const override { return name_; }
  // Looks at the connectors and shows the first connected one at its preferred mode. True also with nothing connected (a monitor that appears later
  // is shown by present()'s service); false when there is no connector, the output LUT could not be allocated, or every mode of the connected monitor
  // failed.
  bool initialize() override;
  void shutdown() override;

  // --- IGraphicsProcessingUnit (the modes of the connector shown)
  uint32_t mode_count() const override { return shown_ == kNone ? 0 : connectors_[shown_]->mode_count; }
  bool mode_info(uint32_t index, hardware::DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_; }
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
  // Shows connector `connector` (and only it) at width x height.
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  // --- for the instance and the tests
  // System sleep: the head and the outputs are suspended by their owners; the device only stops touching them in between.
  void suspend();
  void resume();
  uint32_t shown_connector() const { return shown_; }
  bool showing() const { return shown_ != kNone; }
  NvTegraDisplayError last_error() const { return error_; }
  int last_errno() const { return errno_; }
  // The output whose enable failed last (null: none did).
  INvTegraDisplayOutput* failed_output() const { return failed_output_; }
  const NvTegraSinkMode* mode(uint32_t connector, uint32_t index) const;
  // The addresses the head fetches from (IOVAs in the shared domain, else bus addresses).
  uint64_t framebuffer_address() const { return framebuffer_map_.mapped() ? framebuffer_map_.iova() : framebuffer_.bus(); }
  uint32_t framebuffer_pitch() const { return fb_pitch_; }
  uint64_t lut_address() const { return lut_map_.mapped() ? lut_map_.iova() : lut_.bus(); }
  // Runs the connector service now (what present() does every 100 ms).
  void service();

 private:
  struct Connector {
    INvTegraDisplayOutput* output = nullptr;
    bool connected = false;
    ByteBuffer edid;
    NvTegraSinkInfo sink;
    NvTegraSinkMode modes[kMaxModes];
    uint32_t mode_count = 0;
    explicit Connector(allocators::IAllocator& allocator) : edid(allocator) {}
  };

  // (mutex_ held)
  void service_locked();
  bool refresh_locked();
  void rebuild_modes(Connector& c);
  [[nodiscard]] bool show(uint32_t connector, uint32_t index);
  [[nodiscard]] bool bring_up(Connector& c, const NvTegraMode& mode, uint64_t address, uint32_t pitch);
  void take_down();
  int32_t find_mode(const Connector& c, uint32_t width, uint32_t height, uint32_t refresh_millihz) const;
  void show_first_connected();
  [[nodiscard]] bool fail(NvTegraDisplayError error, int code = 0) {
    error_ = error;
    errno_ = code;
    return false;
  }

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  NvTegraDc& head_;
  const char* name_;
  mutable kernel::Mutex mutex_;
  UniquePointer<Connector> connectors_[kMaxOutputs];
  uint32_t output_count_ = 0;
  uint32_t shown_ = kNone;
  uint32_t current_ = 0;
  NvTegraMode shown_mode_;
  driver::DmaBuffer framebuffer_;
  driver::DmaBuffer lut_;
  NvTegraIovaSpace* shared_ = nullptr;
  NvTegraIovaMapping framebuffer_map_;   // (after the buffers: unmapped before their memory goes)
  NvTegraIovaMapping lut_map_;
  uint32_t fb_width_ = 0, fb_height_ = 0, fb_pitch_ = 0;
  uint64_t last_service_us_ = 0;
  NvTegraDisplayError error_ = NvTegraDisplayError::None;
  int errno_ = 0;
  INvTegraDisplayOutput* failed_output_ = nullptr;
  bool started_ = false, suspended_ = false, panicked_ = false;
};

// 4 bytes per pixel rounded up to a cache line (rows never share a line in present()'s cache maintenance; the DC takes any multiple of 64 bytes).
uint32_t nv_tegra_framebuffer_pitch(uint32_t width);

}  // namespace hardware::nv_tegra
