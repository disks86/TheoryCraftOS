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

// HDMI and DisplayPort audio of docs/Hardware/AMD/EvergreenNorthernIslands.md 12.6 against the register model. The expected register
// values below are worked out by hand from the document (offsets as the document and its Registers companion give them), not taken from
// the unit's constants: the exact HDMI mode-set sequence with audio, deep colour, the calculated N/CTS of a clock outside the table and
// its out-of-range count, HDMI without audio, DisplayPort on DCE4 and DCE5 and with the DCE4.1 DENTIST divider, the enables, the pin
// shared by the encoders (also from several threads), every refusal (bad encoder, CRTC, infoframe: truncation, type, length, every
// single bit flip), the descriptor, lip-sync and quantization rules, and Aruba handed to RadeonKmsCore's DCE6 set.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenAudio.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeIndexPair;
using drivertest::RegisterModel;
using hardware::EdidAudio;
using hardware::amd_radeon::AudioStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kBarts = 0x6738, kSumo = 0x9640, kAruba = 0x9900;
constexpr uint32_t kBlock[6] = {0x0000, 0x0C00, 0x9800, 0xA400, 0xB000, 0xBC00};

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// A packed AVI infoframe with a valid checksum: PB1 0x10, PB2 0x28, PB3 `pb3`, PB4 16 (VIC), PB5 .. PB13 1 .. 9.
struct Avi {
  uint8_t bytes[17];
};
Avi make_avi(uint8_t pb3 = 0, uint8_t version = 2) {
  Avi avi = {{0x82, version, 13, 0, 0x10, 0x28, pb3, 16, 1, 2, 3, 4, 5, 6, 7, 8, 9}};
  uint32_t sum = 0;
  for (uint8_t b : avi.bytes) sum += b;
  avi.bytes[3] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  return avi;
}
uint32_t sum_mod_256(const uint8_t* bytes, uint32_t n) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < n; ++i) sum += bytes[i];
  return sum & 0xFF;
}

hardware::Sad sad(uint8_t format, uint8_t channels, uint8_t freq, uint8_t byte2) {
  hardware::Sad s;
  s.format = format;
  s.channels = channels;
  s.freq = freq;
  s.byte2 = byte2;
  return s;
}

// A sink: PCM 2 ch, PCM 8 ch, AC-3 2 ch then AC-3 6 ch, DTS 6 ch; speakers 0x4F; latencies 20/30 progressive, 40/50 interlaced.
EdidAudio::Info sink() {
  EdidAudio::Info info;
  info.sads[0] = sad(1, 1, 0x07, 0x07);
  info.sads[1] = sad(1, 7, 0x7F, 0x07);
  info.sads[2] = sad(2, 1, 0x07, 0x28);
  info.sads[3] = sad(2, 5, 0x07, 0x50);
  info.sads[4] = sad(7, 5, 0x06, 0xC0);
  info.sad_count = 5;
  info.speaker_count = 3;
  info.speaker_allocation = 0x4F;
  info.latency_present[0] = info.latency_present[1] = true;
  info.video_latency[0] = 20, info.audio_latency[0] = 30;
  info.video_latency[1] = 40, info.audio_latency[1] = 50;
  return info;
}

// The descriptor writes of sink(): 0 PCM, 1 AC-3, 6 DTS; the rest 0; 8 and 12 not written.
void expect_descriptors(std::vector<RegisterModel::Write>& out) {
  for (uint32_t i = 0; i < 14; ++i) {
    if (i == 8 || i == 12) continue;
    uint32_t value = 0;
    if (i == 0) value = 7 | 0x7Fu << 8 | 0x07u << 16 | 0x7Fu << 24;
    if (i == 1) value = 5 | 0x07u << 8 | 0x50u << 16;
    if (i == 6) value = 5 | 0x06u << 8 | 0xC0u << 16;
    out.push_back({0x5F84 + 4 * i, value});
  }
}

