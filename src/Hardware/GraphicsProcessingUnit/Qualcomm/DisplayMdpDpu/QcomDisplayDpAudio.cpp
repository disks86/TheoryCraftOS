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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"

namespace hardware::qcom_display {
namespace {
namespace r = dp_reg::dp_controller;

constexpr uint32_t bit(uint32_t v, uint32_t i) { return (v >> i) & 1; }
// g0(c) = (c2, c1, c0 ^ c3, c3) and g1(c) = (c2 ^ c3, c1 ^ c2, c0 ^ c1 ^ c3, c0 ^ c3), bits listed from bit 3 to bit 0.
constexpr uint32_t g0(uint32_t c) { return bit(c, 2) << 3 | bit(c, 1) << 2 | (bit(c, 0) ^ bit(c, 3)) << 1 | bit(c, 3); }
constexpr uint32_t g1(uint32_t c) {
  return (bit(c, 2) ^ bit(c, 3)) << 3 | (bit(c, 1) ^ bit(c, 2)) << 2 | (bit(c, 0) ^ bit(c, 1) ^ bit(c, 3)) << 1 | (bit(c, 0) ^ bit(c, 3));
}
}  // namespace

uint8_t dp_sdp_header_parity(uint8_t byte) {
  uint32_t x0 = 0, x1 = 0;
  const uint32_t symbols[2] = {uint32_t{byte} & 0xfu, uint32_t{byte} >> 4u};
  for (uint32_t symbol : symbols) {
    const uint32_t c = symbol ^ x1;
    x1 = x0 ^ g1(c);
    x0 = g0(c);
  }
  return static_cast<uint8_t>(x1 | x0 << 4);
}

uint32_t dp_sdp_header_word(uint8_t b0, uint8_t b1) {
  return uint32_t{b0} | uint32_t{dp_sdp_header_parity(b0)} << 8 | uint32_t{b1} << 16 | uint32_t{dp_sdp_header_parity(b1)} << 24;
}

bool DpAudio::acr_select(uint32_t rate_khz, uint32_t* select) {
  switch (rate_khz) {
    case 162'000: *select = 0; return true;
    case 270'000: *select = 1; return true;
    case 540'000: *select = 2; return true;
    case 810'000: *select = 3; return true;
    default: return false;
  }
}

bool DpAudio::safe_to_exit_level(uint32_t lanes, uint32_t* level) {
  switch (lanes) {
    case 1: *level = 14; return true;
    case 2: *level = 8; return true;
    case 4: *level = 5; return true;
    default: return false;
  }
}

DpAudioError DpAudio::enable(uint32_t channels, uint32_t rate_khz, uint32_t lanes) {
  uint32_t select = 0, level = 0;
  if (channels == 0 || channels > 8 || !acr_select(rate_khz, &select) || !safe_to_exit_level(lanes, &level)) [[unlikely]] return DpAudioError::BadArgument;
  // Step 1.
  link_.write(r::kMmssDpSdpCfg, 4, static_cast<uint32_t>(link_.read(r::kMmssDpSdpCfg, 4)) | kSdpCfgBits);
  link_.write(r::kMmssDpSdpCfg2, 4, static_cast<uint32_t>(link_.read(r::kMmssDpSdpCfg2, 4)) & ~kSdpCfg2Clear);
  // Step 2: the headers.
  link_.write(r::kMmssDpAudioStream0, 4, dp_sdp_header_word(0x00, 0x02));
  link_.write(r::kMmssDpAudioStream1, 4, dp_sdp_header_word(0x00, static_cast<uint8_t>(channels - 1)));
  link_.write(r::kMmssDpAudioTimestamp0, 4, dp_sdp_header_word(0x00, 0x01));
  link_.write(r::kMmssDpAudioTimestamp1, 4, dp_sdp_header_word(0x17, 0x11 << 2));
  link_.write(r::kMmssDpAudioInfoframe0, 4, dp_sdp_header_word(0x00, 0x84));
  link_.write(r::kMmssDpAudioInfoframe1, 4, dp_sdp_header_word(0x1b, 0x11 << 2));
  link_.write(r::kMmssDpAudioCopymanagement0, 4, dp_sdp_header_word(0x00, 0x05));
  link_.write(r::kMmssDpAudioCopymanagement1, 4, dp_sdp_header_word(0x0f, 0x00));
  const uint8_t isrc_hb3 = static_cast<uint8_t>(link_.read(r::kMmssDpAudioIsrc1, 4) >> 16);
  link_.write(r::kMmssDpAudioIsrc0, 4, dp_sdp_header_word(0x00, 0x06));
  link_.write(r::kMmssDpAudioIsrc1, 4, dp_sdp_header_word(0x0f, isrc_hb3));
  // Steps 3 to 5.
  link_.write(r::kMmssDpAudioAcrCtrl, 4, select << 4 | 1u << 31 | 1u << 8 | 1u << 14);
  link_.write(r::kRegDpMainlinkLevels, 4, (static_cast<uint32_t>(link_.read(r::kRegDpMainlinkLevels, 4)) & kLevelsKeep) | level);
  link_.write(r::kMmssDpAudioCfg, 4, static_cast<uint32_t>(link_.read(r::kMmssDpAudioCfg, 4)) | 1u);
  enabled_ = true;
  return DpAudioError::None;
}

void DpAudio::disable() {
  link_.write(r::kMmssDpAudioCfg, 4, static_cast<uint32_t>(link_.read(r::kMmssDpAudioCfg, 4)) & ~1u);
  enabled_ = false;
}

}  // namespace hardware::qcom_display
