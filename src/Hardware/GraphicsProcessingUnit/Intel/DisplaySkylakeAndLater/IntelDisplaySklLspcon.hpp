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

// LSPCON, the DP-to-HDMI 2.0 protocol converter of some Gen9 boards (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.7): the
// dual-mode registers over I2C-over-AUX (address 0x40: HDMI ID, adaptor ID, mode change and current mode), the probe (ID, expected
// mode, switch to PCON, branch OUI -> MCA or Parade), the resume wait for hot-plug, the HDR capability byte, and the AVI infoframe
// writes of each vendor with their read-back.
//
// The port itself is driven as DisplayPort (IntelDisplaySklDpPort). The waits sleep: thread context only. Not synchronised.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class LspconVendor : uint8_t { Unknown, Mca, Parade };
enum class LspconMode : uint8_t { Ls, Pcon };
enum class [[nodiscard]] LspconStatus : uint8_t {
  Ok, NotLspcon, I2cError, AuxError, ModeTimeout, UnknownVendor, NotProbed, InfoframeLength, InfoframeTimeout, HotplugTimeout,
};
const char* lspcon_status_name(LspconStatus status);

// What the dual-mode adaptor ID says.
enum class DualModeType : uint8_t { None, Type1, Type2, Lspcon };
[[nodiscard]] DualModeType dual_mode_type(ConstByteView hdmi_id, uint8_t adaptor_id);

// The port's hot-plug live state (the hot-plug layer's).
class IHotplugLive {
 public:
  virtual bool live() = 0;

 protected:
  IHotplugLive() = default;
  ~IHotplugLive() = default;
};

class IntelDisplaySklLspcon {
 public:
  static constexpr uint8_t kAddress = 0x40, kHdmiIdOffset = 0x00, kAdaptorIdOffset = 0x10, kModeChange = 0x40, kCurrentMode = 0x41;
  static constexpr uint8_t kAdaptorLspcon = 0xA8, kAdaptorType2 = 0xA0;
  static constexpr uint32_t kOuiMca = 0x0060AD, kOuiParade = 0x001CF8;
  static constexpr uint32_t kMcaHdrCaps = 0x70003, kParadeHdrCaps = 0x511, kMcaAvi = 0x5C0, kMcaAviControl = 0x5DF,
                            kParadeAviData = 0x516, kParadeAviControl = 0x51E;
  static constexpr uint32_t kIdTries = 6, kMcaWriteTries = 5;
  static constexpr uint64_t kIdRetryUs = 1000, kModePollUs = 5000, kModeChangePollUs = 10000, kSettleParadeUs = 800'000,
                            kSettleOtherUs = 400'000, kMcaRetryUs = 50'000, kParadeBusyPollUs = 300, kHotplugTimeoutUs = 1'000'000,
                            kHotplugPollUs = 10'000;

  // `i2c` is the I2C-over-AUX bus of the port, `aux` its native AUX.
  IntelDisplaySklLspcon(IDpcdAux& aux, II2cBus& i2c, driver::ITimeSource& time) : aux_(aux), i2c_(i2c), time_(time) {}

  // Driver load (and resume before the port was active): the chip, its mode (switched to PCON), its vendor.
  [[nodiscard]] LspconStatus probe();
  // Resume: the hot-plug wait when the DPCD answers, then PCON mode again.
  [[nodiscard]] LspconStatus resume(IHotplugLive& hotplug);
  [[nodiscard]] LspconStatus read_mode(LspconMode* mode);
  [[nodiscard]] LspconStatus set_mode(LspconMode mode);
  // The HDR capability byte, bit 0.
  [[nodiscard]] LspconStatus hdr_capable(bool* capable);
  // The packed AVI infoframe (3 header bytes, then the checksum and payload) through the vendor's DPCD window.
  [[nodiscard]] LspconStatus write_avi(ConstByteView infoframe);
  // State read-out: the kick-off bit.
  [[nodiscard]] LspconStatus avi_enabled(bool* enabled);

  LspconVendor vendor() const { return vendor_; }
  bool probed() const { return probed_; }

 private:
  bool dual_mode_read(uint8_t offset, ByteView out);
  bool dual_mode_write(uint8_t offset, uint8_t value);
  LspconStatus wait_mode(LspconMode mode, uint64_t timeout_us, uint64_t poll_us);
  uint64_t settle_us() const { return vendor_ == LspconVendor::Parade ? kSettleParadeUs : kSettleOtherUs; }
  LspconStatus write_avi_mca(ConstByteView infoframe);
  LspconStatus write_avi_parade(ConstByteView infoframe);

  IDpcdAux& aux_;
  II2cBus& i2c_;
  driver::ITimeSource& time_;
  LspconVendor vendor_ = LspconVendor::Unknown;
  bool probed_ = false;
};

}  // namespace hardware::intel_display_skl
