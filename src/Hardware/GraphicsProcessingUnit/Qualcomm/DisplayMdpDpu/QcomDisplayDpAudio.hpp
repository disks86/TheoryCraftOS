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

// DisplayPort audio of the Qualcomm DP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.8): the SDP configuration, the five SDP
// headers (audio stream, timestamp, infoframe, copy management, ISRC) with the DP SDP header parity after each byte, AUDIO_ACR_CTRL for
// the link rate, the MAINLINK_LEVELS safe-to-exit level for the lane count, and the audio engine enable in AUDIO_CFG. All registers are
// in the `link` region (stream 0). The display path owns the object (with DpLink) and serializes its calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::qcom_display {

// The SDP header parity of one header byte (12.7.8 step 2): two 4-bit symbols, low nibble first, through the nibble code; the result
// is x1 | x0 << 4. The DSC PPS header of 12.7.7 uses the same function.
uint8_t dp_sdp_header_parity(uint8_t byte);
// Two header bytes and their parities as one register word: b0 [7:0], parity [15:8], b1 [23:16], parity [31:24].
uint32_t dp_sdp_header_word(uint8_t b0, uint8_t b1);

enum class DpAudioError : uint8_t { None, BadArgument };

class DpAudio {
 public:
  static constexpr uint32_t kSdpCfgBits = (1u << 1) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 20);
  static constexpr uint32_t kSdpCfg2Clear = (1u << 0) | (1u << 1);
  static constexpr uint32_t kLevelsKeep = 0xfe0;   // MAINLINK_LEVELS [11:5]

  explicit DpAudio(driver::IRegisterSpace& link) : link_(link) {}

  // Steps 1 to 5: `channels` 1..8, `rate_khz` the link rate (162000, 270000, 540000, 810000), `lanes` 1, 2 or 4.
  [[nodiscard]] DpAudioError enable(uint32_t channels, uint32_t rate_khz, uint32_t lanes);
  // AUDIO_CFG bit 0 cleared (the engine stops; the SDP setup stays for the next enable).
  void disable();
  bool enabled() const { return enabled_; }

  [[nodiscard]] static bool acr_select(uint32_t rate_khz, uint32_t* select);
  [[nodiscard]] static bool safe_to_exit_level(uint32_t lanes, uint32_t* level);

 private:
  driver::IRegisterSpace& link_;
  bool enabled_ = false;
};

}  // namespace hardware::qcom_display