void helpers() {
  const EdidAudio::Info info = sink();
  // The coding type of each descriptor register.
  const uint8_t types[14] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 10, 11, 12, 0, 14};
  for (uint32_t i = 0; i < 14; ++i) CHECK(dce4_audio_descriptor_coding_type(i) == types[i]);
  CHECK(dce4_audio_descriptor_coding_type(14) == 0 && dce4_audio_descriptor_coding_type(0xFFFFFFFFu) == 0);
  // PCM: the 8-channel descriptor, both frequency masks ORed into the stereo field.
  CHECK(dce4_audio_descriptor_word(info, 1) == (7u | 0x7Fu << 8 | 0x07u << 16 | 0x7Fu << 24));
  // AC-3: the 6-channel descriptor although the 2-channel one comes first; no stereo field.
  CHECK(dce4_audio_descriptor_word(info, 2) == (5u | 0x07u << 8 | 0x50u << 16));
  // A type the sink lacks, and type 0.
  CHECK(dce4_audio_descriptor_word(info, 10) == 0 && dce4_audio_descriptor_word(info, 0) == 0);
  // Equal channel counts: the first wins.
  EdidAudio::Info ties;
  ties.sads[0] = sad(6, 3, 0x01, 0x11);
  ties.sads[1] = sad(6, 3, 0x02, 0x22);
  ties.sad_count = 2;
  CHECK(dce4_audio_descriptor_word(ties, 6) == (3u | 0x01u << 8 | 0x11u << 16));
  // A count above the array is clamped (no read past it).
  ties.sad_count = 1000;
  CHECK(dce4_audio_descriptor_word(ties, 6) == (3u | 0x01u << 8 | 0x11u << 16));
  // No descriptors at all.
  const EdidAudio::Info none;
  for (uint8_t t = 0; t < 16; ++t) CHECK(dce4_audio_descriptor_word(none, t) == 0);

  // Lip sync: the progressive or the interlaced pair, 255/255 when absent.
  CHECK(dce4_audio_lipsync_word(info, false) == (20u | 30u << 8));
  CHECK(dce4_audio_lipsync_word(info, true) == (40u | 50u << 8));
  EdidAudio::Info progressive_only = info;
  progressive_only.latency_present[1] = false;
  CHECK(dce4_audio_lipsync_word(progressive_only, true) == 0xFFFFu && dce4_audio_lipsync_word(progressive_only, false) == (20u | 30u << 8));
  CHECK(dce4_audio_lipsync_word(none, false) == 0xFFFFu);

  // Quantization: PB3 bits 3:2, the checksum kept valid.
  for (uint8_t pb3 : {uint8_t{0x00}, uint8_t{0xFF}, uint8_t{0x4C}, uint8_t{0x81}}) {
    Avi avi = make_avi(pb3);
    CHECK(avi_valid(ConstByteView(avi.bytes, 17)));
    CHECK(avi_set_quantization(ByteView(avi.bytes, 17), AudioOutputCsc::TvRgb));
    CHECK(avi.bytes[6] == ((pb3 & ~0x0C) | 0x04) && sum_mod_256(avi.bytes, 17) == 0);
    CHECK(avi_set_quantization(ByteView(avi.bytes, 17), AudioOutputCsc::PcRgb));
    CHECK(avi.bytes[6] == ((pb3 & ~0x0C) | 0x08) && sum_mod_256(avi.bytes, 17) == 0);
    const Avi before = avi;
    CHECK(avi_set_quantization(ByteView(avi.bytes, 17), AudioOutputCsc::Bypass));
    bool same = true;
    for (uint32_t i = 0; i < 17; ++i) same &= avi.bytes[i] == before.bytes[i];
    CHECK(same);
  }
  // Refusals: wrong size, type, length, checksum; nothing is changed.
  Avi avi = make_avi();
  CHECK(!avi_valid(ConstByteView(avi.bytes, 16)) && !avi_set_quantization(ByteView(avi.bytes, 16), AudioOutputCsc::PcRgb));
  CHECK(avi.bytes[6] == 0);
  Avi wrong_type = make_avi();
  wrong_type.bytes[0] = 0x84;
  wrong_type.bytes[3] = static_cast<uint8_t>(wrong_type.bytes[3] - 2);   // checksum still right
  CHECK(sum_mod_256(wrong_type.bytes, 17) == 0 && !avi_valid(ConstByteView(wrong_type.bytes, 17)));
  Avi wrong_length = make_avi();
  wrong_length.bytes[2] = 10;
  wrong_length.bytes[3] = static_cast<uint8_t>(wrong_length.bytes[3] + 3);
  CHECK(sum_mod_256(wrong_length.bytes, 17) == 0 && !avi_valid(ConstByteView(wrong_length.bytes, 17)));
  // Every single bit flip of a valid frame is refused (it moves the sum by a power of two below 256).
  uint32_t refused = 0;
  for (uint32_t bit = 0; bit < 17 * 8; ++bit) {
    Avi flipped = make_avi(0x30);
    flipped.bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    refused += !avi_set_quantization(ByteView(flipped.bytes, 17), AudioOutputCsc::TvRgb);
  }
  CHECK(refused == 17 * 8);
}

