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

// HDMI and DisplayPort audio (RadeonKmsCore/AmdRadeonAudio) against docs/Hardware/AMD/RadeonKmsCore.Platform.md section 3: the engine
// and pin count of each chip, the ACR table and formula with its range warning, the DCE3.2 DTO, the DCE8 divider decode, descriptor,
// speaker and lip-sync words, the exact register order of the DCE3.2 and DCE6/DCE8 mode sets (HDMI with and without audio, deep colour,
// DisplayPort with the DCE8 DTO scaling), pin choice from the endpoints' connectivity with sharing and release, the HDMI and DP
// enables, every refusal, and four threads on one endpoint pair.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The Azalia endpoints behind each pin's index/data pair (0x5e00 + 0x18 * pin). A data access must follow its own thread's index
// write; a data write needs WRITE_EN in it.
struct Endpoints {
  std::mutex mutex;
  std::map<uint32_t, std::map<uint32_t, uint32_t>> values;   // pin -> index -> value
  uint32_t index[7] = {}, write_enable[7] = {};
  std::thread::id owner[7];
  int violations = 0;

  void attach(RegisterModel& mmio, uint32_t pins) {
    for (uint32_t pin = 0; pin < pins; ++pin) {
      const uint32_t base = 0x5e00 + 0x18 * pin;
      mmio.define(base).on_write([this, pin](uint64_t v) {
        std::lock_guard<std::mutex> guard(mutex);
        index[pin] = static_cast<uint32_t>(v) & 0xff;
        write_enable[pin] = static_cast<uint32_t>(v) & 0x100;
        owner[pin] = std::this_thread::get_id();
      });
      mmio.define(base + 4)
          .on_write([this, pin](uint64_t v) {
            std::lock_guard<std::mutex> guard(mutex);
            if (!write_enable[pin] || owner[pin] != std::this_thread::get_id()) ++violations;
            values[pin][index[pin]] = static_cast<uint32_t>(v);
          })
          .on_read([this, pin](uint64_t) -> uint64_t {
            std::lock_guard<std::mutex> guard(mutex);
            if (write_enable[pin] || owner[pin] != std::this_thread::get_id()) ++violations;
            return values[pin][index[pin]];
          });
    }
  }
  uint32_t get(uint32_t pin, uint32_t idx) {
    std::lock_guard<std::mutex> guard(mutex);
    return values[pin][idx];
  }
  void set(uint32_t pin, uint32_t idx, uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex);
    values[pin][idx] = v;
  }
};

struct Board {
  explicit Board(Family family, uint32_t flags = flag::kPcie)
      : mmio("mmio", 0x20000), access(mmio, AmdRadeonChip(family, flags, 0x6798), time) {
    endpoints.attach(mmio, audio_pin_count(access.chip()));
  }
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  Endpoints endpoints;
};

std::vector<uint8_t> avi_frame() {
  std::vector<uint8_t> f(17);
  f[0] = 0x82, f[1] = 2, f[2] = 13;
  for (uint32_t i = 3; i < 17; ++i) f[i] = static_cast<uint8_t>(0x10 + i);   // PB0 = 0x13 ... PB13 = 0x20
  return f;
}

EdidAudio::Info sink_with_two_pcm() {
  EdidAudio::Info s;
  s.sad_count = 3;
  s.sads[0] = {1, 1, 0x07, 0x07};    // PCM 2 ch, 32/44.1/48
  s.sads[1] = {1, 7, 0x7f, 0x05};    // PCM 8 ch, up to 192
  s.sads[2] = {2, 5, 0x07, 0x50};    // AC-3 6 ch
  s.speaker_count = 3;
  s.speaker_allocation = 0x4b;
  s.latency_present[0] = true;
  s.video_latency[0] = 21, s.audio_latency[0] = 11;
  return s;
}

