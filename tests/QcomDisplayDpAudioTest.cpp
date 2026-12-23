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

// DisplayPort audio (DisplayMdpDpu.md 12.7.8) against a plain register model of the link region: the SDP header parity (the document's
// DSC PPS header 0x007f1000 with its parity word 0x00a22300 of 12.7.7, an independent bit-serial evaluation over all 256 bytes, and a
// single-bit-flip check), the header words of the five packets, SDP_CFG / SDP_CFG2 read-modify-write, AUDIO_ACR_CTRL per rate,
// MAINLINK_LEVELS per lane count, AUDIO_CFG enable and disable, and the rejected arguments (nothing written).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;
namespace r = dp_reg::dp_controller;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// The nibble code as a linear map over GF(2): the parity is the XOR of the parities of the byte's set bits (the code is linear and
// starts from state 0). The single-bit parities are taken from the document's g0/g1 rules evaluated by hand for each bit position.
static uint8_t parity_by_bits(uint8_t byte) {
  uint8_t p = 0;
  for (uint32_t i = 0; i < 8; ++i)
    if (byte & (1u << i)) p ^= dp_sdp_header_parity(static_cast<uint8_t>(1u << i));
  return p;
}

static void test_parity() {
  // 12.7.7 step 3: header 0x00, 0x10, 0x7f, 0x00 has the parity bytes 0x00, 0x23, 0xa2, 0x00.
  CHECK(dp_sdp_header_parity(0x00) == 0x00 && dp_sdp_header_parity(0x10) == 0x23 && dp_sdp_header_parity(0x7f) == 0xa2);
  CHECK((dp_sdp_header_word(0x00, 0x10) & 0xff00ff00u) == 0x23000000u && (dp_sdp_header_word(0x7f, 0x00) & 0xff00ff00u) == 0x0000a200u);
  CHECK((dp_sdp_header_word(0x00, 0x10) & 0x00ff00ffu) == 0x00100000u);
  // Linearity over every byte, and every single-bit error changes the parity.
  uint32_t distinct = 0;
  bool seen[256] = {};
  for (uint32_t b = 0; b < 256; ++b) {
    const uint8_t p = dp_sdp_header_parity(static_cast<uint8_t>(b));
    CHECK(p == parity_by_bits(static_cast<uint8_t>(b)));
    if (!seen[p]) seen[p] = true, ++distinct;
    for (uint32_t i = 0; i < 8; ++i) CHECK(dp_sdp_header_parity(static_cast<uint8_t>(b ^ (1u << i))) != p);
  }
  CHECK(distinct == 256);   // the code is a bijection on bytes
}

static void test_enable() {
  RegisterModel link("link", 0x1000);
  link.poke(r::kMmssDpSdpCfg, 1u << 17);
  link.poke(r::kMmssDpSdpCfg2, 0xff);
  link.poke(r::kMmssDpAudioIsrc1, 0x00ab0000);
  link.poke(r::kRegDpMainlinkLevels, 0xffff);
  DpAudio audio(link);
  CHECK(audio.enable(2, 540'000, 4) == DpAudioError::None && audio.enabled());
  CHECK(link.peek(r::kMmssDpSdpCfg) == (1u << 17 | DpAudio::kSdpCfgBits));
  CHECK(link.peek(r::kMmssDpSdpCfg2) == 0xfc);
  CHECK(link.peek(r::kMmssDpAudioStream0) == dp_sdp_header_word(0x00, 0x02) && link.peek(r::kMmssDpAudioStream1) == dp_sdp_header_word(0x00, 0x01));
  CHECK(link.peek(r::kMmssDpAudioTimestamp0) == dp_sdp_header_word(0x00, 0x01) && link.peek(r::kMmssDpAudioTimestamp1) == dp_sdp_header_word(0x17, 0x44));
  CHECK(link.peek(r::kMmssDpAudioInfoframe0) == dp_sdp_header_word(0x00, 0x84) && link.peek(r::kMmssDpAudioInfoframe1) == dp_sdp_header_word(0x1b, 0x44));
  CHECK(link.peek(r::kMmssDpAudioCopymanagement0) == dp_sdp_header_word(0x00, 0x05) && link.peek(r::kMmssDpAudioCopymanagement1) == dp_sdp_header_word(0x0f, 0x00));
  CHECK(link.peek(r::kMmssDpAudioIsrc0) == dp_sdp_header_word(0x00, 0x06) && link.peek(r::kMmssDpAudioIsrc1) == dp_sdp_header_word(0x0f, 0xab));
  CHECK(link.peek(r::kMmssDpAudioAcrCtrl) == (2u << 4 | 1u << 31 | 1u << 8 | 1u << 14));
  CHECK(link.peek(r::kRegDpMainlinkLevels) == (0xfe0u | 5));
  CHECK((link.peek(r::kMmssDpAudioCfg) & 1) == 1);
  audio.disable();
  CHECK((link.peek(r::kMmssDpAudioCfg) & 1) == 0 && !audio.enabled());
  // Per rate and lane count.
  uint32_t v = 0;
  CHECK(DpAudio::acr_select(162'000, &v) && v == 0 && DpAudio::acr_select(270'000, &v) && v == 1 && DpAudio::acr_select(810'000, &v) && v == 3);
  CHECK(DpAudio::safe_to_exit_level(1, &v) && v == 14 && DpAudio::safe_to_exit_level(2, &v) && v == 8);
  CHECK(audio.enable(8, 162'000, 1) == DpAudioError::None && link.peek(r::kRegDpMainlinkLevels) == (0xfe0u | 14) &&
        link.peek(r::kMmssDpAudioStream1) == dp_sdp_header_word(0x00, 0x07) && (link.peek(r::kMmssDpAudioAcrCtrl) >> 4 & 3) == 0);
  // Rejected arguments write nothing.
  RegisterModel quiet("quiet", 0x1000);
  DpAudio q(quiet);
  CHECK(q.enable(0, 270'000, 2) == DpAudioError::BadArgument && q.enable(9, 270'000, 2) == DpAudioError::BadArgument);
  CHECK(q.enable(2, 216'000, 2) == DpAudioError::BadArgument && q.enable(2, 270'000, 3) == DpAudioError::BadArgument);
  CHECK(quiet.writes().empty() && !q.enabled());
}

int main() {
  test_parity();
  test_enable();
  if (g_failed) { printf("QcomDisplayDpAudioTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayDpAudioTest: all passed\n");
  return 0;
}
