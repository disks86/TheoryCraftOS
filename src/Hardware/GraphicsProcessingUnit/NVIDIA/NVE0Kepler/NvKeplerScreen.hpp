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

// The Kepler display as the system sees it (DriverArchitecture.md 4.2: the IGraphicsProcessingUnit and its IMonitorSource): DisplayEvo's
// NvEvoDisplayDevice, with the planes kept out of its way. Every call that may commit on the core (initialize, set_mode, set_display_mode,
// set_refresh, apply_layout, refresh_connectors) runs with the planes' lock held and the planes parked around it (NvKeplerDisplayPlanes:
// bases and overlays disabled and latched, cursors hidden, then the cursors shown again with their offsets, DisplayEvo.md 10.3), so the
// core push buffer has one user at a time and no head changes under an enabled plane. Everything else is passed straight through.
//
// Locking: the planes' mutex around the committing calls (the display device takes its own inside); drawing is not locked, as on the
// display device. take_over_for_panic() takes no lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplayPlanes.hpp"
#include "Hardware/Monitor/IMonitorSource.hpp"

namespace hardware::nv_kepler {

class NvKeplerScreen final : public IGraphicsProcessingUnit, public IMonitorSource {
 public:
  // `planes` may be null (the display runs without them).
  NvKeplerScreen(nv_evo::NvEvoDisplayDevice& device, NvKeplerDisplayPlanes* planes) : device_(device), gpu_(device), mon_(device), planes_(planes) {}
  NvKeplerScreen(const NvKeplerScreen&) = delete;
  NvKeplerScreen& operator=(const NvKeplerScreen&) = delete;

  nv_evo::NvEvoDisplayDevice& device() { return device_; }
  NvKeplerDisplayPlanes* planes() { return planes_; }

  // --- IHardware
  const char* name() const override { return gpu_.name(); }
  bool initialize() override;
  void shutdown() override { gpu_.shutdown(); }
  void describe(IPropertySink& sink) const override { gpu_.describe(sink); }

  // --- IGraphicsProcessingUnit
  uint32_t mode_count() const override { return gpu_.mode_count(); }
  bool mode_info(uint32_t index, DisplayMode* out) const override { return gpu_.mode_info(index, out); }
  uint32_t current_mode() const override { return gpu_.current_mode(); }
  bool set_mode(uint32_t index) override;
  uint32_t width() const override { return gpu_.width(); }
  uint32_t height() const override { return gpu_.height(); }
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override { gpu_.put_pixel(x, y, color); }
  void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) override { gpu_.fill_rect(x, y, w, h, color); }
  void copy_rect(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t w, uint32_t h) override {
    gpu_.copy_rect(src_x, src_y, dst_x, dst_y, w, h);
  }
  void clear(uint32_t color) override { gpu_.clear(color); }
  void blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* pixels, uint32_t pitch_pixels) override {
    gpu_.blit(x, y, w, h, pixels, pitch_pixels);
  }
  bool read_screen(ArrayView<uint32_t> out) const override { return gpu_.read_screen(out); }
  void present() override { gpu_.present(); }
  bool show_host_pixels(uint32_t resource, uint32_t width, uint32_t height, uint32_t stride_bytes) override {
    return gpu_.show_host_pixels(resource, width, height, stride_bytes);
  }
  void forget_host_pixels(uint32_t resource) override { gpu_.forget_host_pixels(resource); }
  void take_over_for_panic() override { gpu_.take_over_for_panic(); }
  IMonitorSource* monitor_source() override { return gpu_.monitor_source() != nullptr ? static_cast<IMonitorSource*>(this) : nullptr; }
  bool video_memory(uint64_t* total_bytes, uint64_t* used_bytes) const override { return gpu_.video_memory(total_bytes, used_bytes); }
  bool pci_location(PciAddress* out) const override { return gpu_.pci_location(out); }
  void set_video_memory_total(uint64_t bytes) override { gpu_.set_video_memory_total(bytes); }
  bool framebuffer_range(uint64_t* base, uint64_t* bytes) const override { return gpu_.framebuffer_range(base, bytes); }
  int32_t utilization_percent() override { return gpu_.utilization_percent(); }
  int32_t temperature_millicelsius() override { return gpu_.temperature_millicelsius(); }
  uint32_t glyph_width() const override { return gpu_.glyph_width(); }
  uint32_t glyph_height() const override { return gpu_.glyph_height(); }
  void draw_char(uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t bg) override { gpu_.draw_char(x, y, c, fg, bg); }
  void draw_text(uint32_t x, uint32_t y, const char* text, uint32_t fg, uint32_t bg) override { gpu_.draw_text(x, y, text, fg, bg); }

  // --- IMonitorSource
  uint32_t connector_count() const override { return mon_.connector_count(); }
  bool connector_info(uint32_t connector, ConnectorInfo* out) const override { return mon_.connector_info(connector, out); }
  uint32_t read_edid(uint32_t connector, ByteView out) override { return mon_.read_edid(connector, out); }
  bool refresh_connectors() override;
  bool mode_available(uint32_t connector, uint32_t width, uint32_t height) const override {
    return mon_.mode_available(connector, width, height);
  }
  uint32_t device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const override {
    return mon_.device_modes(connector, out, capacity);
  }
  bool can_set_refresh(uint32_t connector) const override { return mon_.can_set_refresh(connector); }
  bool set_refresh(uint32_t connector, uint32_t refresh_millihz) override;
  bool set_display_mode(uint32_t connector, uint32_t width, uint32_t height) override;
  bool supports_multiple_displays() const override { return mon_.supports_multiple_displays(); }
  bool apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) override;

 private:
  // Runs `call` with the planes parked (see the top of the file).
  template <class Call>
  bool parked(Call&& call) {
    if (planes_ == nullptr || !planes_->running()) return call();
    kernel::ScopedMutex lock(planes_->mutex());
    planes_->park_locked();
    const bool result = call();
    planes_->unpark_locked();
    return result;
  }

  nv_evo::NvEvoDisplayDevice& device_;
  // The same object through its public interfaces (FramebufferGpu keeps some of the interface's overrides protected).
  IGraphicsProcessingUnit& gpu_;
  IMonitorSource& mon_;
  NvKeplerDisplayPlanes* planes_;
};

}  // namespace hardware::nv_kepler