void engines() {
  struct Row {
    Family family;
    uint32_t flags;
    AudioEngine engine;
    uint32_t pins;
  };
  const Row rows[] = {
      {Family::R300, flag::kAgp, AudioEngine::None, 0},       {Family::RS690, flag::kIgp, AudioEngine::R600, 1},
      {Family::RV620, flag::kPcie, AudioEngine::R600, 1},     {Family::RV770, flag::kPcie, AudioEngine::R600, 1},
      {Family::RV730, flag::kPcie, AudioEngine::Dce32, 1},    {Family::RV740, flag::kPcie, AudioEngine::Dce32, 1},
      {Family::Cedar, flag::kPcie, AudioEngine::Dce4, 1},     {Family::Cayman, flag::kPcie, AudioEngine::Dce4, 1},
      {Family::Aruba, flag::kIgp, AudioEngine::Dce6, 6},      {Family::Tahiti, flag::kPcie, AudioEngine::Dce6, 6},
      {Family::Oland, flag::kPcie, AudioEngine::Dce6, 2},     {Family::Hainan, flag::kPcie, AudioEngine::None, 0},
      {Family::Bonaire, flag::kPcie, AudioEngine::Dce6, 7},   {Family::Hawaii, flag::kPcie, AudioEngine::Dce6, 7},
      {Family::Kaveri, flag::kIgp, AudioEngine::Dce6, 7},     {Family::Kabini, flag::kIgp, AudioEngine::Dce6, 3},
      {Family::Mullins, flag::kIgp, AudioEngine::Dce6, 3},
  };
  for (const Row& row : rows) {
    const AmdRadeonChip chip(row.family, row.flags, 0);
    CHECK(audio_engine(chip) == row.engine);
    CHECK(audio_pin_count(chip) == row.pins);
  }
  CHECK(!audio_dp_supported(AudioEngine::R600) && audio_dp_supported(AudioEngine::Dce32) && audio_dp_supported(AudioEngine::Dce6));
  CHECK(audio_encoder_count(AmdRadeonChip(Family::RV730, flag::kPcie, 0)) == 2);
  CHECK(audio_encoder_count(AmdRadeonChip(Family::Tahiti, flag::kPcie, 0)) == 6);
  CHECK(audio_encoder_count(AmdRadeonChip(Family::Hawaii, flag::kPcie, 0)) == 7);
  CHECK(audio_encoder_offset(AmdRadeonChip(Family::RV730, flag::kPcie, 0), 1) == 0x400);
  CHECK(audio_encoder_offset(AmdRadeonChip(Family::Tahiti, flag::kPcie, 0), 2) == 0x9800);
  CHECK(audio_encoder_offset(AmdRadeonChip(Family::Hawaii, flag::kPcie, 0), 6) == 0xc800);
  CHECK(audio_encoder_offset(AmdRadeonChip(Family::Tahiti, flag::kPcie, 0), 6) == 0);   // no seventh block on DCE6
}

void acr() {
  AudioAcr a = audio_acr(74176);
  CHECK(a.from_table && a.n[0] == 4096 && a.cts[0] == 74176 && a.n[1] == 5733 && a.cts[1] == 75335 && a.n[2] == 6144 && a.cts[2] == 74176);
  a = audio_acr(25175);
  CHECK(a.from_table && a.n[1] == 28224 && a.cts[1] == 125875);
  a = audio_acr(148500);
  CHECK(a.from_table && a.n[1] == 6272 && a.cts[1] == 165000 && a.cts[2] == 148500);
  // Computed: the reduced fraction, scaled to the first N at or above 128 * fs / 1000.
  a = audio_acr(65000);
  CHECK(!a.from_table && a.n[0] == 4096 && a.cts[0] == 65000 && a.n[1] == 7056 && a.cts[1] == 81250 && a.n[2] == 6144 && a.cts[2] == 65000);
  CHECK(!a.n_out_of_range[0] && !a.n_out_of_range[1] && !a.n_out_of_range[2]);
  a = audio_acr(297000);
  CHECK(a.n[1] == 5880 && a.cts[1] == 309375);
  a = audio_acr(108000);
  CHECK(a.n[1] == 5684 && a.cts[1] == 108750);
  // An odd clock whose 44.1 kHz N lands above 128 * fs / 300: warned, still used.
  a = audio_acr(25001);
  CHECK(a.n[1] == 28224 && a.cts[1] == 125005 && a.n_out_of_range[1] && !a.n_out_of_range[0]);
}