AmdEvergreenAudioMode hdmi_mode(const Avi& avi, uint32_t encoder, uint32_t crtc, uint32_t clock, uint32_t bpc) {
  AmdEvergreenAudioMode mode;
  mode.encoder = encoder;
  mode.crtc = crtc;
  mode.dp = false;
  mode.sink_audio = true;
  mode.clock_khz = clock;
  mode.bpc = bpc;
  mode.csc = AudioOutputCsc::PcRgb;
  mode.avi = ConstByteView(avi.bytes, 17);
  return mode;
}

// The AVI register words of a frame whose PB3 is `pb3` after the quantization (the checksum follows PB3).
void expect_avi(std::vector<RegisterModel::Write>& out, uint32_t b, uint8_t pb3, uint32_t infoframe_control1_after) {
  Avi avi = make_avi(pb3);
  const uint32_t q = pb3;
  CHECK(sum_mod_256(avi.bytes, 17) == 0);
  out.push_back({0x7084 + b, uint32_t{avi.bytes[3]} | 0x10u << 8 | 0x28u << 16 | q << 24});
  out.push_back({0x7088 + b, 16u | 1u << 8 | 2u << 16 | 3u << 24});
  out.push_back({0x708C + b, 4u | 5u << 8 | 6u << 16 | 7u << 24});
  out.push_back({0x7090 + b, 8u | 9u << 8 | 2u << 24});
  out.push_back({0x7048 + b, infoframe_control1_after});
}

