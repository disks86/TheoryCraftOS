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

// The screen of a running AmdR300Device (what AmdR300Instance offers as display()): the connector list from the device's BIOS
// (build_screen_connectors: COMBIOS table, else the ATOM object table, else SupportedDevicesInfo), the panel record (COMBIOS LCD_INFO or
// the firmware's register settings, ATOM LVDS_Info), the hard-coded EDID, the legacy encoders' BIOS data with the COMBIOS script runner
// for external TMDS transmitters, the watermark inputs (R300.Bandwidth.md: the BIOS default clocks, the bus width, DDR on every chip of
// these families, the RS690/RS740 IntegratedSystemInfo), and the frame buffer in video memory through AmdR300Buffers.
//
// Suspend turns the output off; resume lights the same connector and mode again (the device re-posted the card).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Screen.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r300 {

// The frame buffer's memory: video memory with a CPU view (two buffers at most: the shown one and the one a mode change prepares).
class AmdR300VramScanout final : public IAmdR300ScanoutMemory {
 public:
  explicit AmdR300VramScanout(AmdR300Buffers& buffers) : buffers_(buffers) {}
  ~AmdR300VramScanout();
  AmdR300VramScanout(const AmdR300VramScanout&) = delete;
  AmdR300VramScanout& operator=(const AmdR300VramScanout&) = delete;
  [[nodiscard]] bool allocate(uint64_t bytes, Block* out) override;
  void release(Block& block) override;

 private:
  static constexpr uint32_t kSlots = 2;
  AmdR300Buffers& buffers_;
  GpuBuffer slots_[kSlots];
};

// The panel's native size and the BIOS's facts for the connectors.
struct ScreenBiosFacts {
  ConnectorSource source = ConnectorSource::None;
  bool has_panel = false;
  amd_radeon::CombiosPanel panel;     // COMBIOS boards
  uint32_t native_width = 0, native_height = 0;
};
// The connector list of the device's BIOS. False when no table gave a connector these chips can drive.
[[nodiscard]] bool build_screen_connectors(AmdR300Device& device, ScreenConnectors* out, ScreenBiosFacts* facts);
// The watermark inputs besides the CRTCs.
BandwidthInputs screen_bandwidth(AmdR300Device& device);

class AmdR300DeviceScreen {
 public:
  explicit AmdR300DeviceScreen(AmdR300Device& device);
  ~AmdR300DeviceScreen();
  AmdR300DeviceScreen(const AmdR300DeviceScreen&) = delete;
  AmdR300DeviceScreen& operator=(const AmdR300DeviceScreen&) = delete;

  [[nodiscard]] ScreenStatus start();
  void stop();
  void suspend();
  [[nodiscard]] ScreenStatus resume();
  AmdR300Screen* screen() { return screen_.get(); }
  bool lit() const { return screen_ && screen_->lit(); }
  ScreenStatus status() const { return status_; }

 private:
  AmdR300Device& device_;
  AmdR300VramScanout memory_;
  amd_radeon::AmdRadeonI2cDevice i2c_device_;
  amd_radeon::AmdRadeonCombiosI2cBuses combios_i2c_;
  UniquePointer<amd_radeon::AmdRadeonCombiosScripts> scripts_;
  ByteBuffer bios_edid_;
  UniquePointer<AmdR300Screen> screen_;
  ScreenStatus status_ = ScreenStatus::NotStarted;
};

}  // namespace hardware::amd_r300
