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

// The display side of HD audio (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.7):
//
//   audio_pixel_clock_index   the AUD_CFG [19:16] index of a mode clock (exact match, nothing above 148500 kHz below 12, else 25200)
//   audio_hdmi_n              the N of the 297/594 MHz-class TMDS clocks per sample rate (8, 10 and 12 bpc tables)
//   audio_hblank_early_prog / audio_samples_room   the DSC 4K values of AUD_CONFIG_BE (formulas from the reference, status file)
//   IntelDisplaySklAudio      enable and disable per transcoder (AUD_CONFIG_BE, SDP split, Wa_14020863754, ELD valid / output enable
//                             with the vblank waits, AUD_CFG and AUD_M_CTS_ENABLE), the power request (AUD_FREQ_CNTRL, the pin buffer,
//                             the Gemini Lake CD clock floor) and the codec wake
//
// The waits sleep (vblanks, 1 ms): thread context. The registers shared by all transcoders are updated under a mutex.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// Waits for the next vblank of a pipe (the family unit's vblank wait).
class IAudioVblankWait {
 public:
  virtual void wait_vblank(uint8_t pipe) = 0;

 protected:
  IAudioVblankWait() = default;
  ~IAudioVblankWait() = default;
};

[[nodiscard]] uint32_t audio_pixel_clock_index(const DisplayInfo& info, uint32_t pixel_clock_khz);
// 0 when the TMDS clock / rate pair is not in the tables (the hardware then chooses N itself).
[[nodiscard]] uint32_t audio_hdmi_n(uint32_t tmds_clock_khz, uint32_t sample_rate_hz);

struct AudioStream {
  uint8_t pipe = 0, transcoder = 0;   // transcoders A-D (eDP carries no audio)
  bool dp = false, dsc = false;
  bool sdp_split = false;             // DP 2.0 parts: split audio SDPs
  uint32_t pixel_clock_khz = 0;       // the mode clock
  uint32_t port_clock_khz = 0;        // DP: the link rate (162000 ... 810000); HDMI: the TMDS clock
  uint8_t lanes = 0;
  uint32_t compressed_bpp_x16 = 0;    // DSC
  uint32_t cdclk_khz = 0;
  uint32_t hdisplay = 0, htotal = 0, vdisplay = 0;
  uint32_t sample_rate_hz = 0;        // HDMI N table (0: not known)
};
// The AUD_CONFIG_BE hblank start count value before bucketing (may be negative) and the samples per line room.
[[nodiscard]] int64_t audio_hblank_early_prog(const AudioStream& s);
[[nodiscard]] uint32_t audio_samples_room(const AudioStream& s);

enum class [[nodiscard]] AudioStatus : uint8_t { Ok, NoSuchTranscoder, BadStream, DeviceNotAnswering };
const char* audio_status_name(AudioStatus status);

class IntelDisplaySklAudio {
 public:
  static constexpr uint32_t kAudCfg = 0x65000, kAudMCtsEnable = 0x65028, kAudDp2Ctrl = 0x650BC, kStride = 0x100;
  static constexpr uint32_t kPinEldCpVld = 0x650C0, kFreqCntrl = 0x65900, kConfigBe = 0x65EF0, kChickenBit = 0x65F10, kChickenBit3 = 0x65F1C,
                            kPinBufCtl = 0x48414;
  static constexpr uint32_t kCfgNValueIndex = 1u << 29, kCfgNProgEnable = 1u << 28, kCfgUpperNMask = 0xFFu << 20, kCfgPixelClockMask = 0xFu << 16,
                            kCfgLowerNMask = 0xFFFu << 4;
  static constexpr uint32_t kMIndex = 1u << 21, kMProgEnable = 1u << 20, kMMask = 0xFFFFFu;
  static constexpr uint32_t kSdpSplit = 1u << 31, kDacbeDisableMinHblankFix = 1u << 18, kCodecWake = 1u << 15, kPinBufEnable = 1u << 31;
  static constexpr uint32_t kFreqGen12 = (2u << 14) | (1u << 4), kFreqTglBroken = (2u << 14) | (2u << 11) | (1u << 4);
  static constexpr uint32_t kGlkAudioCdclkFloorKhz = 192000;
  static constexpr uint64_t kCodecWakeUs = 1000;

  static constexpr uint32_t eld_valid(uint8_t t) { return 1u << (4u * t); }
  static constexpr uint32_t output_enable(uint8_t t) { return 1u << (4u * t + 2u); }
  // AUD_CONFIG_BE fields of transcoder t: early hblank enable (11: bit 20 - t; 12+: bit 24 + t), start count, samples per line.
  static constexpr uint32_t early_enable(uint8_t version, uint8_t t) { return version == 11 ? 1u << (20u - t) : 1u << (24u + t); }
  static constexpr uint32_t start_count_mask(uint8_t t) { return 7u << (3u + 6u * t); }
  static constexpr uint32_t samples_mask(uint8_t t) { return 3u << (6u * t); }

  IntelDisplaySklAudio(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IAudioVblankWait& vblank)
      : r_(registers), time_(time), info_(info), vblank_(vblank) {}

  // Start-up: the AUD_FREQ_CNTRL value the power request restores (version 9+).
  void init();
  uint32_t freq_value() const { return freq_; }
  // After the port runs.
  [[nodiscard]] AudioStatus enable(const AudioStream& stream);
  [[nodiscard]] AudioStatus disable(const AudioStream& stream);
  // The audio driver's power request: the first get rewrites AUD_FREQ_CNTRL (9+) and sets the pin buffer (10+).
  void get_power();
  void put_power();
  // The CD clock floor audio needs while powered (Gemini Lake: 2 x BCLK, 192 MHz); 0 otherwise.
  uint32_t min_cdclk_khz() const;
  // Version 9+: codec wake toggle.
  void codec_wake(bool enable);

 private:
  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IAudioVblankWait& vblank_;
  kernel::Mutex mutex_;
  uint32_t freq_ = 0;
  uint32_t power_refs_ = 0;   // under mutex_
};

}  // namespace hardware::intel_display_skl