void hdmi_with_audio() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenAudio audio(gpu.hw);
  CHECK(!audio.dce6_set() && audio.encoder_count() == 6);
  const uint32_t b = kBlock[2];
  gpu.mmio.poke(0x7058 + b, 0x4);                            // HDMI_GC: AVMUTE_CONT kept
  gpu.mmio.poke(0x5F78, (1u << 17) | 0x7F | (1u << 20));     // DP connection, other speakers, an unrelated bit
  gpu.mmio.poke(0x5BC, 0xF0 | 0x8 | 0x5);                    // DTO0: other bits, USE_512FBR_DTO, ratio 5
  gpu.mmio.poke(0x7030 + b, (1u << 24) | (1u << 28) | 1);    // deep colour on (30-bit), keep-out mode
  gpu.mmio.poke(0x712C + b, 0x1);                            // sample send
  gpu.mmio.poke(0x7048 + b, 0x0300);                         // audio info line 3
  gpu.mmio.clear_log();
  const Avi avi = make_avi(0x00);
  CHECK(audio.mode_set(hdmi_mode(avi, 2, 1, 148500, 8), sink()) == AudioStatus::Ok);

  std::vector<RegisterModel::Write> want;
  want.push_back({0x7058 + b, 0x5});                                     // mute
  want.push_back({0x5F78, (1u << 20) | (1u << 16) | 0x4F});              // HDMI connection, speakers 0x4F
  want.push_back({0x5FE8, 20u | 30u << 8});
  expect_descriptors(want);
  want.push_back({0x5BC, 0xF0 | 2});                                     // 148500 / 24000 = 6: wall clock 2, 512FBR cleared
  want.push_back({0x5AC, 1});                                            // CRTC 1
  want.push_back({0x5B0, 96000});
  want.push_back({0x5B4, 148500});
  want.push_back({0x7040 + b, 0x31});                                    // NULL_SEND | GC_SEND | GC_CONT
  want.push_back({0x7030 + b, 1});                                       // 24-bit
  want.push_back({0x703C + b, 0x1100});                                  // ACR source | auto send
  want.push_back({0x70DC + b, 148500u << 12});
  want.push_back({0x70E0 + b, 4096});
  want.push_back({0x70E4 + b, 165000u << 12});
  want.push_back({0x70E8 + b, 6272});
  want.push_back({0x70EC + b, 148500u << 12});
  want.push_back({0x70F0 + b, 6144});
  want.push_back({0x7134 + b, 0x80});                                    // AFMT_AUDIO_INFO_UPDATE
  want.push_back({0x7104 + b, 1u << 20});
  want.push_back({0x7108 + b, 2u << 20});
  want.push_back({0x7120 + b, 0x876543});
  want.push_back({0x705C + b, 0xFF00});
  want.push_back({0x7038 + b, (1u << 4) | (3u << 16)});
  want.push_back({0x712C + b, 0x1 | (1u << 11) | (1u << 26)});
  expect_avi(want, b, 0x08, 0x0302);                                     // PC RGB: full range
  want.push_back({0x7058 + b, 0x4});                                     // unmute
  CHECK(gpu.mmio.wrote_exactly(want));
  CHECK(audio.acr_out_of_range() == 0);

  // Interlaced: the interlaced lip-sync pair; TV RGB: limited range.
  gpu.mmio.clear_log();
  AmdEvergreenAudioMode interlaced = hdmi_mode(avi, 2, 1, 148500, 8);
  interlaced.interlaced = true;
  interlaced.csc = AudioOutputCsc::TvRgb;
  CHECK(audio.mode_set(interlaced, sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.writes_to(0x5FE8) == std::vector<uint64_t>{40u | 50u << 8});
  CHECK((gpu.mmio.peek(0x7084 + b) >> 24) == 0x04);
  // Bypass leaves the frame's range as packed.
  gpu.mmio.clear_log();
  const Avi ranged = make_avi(0x0C);
  AmdEvergreenAudioMode bypass = hdmi_mode(ranged, 2, 1, 148500, 8);
  bypass.csc = AudioOutputCsc::Bypass;
  CHECK(audio.mode_set(bypass, sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.peek(0x7084 + b) == (uint32_t{ranged.bytes[3]} | 0x10u << 8 | 0x28u << 16 | 0x0Cu << 24));
  // A longer buffer is accepted: its first 17 bytes are the frame.
  uint8_t longer[24] = {};
  for (uint32_t i = 0; i < 17; ++i) longer[i] = avi.bytes[i];
  AmdEvergreenAudioMode long_mode = hdmi_mode(avi, 2, 1, 148500, 8);
  long_mode.avi = ConstByteView(longer, sizeof(longer));
  CHECK(audio.mode_set(long_mode, sink()) == AudioStatus::Ok);
}

void dto_and_deep_colour() {
  FakeAmdEvergreenGpu gpu(chip(kBarts));
  AmdEvergreenAudio audio(gpu.hw);
  const Avi avi = make_avi();
  struct Row { uint32_t clock, phase, ratio; };
  const Row rows[] = {{25175, 24000, 0}, {47999, 24000, 0}, {48000, 48000, 1}, {95999, 48000, 1}, {96000, 96000, 2},
                      {191999, 96000, 2}, {192000, 192000, 3}, {297000, 192000, 3}};
  for (const Row& r : rows) {
    gpu.mmio.poke(0x5BC, 0);
    CHECK(audio.mode_set(hdmi_mode(avi, 0, 3, r.clock, 8), sink()) == AudioStatus::Ok);
    CHECK(gpu.mmio.peek(0x5B0) == r.phase && gpu.mmio.peek(0x5BC) == r.ratio && gpu.mmio.peek(0x5B4) == r.clock && gpu.mmio.peek(0x5AC) == 3);
  }
  // 10 and 12 bpc: deep colour 30/36-bit, the hardware measures CTS; back to 8 bpc clears both fields.
  const uint32_t b = kBlock[5];
  gpu.mmio.poke(0x7030 + b, 1u << 4);   // packet generator version, kept
  CHECK(audio.mode_set(hdmi_mode(avi, 5, 0, 148500, 10), sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.peek(0x7030 + b) == ((1u << 4) | (1u << 24) | (1u << 28)) && gpu.mmio.peek(0x703C + b) == 0x1000);
  CHECK(audio.mode_set(hdmi_mode(avi, 5, 0, 148500, 12), sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.peek(0x7030 + b) == ((1u << 4) | (1u << 24) | (2u << 28)) && gpu.mmio.peek(0x703C + b) == 0x1000);
  CHECK(audio.mode_set(hdmi_mode(avi, 5, 0, 148500, 6), sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.peek(0x7030 + b) == (1u << 4) && gpu.mmio.peek(0x703C + b) == 0x1100);
}

uint64_t gcd(uint64_t a, uint64_t b) { return b == 0 ? a : gcd(b, a % b); }

void calculated_acr() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenAudio audio(gpu.hw);
  const Avi avi = make_avi();
  const uint32_t rates[3] = {32000, 44100, 48000};
  const uint32_t cts_regs[3] = {0x70DC, 0x70E4, 0x70EC};
  for (uint32_t clock : {108000u, 65000u, 162000u, 100003u, 27001u}) {
    CHECK(audio.mode_set(hdmi_mode(avi, 0, 0, clock, 8), sink()) == AudioStatus::Ok);
    for (uint32_t i = 0; i < 3; ++i) {
      uint64_t n = 128ull * rates[i], cts = uint64_t{clock} * 1000;
      const uint64_t g = gcd(n, cts);
      n /= g, cts /= g;
      const uint64_t target = 128ull * rates[i] / 1000;
      uint64_t mul = 1;
      while (n * mul < target) ++mul;   // the smallest multiple at or above 128 * fs / 1000
      n *= mul, cts *= mul;
      CHECK(gpu.mmio.peek(cts_regs[i]) == ((cts << 12) & 0xFFFFFFFFu) && gpu.mmio.peek(cts_regs[i] + 4) == (n & 0xFFFFF));
    }
  }
  // 100003 kHz: N for 44.1 kHz reduces to 28224, above 128 * 44100 / 300 = 18816: counted, still written. 27001 kHz likewise.
  CHECK(audio.acr_out_of_range() == 2);
  // The table clocks: 74176 kHz takes the table's 5733 / 75335 for 44.1 kHz.
  CHECK(audio.mode_set(hdmi_mode(avi, 0, 0, 74176, 8), sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.peek(0x70E4) == (75335u << 12) && gpu.mmio.peek(0x70E8) == 5733 && gpu.mmio.peek(0x70E0) == 4096 &&
        gpu.mmio.peek(0x70DC) == (74176u << 12));
  CHECK(audio.mode_set(hdmi_mode(avi, 0, 0, 25175, 8), sink()) == AudioStatus::Ok);
  CHECK(gpu.mmio.peek(0x70E4) == (125875u << 12) && gpu.mmio.peek(0x70E8) == 28224);
  CHECK(audio.acr_out_of_range() == 2);
}

void hdmi_without_audio() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenAudio audio(gpu.hw);
  const Avi avi = make_avi();
  const uint32_t b = kBlock[1];
  gpu.mmio.poke(0x7030 + b, 1u << 24);
  gpu.mmio.clear_log();
  AmdEvergreenAudioMode mode = hdmi_mode(avi, 1, 0, 148500, 8);
  mode.sink_audio = false;
  CHECK(audio.mode_set(mode, sink()) == AudioStatus::Ok);
  std::vector<RegisterModel::Write> want;
  want.push_back({0x7030 + b, 0});
  expect_avi(want, b, 0x08, 0x2);
  CHECK(gpu.mmio.wrote_exactly(want));
}

AmdEvergreenAudioMode dp_mode(const Avi& avi, uint32_t encoder, uint32_t dp_clock) {
  AmdEvergreenAudioMode mode;
  mode.encoder = encoder;
  mode.crtc = 0;
  mode.dp = true;
  mode.sink_audio = true;
  mode.clock_khz = 148500;
  mode.dp_clock_khz = dp_clock;
  mode.avi = ConstByteView(avi.bytes, 17);
  return mode;
}

void displayport() {
  const Avi avi = make_avi();
  {
    FakeAmdEvergreenGpu gpu(chip(kBarts));
    AmdEvergreenAudio audio(gpu.hw);
    const uint32_t b = kBlock[3];
    gpu.mmio.poke(0x5CC, 0x2);              // DTO1 control: other bits kept
    gpu.mmio.poke(0x5F78, (1u << 16) | 3);  // HDMI connection before
    gpu.mmio.poke(0x49C, 0x20u << 24);      // a DENTIST divider: not used on DCE5
    gpu.mmio.clear_log();
    CHECK(audio.mode_set(dp_mode(avi, 3, 270000), sink()) == AudioStatus::Ok);
    std::vector<RegisterModel::Write> want;
    want.push_back({0x5F78, (1u << 17) | 0x4F});
    want.push_back({0x5FE8, 20u | 30u << 8});
    expect_descriptors(want);
    want.push_back({0x5CC, 0x2 | 0x8});      // USE_512FBR_DTO
    want.push_back({0x5AC, 0x10});           // DCCG_AUDIO_DTO_SEL
    want.push_back({0x5C0, 24000});
    want.push_back({0x5C4, 270000});
    want.push_back({0x7134 + b, 0x80});
    want.push_back({0x7104 + b, 1u << 20});
    want.push_back({0x7108 + b, 2u << 20});
    want.push_back({0x7120 + b, 0x876543});
    want.push_back({0x705C + b, 0xFF00});
    want.push_back({0x7038 + b, (1u << 4) | (3u << 16)});
    want.push_back({0x712C + b, (1u << 11) | (1u << 26)});
    expect_avi(want, b, 0x00, 0x2);          // Bypass (dp_mode's default)
    CHECK(gpu.mmio.wrote_exactly(want));
    // No HDMI packets, mute or ACR on DisplayPort.
    CHECK(gpu.mmio.writes_to(0x7058 + b).empty() && gpu.mmio.writes_to(0x703C + b).empty() && gpu.mmio.writes_to(0x7040 + b).empty());
    // DisplayPort without audio: nothing.
    gpu.mmio.clear_log();
    AmdEvergreenAudioMode silent = dp_mode(avi, 3, 270000);
    silent.sink_audio = false;
    CHECK(audio.mode_set(silent, sink()) == AudioStatus::Ok && gpu.mmio.write_count() == 0);
  }
  {
    // DCE4.1: the module scaled by 100 / the DENTIST divider: code 0x20 -> (32 - 8) * 25 + 200 = 800; 0x45 -> 50 * 5 + 1600 = 1850;
    // 0x61 -> 100 + 3200 = 3300; a code below 8 decodes to 0 and leaves the clock alone.
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    AmdEvergreenAudio audio(gpu.hw);
    CHECK(audio.encoder_count() == 2);
    struct Row { uint32_t code, module; };
    const Row rows[] = {{0x20, 270000u * 100 / 800}, {0x45, 270000u * 100 / 1850}, {0x61, 270000u * 100 / 3300}, {0x03, 270000}, {0, 270000}};
    for (const Row& r : rows) {
      gpu.mmio.poke(0x49C, (r.code << 24) | 0xFFFF);
      CHECK(audio.mode_set(dp_mode(avi, 1, 270000), sink()) == AudioStatus::Ok);
      CHECK(gpu.mmio.peek(0x5C4) == r.module && gpu.mmio.peek(0x5C0) == 24000);
    }
  }
}

void enables() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenAudio audio(gpu.hw);
  const uint32_t b = kBlock[4];
  // HDMI with audio, without audio, off.
  gpu.mmio.poke(0x712C + b, 1u << 11);
  gpu.mmio.clear_log();
  CHECK(audio.hdmi_enable(4, true, true) == AudioStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{0x7044 + b, 0x33}, {0x712C + b, (1u << 11) | 1}}));
  gpu.mmio.clear_log();
  CHECK(audio.hdmi_enable(4, true, false) == AudioStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{0x7044 + b, 0x03}, {0x712C + b, 1u << 11}}));
  gpu.mmio.poke(0x712C + b, (1u << 11) | 1);
  gpu.mmio.clear_log();
  CHECK(audio.hdmi_enable(4, false, true) == AudioStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{0x712C + b, 1u << 11}, {0x7044 + b, 0}}));

  // DisplayPort: 1.62 Gbit/s -> base multiple 3, else 5 (DP_SEC_SS_EN kept); off.
  gpu.mmio.poke(0x7294 + b, (1u << 28) | (0xFu << 24) | 0x1234);
  gpu.mmio.clear_log();
  CHECK(audio.dp_enable(4, true, true, 162000) == AudioStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{0x712C + b, (1u << 11) | 1}, {0x72A4 + b, 1}, {0x7294 + b, (1u << 28) | (3u << 24) | 0x1234},
                                {0x7280 + b, (1u << 4) | (1u << 8) | (1u << 12) | 1}}));
  for (uint32_t clock : {270000u, 540000u}) {
    CHECK(audio.dp_enable(4, true, true, clock) == AudioStatus::Ok);
    CHECK(gpu.mmio.peek(0x7294 + b) == ((1u << 28) | (5u << 24) | 0x1234));
  }
  gpu.mmio.clear_log();
  CHECK(audio.dp_enable(4, false, true, 270000) == AudioStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{0x7280 + b, 0}, {0x712C + b, 1u << 11}}));
  gpu.mmio.poke(0x712C + b, (1u << 11) | 1);
  gpu.mmio.clear_log();
  CHECK(audio.dp_enable(4, true, false, 270000) == AudioStatus::Ok);   // a DP sink without audio
  CHECK(gpu.mmio.wrote_exactly({{0x7280 + b, 0}, {0x712C + b, 1u << 11}}));

  // Mute.
  gpu.mmio.poke(0x7058 + b, 0x4);
  CHECK(audio.set_mute(4, true) == AudioStatus::Ok && gpu.mmio.peek(0x7058 + b) == 0x5);
  CHECK(audio.set_mute(4, false) == AudioStatus::Ok && gpu.mmio.peek(0x7058 + b) == 0x4);
}

