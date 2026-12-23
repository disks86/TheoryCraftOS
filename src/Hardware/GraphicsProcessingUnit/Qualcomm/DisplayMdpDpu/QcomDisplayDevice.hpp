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

// The display device of the unit (docs/Hardware/DriverArchitecture.md 4.2): a linear XRGB8888 framebuffer in DMA memory (FramebufferGpu)
// shown through one display path (IScanout: the DPU, MDP5 or MDP4 one) on one connector (IDisplayOutput: DisplayPort or eDP through DpOutput, HDMI through
// HdmiOutput), with the connector and its monitor offered through IMonitorSource. The modes are the EDID's detailed timings that the
// output carries, plus the 640x480 fail-safe mode every DisplayPort and HDMI sink takes (not on eDP); the preferred one is shown when a
// monitor appears.
//
// A mode change is a full modeset in the order of DisplayMdpDpu.md 12.7.5 and 10.1: the old path off (PUSH_IDLE, the INTF off, the main
// link off), the new framebuffer (allocated before the old one is given back, so a refused mode leaves the screen as it was), the sink
// woken, the link trained, the stream on, then the DPU path with its first flush and vsync. A mode that fails is undone and the previous
// one shown again.
//
// present() writes the drawn rows out of the CPU's caches (the DPU fetches from memory) and, at most every 100 ms, services the
// connector: hot plug, IRQ_HPD link checks (a lost link is retrained, or the mode set again).
//
// Locking: one kernel::Mutex around every connector and mode operation (they sleep). Drawing is not locked (FramebufferGpu's callers
// serialize it, and run on the thread that also changes modes).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScanout.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::qcom_display {

enum class DeviceError : uint8_t {
  None,
  NotStarted,     // the connector could not be started (output_error())
  NotConnected,   // nothing on the connector
  NoMode,         // the asked mode is not in the list
  OutOfMemory,    // the framebuffer could not be allocated
  Output,         // the link or stream failed (output_error())
  Scanout,        // the DPU path failed (scanout_error())
};
const char* device_error_name(DeviceError error);

class QcomDisplayDevice final : public FramebufferGpu, public IMonitorSource {
 public:
  static constexpr uint32_t kMaxModes = 24;
  static constexpr uint64_t kServiceIntervalUs = 100'000;
  static constexpr uint32_t kBytesPerPixel = 4;

  QcomDisplayDevice(allocators::IAllocator& allocator, IDisplayOutput& output, IScanout& scanout, driver::ITimeSource& time, uint8_t controller,
                    const char* name);
  ~QcomDisplayDevice();
  QcomDisplayDevice(const QcomDisplayDevice&) = delete;
  QcomDisplayDevice& operator=(const QcomDisplayDevice&) = delete;

  // --- IHardware
  const char* name() const override { return name_; }
  // Starts the connector and shows the preferred mode when a monitor is there. True also with nothing connected (refresh_connectors()
  // shows it later); false when the connector could not be started or the first mode failed.
  bool initialize() override;
  void shutdown() override;

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override { return mode_count_; }
  bool mode_info(uint32_t index, hardware::DisplayMode* out) const override;
  uint32_t current_mode() const override { return current_; }
  bool set_mode(uint32_t index) override;
  void present() override;
  void take_over_for_panic() override { __atomic_store_n(&panicked_, true, __ATOMIC_RELEASE); }
  IMonitorSource* monitor_source() override { return this; }

  // --- IMonitorSource (one connector)
  uint32_t connector_count() const override { return 1; }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override;
  uint32_t read_edid(uint32_t connector, ByteView out) override;
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override;
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override;
  bool can_set_refresh(uint32_t connector) const override { return connector == 0; }
  bool set_refresh(uint32_t connector, uint32_t refresh_millihz) override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;

  // --- for the driver instance
  // The interrupt routine's part for the connector (the MDSS chained dispatch calls it).
  bool handle_output_interrupt() { return output_.handle_interrupt(); }
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();
  bool showing() const { return showing_; }
  DeviceError last_error() const { return error_; }
  DpOutputError output_error() const { return output_error_; }
  const char* output_error_text() const { return output_.error_text(output_error_); }
  ScanoutError scanout_error() const { return scanout_error_; }
  const OutputMode* mode(uint32_t index) const { return index < mode_count_ ? &modes_[index] : nullptr; }
  ConstByteView framebuffer() const { return framebuffer_.view(); }
  uint64_t framebuffer_address() const { return framebuffer_.bus(); }
  uint32_t framebuffer_pitch() const { return fb_pitch_; }
  // Runs the connector service now (what present() does every 100 ms); for the instance's own wait loops and the tests.
  void service();

 private:
  // The output carries the mode and the display path can show it.
  bool fits(const OutputMode& mode) const;
  void rebuild_modes();
  bool refresh_locked();
  [[nodiscard]] bool show(uint32_t index);
  [[nodiscard]] bool bring_up(const OutputMode& mode, driver::DmaBuffer& buffer, uint32_t pitch);
  void take_down();
  int32_t find_mode(uint32_t width, uint32_t height, uint32_t refresh_millihz) const;
  void service_locked();
  [[nodiscard]] bool fail(DeviceError error) {
    error_ = error;
    return false;
  }

  allocators::IAllocator& allocator_;
  IDisplayOutput& output_;
  IScanout& scanout_;
  driver::ITimeSource& time_;
  uint8_t controller_;
  const char* name_;
  kernel::Mutex mutex_;
  OutputMode modes_[kMaxModes];
  uint32_t mode_count_ = 0;
  uint32_t current_ = 0;
  OutputMode shown_{};
  driver::DmaBuffer framebuffer_;
  uint32_t fb_width_ = 0, fb_height_ = 0, fb_pitch_ = 0;
  uint64_t last_service_us_ = 0;
  DeviceError error_ = DeviceError::None;
  DpOutputError output_error_ = DpOutputError::None;
  ScanoutError scanout_error_ = ScanoutError::None;
  bool started_ = false, showing_ = false, suspended_ = false, panicked_ = false;
};

// 4 bytes per pixel rounded up to a cache line, so rows never share a line in present()'s cache maintenance.
uint32_t qcom_framebuffer_pitch(uint32_t width);

}  // namespace hardware::qcom_display