void small_words() {
  CHECK(dce32_audio_dto(25175).phase == 24000 && dce32_audio_dto(25175).wallclock_ratio == 0);
  CHECK(dce32_audio_dto(47999).wallclock_ratio == 0 && dce32_audio_dto(48000).phase == 48000 && dce32_audio_dto(48000).wallclock_ratio == 1);
  CHECK(dce32_audio_dto(96000).phase == 96000 && dce32_audio_dto(96000).wallclock_ratio == 2);
  CHECK(dce32_audio_dto(192000).phase == 192000 && dce32_audio_dto(594000).wallclock_ratio == 3);
  CHECK(audio_dfs_divider(7) == 0 && audio_dfs_divider(8) == 200 && audio_dfs_divider(63) == 1575);
  CHECK(audio_dfs_divider(64) == 1600 && audio_dfs_divider(95) == 3150 && audio_dfs_divider(96) == 3200 && audio_dfs_divider(127) == 6300);
  CHECK(audio_dfs_divider(128) == 0 && audio_dfs_divider(0) == 0);
  const EdidAudio::Info sink = sink_with_two_pcm();
  // PCM: the 8-channel SAD's fields, stereo frequencies the union of both PCM SADs.
  CHECK(audio_descriptor_word(sink, 1) == (7u | 0x7fu << 8 | 0x05u << 16 | 0x7fu << 24));
  CHECK(audio_descriptor_word(sink, 2) == (5u | 0x07u << 8 | 0x50u << 16));
  CHECK(audio_descriptor_word(sink, 7) == 0);
  // A compressed format stops at its first descriptor even if a later one has more channels.
  EdidAudio::Info two_ac3;
  two_ac3.sad_count = 2;
  two_ac3.sads[0] = {2, 1, 0x03, 0x10};
  two_ac3.sads[1] = {2, 5, 0x07, 0x50};
  CHECK(audio_descriptor_word(two_ac3, 2) == (1u | 0x03u << 8 | 0x10u << 16));
  // A mono PCM SAD (channel code 0) still counts.
  EdidAudio::Info mono;
  mono.sad_count = 1;
  mono.sads[0] = {1, 0, 0x01, 0x01};
  CHECK(audio_descriptor_word(mono, 1) == (0u | 0x01u << 8 | 0x01u << 16 | 0x01u << 24));
  CHECK(audio_descriptor_coding_type(0) == 1 && audio_descriptor_coding_type(8) == 0 && audio_descriptor_coding_type(9) == 10 &&
        audio_descriptor_coding_type(12) == 0 && audio_descriptor_coding_type(13) == 14 && audio_descriptor_coding_type(14) == 0);
  // Speaker words: the connection bit of the other kind cleared, other bits kept, 5 without an allocation block.
  CHECK(audio_speaker_word(0xff02007f | 1u << 17, sink, false) == (0xff000000u | 1u << 16 | 0x4b));
  CHECK(audio_speaker_word(1u << 16 | 0x7f, sink, true) == (1u << 17 | 0x4b));
  EdidAudio::Info none;
  CHECK(audio_speaker_word(0, none, false) == (1u << 16 | 5));
  CHECK(audio_lipsync_word(sink, false) == (21u | 11u << 8) && audio_lipsync_word(sink, true) == 0);
  EdidAudio::Info inter;
  inter.latency_present[1] = true;
  inter.video_latency[1] = 3, inter.audio_latency[1] = 4;
  CHECK(audio_lipsync_word(inter, true) == (3u | 4u << 8) && audio_lipsync_word(inter, false) == 0);
}

AudioModeSet hdmi_mode(uint32_t encoder, uint32_t crtc, const std::vector<uint8_t>& avi) {
  AudioModeSet m;
  m.encoder = encoder;
  m.crtc = crtc;
  m.sink_audio = true;
  m.clock_khz = 148500;
  m.avi = ConstByteView(avi.data(), avi.size());
  return m;
}

