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

// The Qualcomm HDMI transmitter core (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.8 step 4, 12.5 and 13.5; registers in the HdmiEdp
// companion, block HDMI):
//  - HdmiTx: the mode timing (TOTAL, ACTIVE_H, ACTIVE_V, the second field of interlaced modes, FRAME_CTRL), the AVI infoframe
//    (AVI_INFO0..3, INFOFRAME_CTRL0/1, line 1; built with hardware::Hdmi from AMD/HdmiInfoframe), the audio infoframe
//    (AUDIO_INFO0/1, SEND | CONT | SOURCE | UPDATE), the TMDS clock `extp`, and HDMI_CTRL for power on (HDMI mode, or the DVI
//    sequence ENABLE | HDMI then ENABLE alone) and power off (HDMI bit only, 20 ms before the PHY may be cut);
//  - HdmiAudio: audio clock regeneration (N and CTS of the 32 / 44.1 / 48 kHz row, the N multiplier for 88.2 .. 192 kHz),
//    AUDIO_PKT_CTRL1/2, the GC packet every frame, AUDIO_CFG (watermark 4, engine) and AUD_INT, and the reverse.
// The PHY and its PLL (15.7) are the caller's: it powers the PHY between power_on() and set_mode(true).
//
// The display path owns both objects and serializes their calls (power_off() sleeps 20 ms).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiDdc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

struct HdmiTiming {
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;   // of the frame (both fields) for interlaced modes
  bool hsync_low = false, vsync_low = false, interlaced = false;
};

struct HdmiTimingRegisters {
  uint32_t total = 0, active_h = 0, active_v = 0, vsync_total_f2 = 0, active_v_f2 = 0, frame_ctrl = 0;
};

// 12.5. False for an inconsistent timing (zero sizes, syncs outside the blanking, totals not above the active size) or values
// beyond the register fields (TOTAL 13 bits each, ACTIVE_H start 13 and end 12 bits, ACTIVE_V and the F2 registers 13 bits).
[[nodiscard]] bool hdmi_timing_registers(const HdmiTiming& t, HdmiTimingRegisters* out);

// The CTA-861 audio infoframe: type 0x84, version 1, length 10, checksum, PB1 = channel count - 1 (coding type and sample size
// "refer to stream header"), PB4 = the speaker allocation, PB5 = level shift << 3 | down-mix inhibit << 7.
struct HdmiAudioInfo {
  uint8_t channels = 2;             // 1..8
  uint8_t speaker_allocation = 0;   // CA
  uint8_t level_shift_db = 0;       // LSV 0..15
  bool downmix_inhibit = false;
};
inline constexpr uint32_t kHdmiAudioInfoframeBytes = 14;
// `out` at least 14 bytes. False for a channel count or level shift out of range.
[[nodiscard]] bool build_hdmi_audio_infoframe(const HdmiAudioInfo& info, ByteView out);

class HdmiTx {
 public:
  static constexpr uint32_t kAviInfoStride = 4, kAviInfoWords = 4, kAviLine = 1;
  static constexpr uint32_t kPowerOffWaitUs = 20'000;   // one frame at 60 Hz plus margin before the PHY is cut
  static constexpr StringView kTmdsClock = "extp";

  HdmiTx(driver::IRegisterSpace& hdmi, driver::ITimeSource& time, driver::IResourceControl& resources, const driver::PlatformDevice& device)
      : regs_(hdmi), time_(time), resources_(resources), device_(device) {}

  [[nodiscard]] HdmiError set_timing(const HdmiTiming& timing);

  // A packed AVI infoframe (17 bytes: type 0x82, version, length 13, checksum, 13 data bytes; the checksum must be right).
  [[nodiscard]] HdmiError write_avi_infoframe(ArrayView<const uint8_t> frame);
  // The AVI infoframe hardware::Hdmi builds for `mode`.
  [[nodiscard]] HdmiError write_avi_for_mode(const HdmiMode& mode);
  void clear_avi_infoframe();
  // A packed audio infoframe (14 bytes: type 0x84, version, length 10, checksum, 10 data bytes).
  [[nodiscard]] HdmiError write_audio_infoframe(ArrayView<const uint8_t> frame);
  void clear_audio_infoframe();

  // The `extp` clock at the TMDS rate and on, when the device has one (a fixed clock that cannot take the rate is used as it is).
  [[nodiscard]] HdmiError power_on(uint32_t tmds_khz);
  // HDMI_CTRL: on with an HDMI sink ENABLE | HDMI; on with a DVI sink ENABLE | HDMI, then ENABLE; off HDMI alone.
  void set_mode(bool on, bool hdmi_sink);
  // set_mode(false), the 20 ms wait, `extp` off. The caller powers the PHY down afterwards.
  void power_off();
  bool powered() const { return powered_; }

 private:
  void rmw(uint32_t offset, uint32_t clear, uint32_t set) { regs_.write32(offset, (regs_.read32(offset) & ~clear) | set); }

  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  bool powered_ = false, extp_on_ = false;
};

struct HdmiAcr {
  uint32_t select = 0;       // ACR_PKT_CTRL SELECT: 1 = 32 kHz, 2 = 44.1 kHz, 3 = 48 kHz
  uint32_t n = 0, cts = 0;   // of the base row
  uint32_t multiplier = 1;   // 1, 2 (88.2 / 96 kHz) or 4 (176.4 / 192 kHz)
};
// 13.5: false for a sample rate outside 32, 44.1, 48, 88.2, 96, 176.4, 192 kHz, no clock, or a CTS beyond 20 bits.
[[nodiscard]] bool hdmi_acr_values(uint32_t rate_hz, uint32_t tmds_khz, HdmiAcr* out);

class HdmiAudio {
 public:
  static constexpr uint32_t kFifoWatermark = 4;
  explicit HdmiAudio(driver::IRegisterSpace& hdmi) : regs_(hdmi) {}

  // 13.5 for an HDMI sink (a DVI sink carries no audio: BadArgument). `channels` 1..8.
  [[nodiscard]] HdmiError enable(uint32_t rate_hz, uint32_t channels, uint32_t tmds_khz, bool hdmi_sink);
  // ACR SEND/CONT, the GC packet, the sample send, the engine and the audio interrupts off.
  void disable();
  bool enabled() const { return enabled_; }
  const HdmiAcr& acr() const { return acr_; }

 private:
  driver::IRegisterSpace& regs_;
  HdmiAcr acr_{};
  bool enabled_ = false;
};

}  // namespace hardware::qcom_display