void pin() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenAudio audio(gpu.hw);
  const uint32_t bits = (1u << 31) | (0xFu << 24);
  gpu.mmio.poke(0x5E78, bits | 0x1010);   // enabled by the firmware; jack detection bits kept
  CHECK(audio.init() == AudioStatus::Ok && gpu.mmio.peek(0x5E78) == 0x1010);
  gpu.mmio.clear_log();
  CHECK(audio.detect(1, true) == AudioStatus::Ok && gpu.mmio.peek(0x5E78) == (bits | 0x1010) && audio.pin_enabled_for(1));
  CHECK(audio.detect(3, true) == AudioStatus::Ok && audio.pin_enabled_for(3) && !audio.pin_enabled_for(0));
  CHECK(gpu.mmio.writes_to(0x5E78).size() == 1);           // the second sink shares the enabled pin
  CHECK(audio.detect(1, false) == AudioStatus::Ok && gpu.mmio.peek(0x5E78) == (bits | 0x1010));   // still used by encoder 3
  CHECK(audio.detect(0, false) == AudioStatus::Ok && gpu.mmio.writes_to(0x5E78).size() == 1);
  CHECK(audio.detect(3, false) == AudioStatus::Ok && gpu.mmio.peek(0x5E78) == 0x1010 && !audio.pin_enabled_for(3));
  // Bad encoders: 6 on Cypress, 2 on Sumo (two blocks).
  gpu.mmio.clear_log();
  CHECK(audio.detect(6, true) == AudioStatus::BadEncoder && !audio.pin_enabled_for(6) && gpu.mmio.write_count() == 0);
  FakeAmdEvergreenGpu sumo(chip(kSumo));
  AmdEvergreenAudio sumo_audio(sumo.hw);
  CHECK(sumo_audio.detect(2, true) == AudioStatus::BadEncoder && sumo_audio.detect(1, true) == AudioStatus::Ok);
}