void dce32_mode_set() {
  Board b(Family::RV730);
  AmdRadeonAudio audio(b.access);
  CHECK(audio.engine() == AudioEngine::Dce32 && audio.pin_count() == 1);
  CHECK(audio.init() == AudioStatus::Ok && b.mmio.peek(0x7300) == 0);
  CHECK(audio.detect(1, true) == AudioStatus::Ok && audio.pin_of(1) == 0 && b.mmio.peek(0x7300) == 0x8f000000u);
  const std::vector<uint8_t> avi = avi_frame();
  const EdidAudio::Info sink = sink_with_two_pcm();
  const uint32_t o = 0x400;
  b.mmio.poke(0x71bc, 0xa0000000u | 1u << 17 | 0x3);      // a DP connection and old speakers
  b.mmio.poke(0x0530, 0x70);                              // other DTO1 control bits
  b.mmio.poke(0x7410 + o, 0x100);                         // other VBI bits
  b.mmio.poke(0x74ac + o, 0xabc);                         // the low bits of ACR_32_0 stay
  b.mmio.clear_log();
  AudioModeSet m = hdmi_mode(1, 1, avi);
  CHECK(audio.mode_set(m, sink) == AudioStatus::Ok);
  const uint32_t pb_words[4] = {0x16151413u, 0x1a191817u, 0x1e1d1c1bu, 0x2u << 24 | 0x20u << 8 | 0x1fu};
  // 148500 / 24000 = 6: phase 96000, wall-clock ratio 2.
  const std::vector<RegisterModel::Write> wanted = {
      {0x7428 + o, 1},
      {0x71bc, 0xa0000000u | 1u << 16 | 0x4b},
      {0x71c8, 7u | 0x7fu << 8 | 0x05u << 16 | 0x7fu << 24}, {0x71cc, 5u | 0x07u << 8 | 0x50u << 16},
      {0x71d0, 0}, {0x71d4, 0}, {0x71d8, 0}, {0x71dc, 0}, {0x71e0, 0}, {0x71e4, 0},
      {0x71ec, 0}, {0x71f0, 0}, {0x71f4, 0}, {0x71fc, 0},
      {0x0530, 0x70 | 2}, {0x0524, 96000}, {0x0528, 148500}, {0x0534, 1},
      {0x7410 + o, 0x100 | 0x31},                                           // VBI: null, GC send, GC continuous
      {0x740c + o, 0x1100},                                                 // ACR source and auto-send
      {0x74ac + o, 0xabc | 148500u << 12}, {0x74b0 + o, 4096},              // 32 kHz
      {0x74b4 + o, 165000u << 12}, {0x74b8 + o, 6272},                      // 44.1 kHz
      {0x74bc + o, 148500u << 12}, {0x74c0 + o, 6144},                      // 48 kHz
      {0x7408 + o, 0x10 | 3u << 16}, {0x7604 + o, 1u | 1u << 26},           // audio packets, sample send and CS update
      {0x7414 + o, 0x30}, {0x7418 + o, 0x200},                              // audio infoframe send, line 2
      {0x7454 + o, pb_words[0]}, {0x7458 + o, pb_words[1]}, {0x745c + o, pb_words[2]}, {0x7460 + o, pb_words[3]},
      {0x7418 + o, 0x202}, {0x7414 + o, 0x33},                              // AVI line 2, AVI send and continuous
      {0x7428 + o, 0},                                                      // unmute
  };
  CHECK(b.mmio.wrote_exactly(wanted));
  // HDMI without audio: AVI only (no deep colour on DCE3.2).
  b.mmio.clear_log();
  m.sink_audio = false;
  CHECK(audio.mode_set(m, sink) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x7454 + o, pb_words[0]}, {0x7458 + o, pb_words[1]}, {0x745c + o, pb_words[2]},
                              {0x7460 + o, pb_words[3]}, {0x7418 + o, 0x202}, {0x7414 + o, 0x33}}));
  // DisplayPort: speakers (DP), descriptors, the DTO at the VCO * 10, audio packets, AVI; encoder 0 uses DTO0.
  b.mmio.clear_log();
  m.encoder = 0;
  m.dp = true;
  m.sink_audio = true;
  m.dp_vco_frequency = 54000;
  EdidAudio::Info empty;   // no SADs: the descriptors are left alone
  CHECK(audio.mode_set(m, empty) == AudioStatus::Ok);
  const std::vector<RegisterModel::Write> dp = {
      {0x71bc, 0xa0000000u | 1u << 17 | 5}, {0x0520, 3}, {0x0514, 192000}, {0x0518, 540000}, {0x0534, 0},
      {0x7408, 0x10 | 3u << 16}, {0x7604, 1u | 1u << 26}, {0x7414, 0x30}, {0x7418, 0x200},
      {0x7454, pb_words[0]}, {0x7458, pb_words[1]}, {0x745c, pb_words[2]}, {0x7460, pb_words[3]}, {0x7418, 0x202}, {0x7414, 0x33},
  };
  CHECK(b.mmio.wrote_exactly(dp));
  // The HDMI and DP enables are the ATOM encoder table's on DCE3.2.
  b.mmio.clear_log();
  CHECK(audio.hdmi_enable(0, true, true) == AudioStatus::Ok && audio.dp_enable(1, true, true) == AudioStatus::Ok);
  CHECK(b.mmio.write_count() == 0);
  // Both encoders share the one pin; it stays enabled until the last lets go.
  CHECK(audio.detect(0, true) == AudioStatus::Ok && audio.pin_of(0) == 0);
  CHECK(audio.detect(1, false) == AudioStatus::Ok && b.mmio.peek(0x7300) == 0x8f000000u && audio.pin_of(1) == AmdRadeonAudio::kNoPin);
  CHECK(audio.detect(0, false) == AudioStatus::Ok && b.mmio.peek(0x7300) == 0);
}

