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

// The firmware-driven display as the display device's backend (docs/Hardware/Broadcom/Vc4Display.FirmwareKms.md): the firmware's displays are the
// outputs, a display's fixed mode or its EDID (read through the firmware, GET_EDID_BLOCK_DISPLAY) gives the modes, and a configuration is SET_TIMING,
// SET_DISPLAY_POWER and one SET_PLANE per display (section 6). No display register is touched.
//
// The SMI vblank doorbell (section 5) is not used: the framebuffer is shown with one plane that never flips, so nothing waits for a vblank.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmwareKms.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::vc4_display {

class FkmsOutputs final : public IOutputBackend {
 public:
  // `smi`: the node's window (BCM2835/6/7, BCM2711), null on BCM2712. `dma`: how the firmware sees memory (the chip's window of section 4).
  FkmsOutputs(VcMailbox& mailbox, driver::IRegisterSpace* smi, const DmaWindow& dma) : kms_(mailbox, smi), dma_(dma) {}

  [[nodiscard]] FkmsStatus start();
  void stop();
  FirmwareKms& kms() { return kms_; }

  // --- IOutputBackend
  const char* backend_name() const override { return "firmware"; }
  uint32_t output_count() const override { return count_; }
  ConnectorType output_type(uint32_t output) const override;
  const char* output_name(uint32_t output) const override { return output < count_ ? names_[output].c_str() : ""; }
  bool detect(uint32_t output) override;
  ConstByteView edid(uint32_t output) const override;
  ArrayView<const DisplayMode> fallback_modes(uint32_t output) const override;
  [[nodiscard]] bool check_mode(uint32_t output, DisplayMode& mode) const override;
  [[nodiscard]] Optional<uint64_t> scanout_address(uint64_t physical, uint64_t bytes) const override;
  [[nodiscard]] bool apply(ArrayView<const Scanout> scanouts) override;
  void disable_all() override;
  void housekeeping() override {}
  bool take_hotplug() override { return false; }   // the firmware reports no hotplug through this interface
  bool take_retrain() override { return false; }
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override { return true; }
  const char* last_error() const override { return error_.c_str(); }

 private:
  [[nodiscard]] bool refuse(const char* what, FkmsStatus status);
  void disable_locked();

  FirmwareKms kms_;
  DmaWindow dma_;
  uint32_t count_ = 0;
  uint8_t ids_[kFkmsMaxDisplays] = {};
  FixedString<16> names_[kFkmsMaxDisplays];
  bool on_[kFkmsMaxDisplays] = {};
  bool has_fixed_[kFkmsMaxDisplays] = {};
  DisplayMode fixed_[kFkmsMaxDisplays];
  uint8_t edid_[kFkmsMaxDisplays][2 * kEdidBlockBytes] = {};
  uint32_t edid_bytes_[kFkmsMaxDisplays] = {};
  FixedString<96> error_;
};

}  // namespace hardware::vc4_display