void refusals() {
  const Avi avi = make_avi();
  for (uint16_t device : {kCypress, kSumo, kAruba}) {
    FakeAmdEvergreenGpu gpu(chip(device));
    FakeIndexPair endpoint(gpu.mmio, 0x5E00, 0x5E04);
    AmdEvergreenAudio audio(gpu.hw);
    const uint32_t blocks = device == kSumo ? 2 : 6;
    const uint32_t crtcs = gpu.chip.crtc_count();
    gpu.mmio.clear_log();
    CHECK(audio.mode_set(hdmi_mode(avi, blocks, 0, 148500, 8), sink()) == AudioStatus::BadEncoder);
    CHECK(audio.mode_set(hdmi_mode(avi, 0, crtcs, 148500, 8), sink()) == AudioStatus::BadCrtc);
    AmdEvergreenAudioMode shorter = hdmi_mode(avi, 0, 0, 148500, 8);
    for (uint32_t n = 0; n < 17; ++n) {
      shorter.avi = ConstByteView(avi.bytes, n);
      CHECK(audio.mode_set(shorter, sink()) == AudioStatus::BadInfoframe);
    }
    for (uint32_t bit = 0; bit < 17 * 8; bit += 5) {
      Avi flipped = avi;
      flipped.bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(audio.mode_set(hdmi_mode(flipped, 0, 0, 148500, 8), sink()) == AudioStatus::BadInfoframe);
    }
    CHECK(audio.hdmi_enable(blocks, true, true) == AudioStatus::BadEncoder);
    CHECK(audio.dp_enable(blocks, true, true, 270000) == AudioStatus::BadEncoder);
    CHECK(audio.set_mute(blocks, true) == AudioStatus::BadEncoder);
    CHECK(gpu.mmio.write_count() == 0);
  }
}