void dce6_mode_set() {
  Board b(Family::Tahiti);
  AmdRadeonAudio audio(b.access);
  // Pins 0 and 1 have no physical connection; 2 to 5 do.
  b.endpoints.set(0, 0x56, 1u << 30);
  b.endpoints.set(1, 0x56, 1u << 30 | 0x1234);
  for (uint32_t pin = 2; pin < 6; ++pin) b.endpoints.set(pin, 0x56, 2u << 30);
  for (uint32_t pin = 0; pin < 6; ++pin) b.endpoints.set(pin, 0x54, 0x80000000u);
  CHECK(audio.init() == AudioStatus::Ok);
  for (uint32_t pin = 0; pin < 6; ++pin) CHECK(b.endpoints.get(pin, 0x54) == 0);
  CHECK(audio.detect(3, true) == AudioStatus::Ok && audio.pin_of(3) == 2 && b.endpoints.get(2, 0x54) == 0x80000000u);
  CHECK(audio.detect(3, true) == AudioStatus::Ok && audio.pin_of(3) == 2);   // keeps its pin
  CHECK(audio.detect(0, true) == AudioStatus::Ok && audio.pin_of(0) == 3);
  CHECK(audio.detect(1, true) == AudioStatus::Ok && audio.pin_of(1) == 4);
  CHECK(audio.detect(2, true) == AudioStatus::Ok && audio.pin_of(2) == 5);
  CHECK(audio.detect(4, true) == AudioStatus::Ok && audio.pin_of(4) == 5);   // all taken: the last connected pin is shared
  CHECK(audio.detect(2, false) == AudioStatus::Ok && b.endpoints.get(5, 0x54) == 0x80000000u);   // encoder 4 still has it
  CHECK(audio.detect(4, false) == AudioStatus::Ok && b.endpoints.get(5, 0x54) == 0);
  CHECK(audio.detect(6, true) == AudioStatus::BadEncoder);
  CHECK(b.endpoints.violations == 0);

  const std::vector<uint8_t> avi = avi_frame();
  const EdidAudio::Info sink = sink_with_two_pcm();
  const uint32_t o = 0x0c00;   // encoder 1, pin 4
  b.endpoints.set(4, 0x25, 0xc0000000u | 1u << 17 | 0x11);
  b.mmio.poke(0x7058 + o, 0x10);
  b.mmio.poke(0x7030 + o, 0x5 | 3u << 28);
  b.mmio.poke(0x712c + o, 0x40);
  b.mmio.poke(0x7048 + o, 0x3f | 0x200);
  b.mmio.clear_log();
  AudioModeSet m = hdmi_mode(1, 4, avi);
  m.bpc = 10;
  CHECK(audio.mode_set(m, sink) == AudioStatus::Ok);
  const uint32_t pin = 0x5e00 + 0x18 * 4;
  auto ep_read = [pin](uint32_t index) { return RegisterModel::Write{pin, index}; };
  auto ep_write = [pin](uint32_t index, uint32_t value) {
    return std::vector<RegisterModel::Write>{{pin, 0x100 | index}, {pin + 4, value}};
  };
  std::vector<RegisterModel::Write> wanted = {{0x7058 + o, 0x11}, ep_read(0x25)};
  auto add = [&wanted](const std::vector<RegisterModel::Write>& more) { wanted.insert(wanted.end(), more.begin(), more.end()); };
  add(ep_write(0x25, 0xc0000000u | 1u << 16 | 0x4b));
  const uint32_t words[14] = {7u | 0x7fu << 8 | 0x05u << 16 | 0x7fu << 24, 5u | 0x07u << 8 | 0x50u << 16};
  for (uint32_t i = 0; i < 14; ++i) {
    if (i == 8 || i == 12) continue;
    add(ep_write(0x28 + i, words[i]));
  }
  add(ep_write(0x37, 21u | 11u << 8));
  add({{0x05ac, 4}, {0x05b0, 24000}, {0x05b4, 148500}});               // DTO0 from CRTC 4
  add({{0x7040 + o, 0x31}});                                            // VBI
  add({{0x7030 + o, 0x5 | 1u << 24 | 1u << 28}});                       // 30-bit deep colour
  add({{0x703c + o, 0x1000}});                                          // deep colour: hardware CTS, auto-send only
  add({{0x70dc + o, 148500u << 12}, {0x70e0 + o, 4096}, {0x70e4 + o, 165000u << 12}, {0x70e8 + o, 6272},
       {0x70ec + o, 148500u << 12}, {0x70f0 + o, 6144}});
  add({{0x7134 + o, 0x80}, {0x7104 + o, 1u << 20}, {0x7108 + o, 2u << 20}, {0x7120 + o, 0x876543}, {0x705c + o, 0xff00},
       {0x7038 + o, 0x10 | 3u << 16}, {0x712c + o, 0x40 | 1u << 11 | 1u << 26}});
  add({{0x713c + o, 4}});                                               // the pin
  add({{0x7084 + o, 0x16151413u}, {0x7088 + o, 0x1a191817u}, {0x708c + o, 0x1e1d1c1bu}, {0x7090 + o, 0x2u << 24 | 0x20u << 8 | 0x1fu},
       {0x7048 + o, 0x200 | 2}});
  add({{0x7058 + o, 0x10}});                                            // unmute
  CHECK(b.mmio.wrote_exactly(wanted));
  CHECK(b.endpoints.get(4, 0x28) == words[0] && b.endpoints.get(4, 0x37) == (21u | 11u << 8));
  // 8 bpc: software CTS; 12 bpc: 36-bit deep colour; 6: none.
  for (uint32_t bpc : {8u, 12u, 6u}) {
    b.mmio.clear_log();
    m.bpc = bpc;
    CHECK(audio.mode_set(m, sink) == AudioStatus::Ok);
    CHECK(b.mmio.writes_to(0x703c + o).back() == (bpc > 8 ? 0x1000u : 0x1100u));
    const uint32_t depth = bpc == 12 ? (1u << 24 | 2u << 28) : 0;
    CHECK(b.mmio.writes_to(0x7030 + o).back() == (0x5 | depth));
  }
  // Without audio: colour depth and AVI only.
  b.mmio.clear_log();
  m.sink_audio = false;
  m.bpc = 8;
  CHECK(audio.mode_set(m, sink) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x7030 + o, 0x5}, {0x7084 + o, 0x16151413u}, {0x7088 + o, 0x1a191817u}, {0x708c + o, 0x1e1d1c1bu},
                              {0x7090 + o, 0x2u << 24 | 0x20u << 8 | 0x1fu}, {0x7048 + o, 0x200 | 2}}));
  // An encoder with audio but no pin: the video parts, then NoPin.
  b.mmio.clear_log();
  m.encoder = 5;
  m.sink_audio = true;
  CHECK(audio.mode_set(m, sink) == AudioStatus::NoPin);
  CHECK(b.mmio.write_count() == 6 && b.mmio.writes_to(0x7084 + 0xbc00).size() == 1);

  // HDMI enable with and without audio, and off.
  b.mmio.clear_log();
  b.mmio.poke(0x712c + o, 0x40);
  CHECK(audio.hdmi_enable(1, true, true) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x7044 + o, 0x33}, {0x712c + o, 0x41}}));
  b.mmio.clear_log();
  CHECK(audio.hdmi_enable(1, true, false) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x7044 + o, 0x03}, {0x712c + o, 0x40}}));
  b.mmio.clear_log();
  CHECK(audio.hdmi_enable(1, false, true) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x712c + o, 0x40}, {0x7044 + o, 0}}));
  // DP secondary stream on and off.
  b.mmio.clear_log();
  CHECK(audio.dp_enable(2, true, true) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x712c + 0x9800, 1}, {0x72a4 + 0x9800, 1}, {0x7280 + 0x9800, 0x1111}}));
  b.mmio.clear_log();
  CHECK(audio.dp_enable(2, true, false) == AudioStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{0x7280 + 0x9800, 0}, {0x712c + 0x9800, 0}}));
  CHECK(b.endpoints.violations == 0);
}

void dce8_dp() {
  Board b(Family::Hawaii);
  AmdRadeonAudio audio(b.access);
  CHECK(audio.pin_count() == 7);
  for (uint32_t pin = 0; pin < 7; ++pin) b.endpoints.set(pin, 0x56, 0);
  CHECK(audio.detect(6, true) == AudioStatus::Ok && audio.pin_of(6) == 0);
  const std::vector<uint8_t> avi = avi_frame();
  EdidAudio::Info sink;
  AudioModeSet m = hdmi_mode(6, 5, avi);
  m.dp = true;
  m.dp_vco_frequency = 270000;     // * 10 = 2700000
  b.mmio.poke(0x0490, 16u << 24);  // divider code 16: 400
  b.mmio.clear_log();
  CHECK(audio.mode_set(m, sink) == AudioStatus::Ok);
  CHECK(b.mmio.writes_to(0x05ac).back() == (0x10u | 5));
  CHECK(b.mmio.writes_to(0x05b8).back() == 24000 && b.mmio.writes_to(0x05bc).back() == 2700000u * 100 / 400);
  CHECK(b.mmio.writes_to(0x05c0).empty() && b.mmio.writes_to(0x703c + 0xc800).empty() && b.mmio.writes_to(0x7058 + 0xc800).empty());
  CHECK(b.mmio.writes_to(0x713c + 0xc800).back() == 0);
  CHECK(b.endpoints.get(0, 0x25) == (1u << 17 | 5));
  // An unused divider code leaves the clock unscaled.
  b.mmio.poke(0x0490, 5u << 24);
  CHECK(audio.mode_set(m, sink) == AudioStatus::Ok && b.mmio.writes_to(0x05bc).back() == 2700000u);
  // On DCE6 the DP DTO is DTO1 at 0x5c0/0x5c4, unscaled.
  Board t(Family::Pitcairn);
  AmdRadeonAudio six(t.access);
  for (uint32_t pin = 0; pin < 6; ++pin) t.endpoints.set(pin, 0x56, 0);
  CHECK(six.detect(0, true) == AudioStatus::Ok);
  m.encoder = 0;
  t.mmio.poke(0x0490, 16u << 24);
  CHECK(six.mode_set(m, sink) == AudioStatus::Ok);
  CHECK(t.mmio.writes_to(0x05c0).back() == 24000 && t.mmio.writes_to(0x05c4).back() == 2700000u && t.mmio.read_count(0x0490) == 0);
  // DP without audio writes nothing.
  t.mmio.clear_log();
  m.sink_audio = false;
  CHECK(six.mode_set(m, sink) == AudioStatus::Ok && t.mmio.write_count() == 0);
}