void aruba() {
  FakeAmdEvergreenGpu gpu(chip(kAruba));
  FakeIndexPair endpoint(gpu.mmio, 0x5E00, 0x5E04);
  AmdEvergreenAudio audio(gpu.hw);
  CHECK(audio.dce6_set() && audio.encoder_count() == 6);
  CHECK(audio.init() == AudioStatus::Ok);
  CHECK(audio.detect(2, true) == AudioStatus::Ok && audio.pin_enabled_for(2));
  CHECK(endpoint.get(0x154) == (1u << 31));      // pin 0 HOT_PLUG_CONTROL (index 0x54, WRITE_EN) enabled
  gpu.mmio.clear_log();
  const Avi avi = make_avi();
  CHECK(audio.mode_set(hdmi_mode(avi, 2, 1, 148500, 8), sink()) == AudioStatus::Ok);
  // The DCE6 set: the ELD through the endpoint pair (not the DCE4 MMIO pin), the pin select register, the quantization applied first.
  CHECK(gpu.mmio.writes_to(0x5F78).empty() && gpu.mmio.writes_to(0x5FE8).empty());
  CHECK(endpoint.get(0x125) == ((1u << 16) | 0x4F) && endpoint.writes(0x137) == 1);
  CHECK(gpu.mmio.writes_to(0x713C + kBlock[2]) == std::vector<uint64_t>{0});
  CHECK((gpu.mmio.peek(0x7084 + kBlock[2]) >> 24) == 0x08);
  // Its HDMI and DP enables (no DP_SEC_AUD_N on DCE6).
  gpu.mmio.clear_log();
  CHECK(audio.hdmi_enable(2, true, true) == AudioStatus::Ok && gpu.mmio.peek(0x7044 + kBlock[2]) == 0x33);
  CHECK(audio.dp_enable(2, true, true, 162000) == AudioStatus::Ok && gpu.mmio.writes_to(0x7294 + kBlock[2]).empty());
  CHECK(audio.set_mute(2, true) == AudioStatus::Ok && (gpu.mmio.peek(0x7058 + kBlock[2]) & 1) == 1);
  CHECK(audio.detect(2, false) == AudioStatus::Ok && !audio.pin_enabled_for(2) && endpoint.get(0x154) == 0);
}