void refusals() {
  const std::vector<uint8_t> avi = avi_frame();
  EdidAudio::Info sink;
  for (Family f : {Family::RV620, Family::RV770, Family::Cedar, Family::Barts, Family::R420}) {
    Board b(f);
    AmdRadeonAudio audio(b.access);
    b.mmio.clear_log();
    CHECK(audio.init() == AudioStatus::NotThisEngine && audio.detect(0, true) == AudioStatus::NotThisEngine);
    CHECK(audio.mode_set(hdmi_mode(0, 0, avi), sink) == AudioStatus::NotThisEngine);
    CHECK(audio.hdmi_enable(0, true, true) == AudioStatus::NotThisEngine && audio.dp_enable(0, true, true) == AudioStatus::NotThisEngine);
    CHECK(b.mmio.write_count() == 0);
  }
  Board b(Family::Verde);
  AmdRadeonAudio audio(b.access);
  b.mmio.clear_log();
  CHECK(audio.mode_set(hdmi_mode(6, 0, avi), sink) == AudioStatus::BadEncoder);
  CHECK(audio.mode_set(hdmi_mode(0, 8, avi), sink) == AudioStatus::BadCrtc);
  std::vector<uint8_t> short_avi(avi.begin(), avi.begin() + 16);
  CHECK(audio.mode_set(hdmi_mode(0, 0, short_avi), sink) == AudioStatus::BadInfoframe);
  std::vector<uint8_t> not_avi = avi;
  not_avi[0] = 0x84;
  CHECK(audio.mode_set(hdmi_mode(0, 0, not_avi), sink) == AudioStatus::BadInfoframe);
  CHECK(audio.hdmi_enable(6, true, true) == AudioStatus::BadEncoder && audio.dp_enable(7, true, true) == AudioStatus::BadEncoder);
  CHECK(b.mmio.write_count() == 0);
  // Out-of-range pins: nothing touched.
  CHECK(audio.endpoint_read(6, 0x25) == 0 && !audio.pin_connected(6));
  audio.endpoint_write(6, 0x25, 1);
  CHECK(b.mmio.write_count() == 0 && audio.pin_of(9) == AmdRadeonAudio::kNoPin);
  // No connected pin at all.
  for (uint32_t pin = 0; pin < 6; ++pin) b.endpoints.set(pin, 0x56, 1u << 30);
  CHECK(audio.detect(0, true) == AudioStatus::NoPin && audio.pin_of(0) == AmdRadeonAudio::kNoPin);
}

void threads() {
  Board b(Family::Bonaire);
  AmdRadeonAudio audio(b.access);
  for (uint32_t pin = 0; pin < 7; ++pin) b.endpoints.set(pin, 0x56, 0);
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < 4; ++t) {
    workers.emplace_back([&audio, t] {
      for (int i = 0; i < 300; ++i) {
        audio.endpoint_write(0, 0x40 + t, static_cast<uint32_t>(i));
        (void)audio.endpoint_read(0, 0x40 + t);
        (void)audio.detect(t, (i & 1) == 0);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(b.endpoints.violations == 0);
  for (uint32_t t = 0; t < 4; ++t) CHECK(b.endpoints.get(0, 0x40 + t) == 299 && audio.pin_of(t) == AmdRadeonAudio::kNoPin);
  for (uint32_t pin = 0; pin < 7; ++pin) CHECK(b.endpoints.get(pin, 0x54) == 0);
}

}  // namespace

int main() {
  engines();
  acr();
  small_words();
  dce32_mode_set();
  dce6_mode_set();
  dce8_dp();
  refusals();
  threads();
  if (g_failed != 0) {
    printf("AmdRadeonAudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAudioTest: all passed\n");
  return 0;
}