void threads() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  AmdEvergreenAudio audio(gpu.hw);
  CHECK(audio.init() == AudioStatus::Ok);
  std::vector<std::thread> workers;
  for (uint32_t e = 0; e < 6; ++e) {
    workers.emplace_back([&audio, e] {
      for (uint32_t i = 0; i < 2000; ++i) (void)audio.detect(e, (i & 1) == 0);
      (void)audio.detect(e, e < 2);   // encoders 0 and 1 end with an audio sink
    });
  }
  for (std::thread& t : workers) t.join();
  const uint32_t bits = (1u << 31) | (0xFu << 24);
  CHECK(gpu.mmio.peek(0x5E78) == bits);
  for (uint32_t e = 0; e < 6; ++e) CHECK(audio.pin_enabled_for(e) == (e < 2));
  CHECK(audio.detect(0, false) == AudioStatus::Ok && gpu.mmio.peek(0x5E78) == bits);
  CHECK(audio.detect(1, false) == AudioStatus::Ok && gpu.mmio.peek(0x5E78) == 0);
  // Every write of the pin alternated: on, off, on, ... (never two equal writes in a row).
  const std::vector<uint64_t> written = gpu.mmio.writes_to(0x5E78);
  bool alternates = true;
  for (size_t i = 1; i < written.size(); ++i) alternates &= written[i] != written[i - 1];
  CHECK(alternates && !written.empty());
}

}  // namespace

int main() {
  helpers();
  hdmi_with_audio();
  dto_and_deep_colour();
  calculated_acr();
  hdmi_without_audio();
  displayport();
  enables();
  pin();
  refusals();
  aruba();
  threads();
  if (g_failed != 0) {
    printf("AmdEvergreenAudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenAudioTest: all passed\n");
  return 0;
}
