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

// Display audio (12.16.7): the pixel clock index table and its version 12 limit, the N tables, the DSC 4K hblank values worked by
// hand, the enable and disable order with the vblank waits (HDMI with and without a table N, DP, DP 2.0 SDP split, Wa_14020863754),
// the AUD_FREQ_CNTRL rules (12+, Tiger Lake firmware value, the broken value), the power reference count, the pin buffer, the Gemini
// Lake CD clock floor, the codec wake and a dead device.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAudio.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;
using A = IntelDisplaySklAudio;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x1F;
  return info;
}

// Records vblank waits in the register log's order by writing a marker register.
struct FakeVblank final : IAudioVblankWait {
  RegisterModel& r;
  explicit FakeVblank(RegisterModel& model) : r(model) {}
  void wait_vblank(uint8_t pipe) override { r.write32(0x1F0000, 0xB0u | pipe); }
};
constexpr uint32_t kVbl = 0x1F0000;

void test_tables() {
  const DisplayInfo icl = info_of(Platform::IceLake, 11), tgl = info_of(Platform::TigerLake, 12);
  CHECK(audio_pixel_clock_index(icl, 25175) == 0 && audio_pixel_clock_index(icl, 148500) == 9 && audio_pixel_clock_index(icl, 74250) == 7);
  CHECK(audio_pixel_clock_index(icl, 297000) == 1 && audio_pixel_clock_index(tgl, 297000) == 11 && audio_pixel_clock_index(tgl, 594000) == 13);
  CHECK(audio_pixel_clock_index(tgl, 100000) == 1);
  CHECK(audio_hdmi_n(297000, 48000) == 5120 && audio_hdmi_n(594000, 44100) == 9408 && audio_hdmi_n(296703, 192000) == 23296);
  CHECK(audio_hdmi_n(370878, 48000) == 11648 && audio_hdmi_n(445500, 32000) == 4096 && audio_hdmi_n(297000, 22050) == 0);
  CHECK(audio_hdmi_n(148500, 48000) == 0);
  CHECK(A::early_enable(11, 1) == (1u << 19) && A::early_enable(12, 1) == (1u << 25));
}

AudioStream dsc_4k() {
  AudioStream s;
  s.pipe = 0, s.transcoder = 0, s.dp = true, s.dsc = true;
  s.pixel_clock_khz = 533250, s.port_clock_khz = 810000, s.lanes = 4, s.compressed_bpp_x16 = 12 * 16, s.cdclk_khz = 652800;
  s.hdisplay = 3840, s.htotal = 4000, s.vdisplay = 2160;
  return s;
}

void test_hblank() {
  // Worked by hand: available = 160 * 810000 / 533250 - 28 = 243 - 28 = 215; required = ceil(192000*4000/533250000) = 2 x (12 + 2)
  // = 28: delta 32. tu_data = 533250 * 192 * 8e6 / (810000 * 4 * 16 * 972261) = 16; tu_line = 3840 * 810000 * 972261 /
  // (64 * 533250 * 1e6) = 88; active = 87 * 64 + 16 = 5584; rise = (5584 + 6 * 23 + 4) * 533250 / 810000 = 5726 * 0.6583 = 3769;
  // prog = 3840 - 3769 + 32 = 103.
  const AudioStream s = dsc_4k();
  CHECK(audio_hblank_early_prog(s) == 103);
  // Room: (160 * 810000 - 12 * 533250) / (533250 * 14) = (129600000 - 6399000) / 7465500 = 16.
  CHECK(audio_samples_room(s) == 16);
  AudioStream narrow = s;
  narrow.htotal = 3848;   // 8 * 810000 < 12 * 533250
  CHECK(audio_samples_room(narrow) == 0);
}

void test_enable_hdmi() {
  RegisterModel r("mmio", 0x200000);
  drivertest::FakeDriverTime time;
  FakeVblank vbl(r);
  A audio(r, time, info_of(Platform::TigerLake, 12), vbl);
  AudioStream s;
  s.pipe = 1, s.transcoder = 1, s.pixel_clock_khz = 297000, s.port_clock_khz = 297000, s.sample_rate_hz = 48000;
  r.poke(0x65000 + 0x100, 0x20000000u);   // N value index set by firmware
  CHECK(audio.enable(s) == AudioStatus::Ok);
  const uint32_t n = 5120;
  const uint32_t cfg = (11u << 16) | ((n >> 12) << 20) | ((n & 0xFFF) << 4) | A::kCfgNProgEnable;
  CHECK(r.wrote_exactly({{0x650C0, A::output_enable(1)}, {kVbl, 0xB1}, {0x650C0, A::output_enable(1)}, {0x65100, cfg}, {0x65128, 0}}));
  // No table N: the hardware chooses.
  r.clear_log();
  s.sample_rate_hz = 0;
  CHECK(audio.enable(s) == AudioStatus::Ok && (r.peek(0x65100) & A::kCfgNProgEnable) == 0);
  // Disable: time stamps off (N prog enable), ELD invalid, two vblanks, presence off.
  r.poke_bits(0x650C0, A::eld_valid(1));
  r.clear_log();
  CHECK(audio.disable(s) == AudioStatus::Ok);
  const std::vector<drivertest::RegisterModel::Write> w = r.writes();
  CHECK(w.size() == 5 && w[0].offset == 0x65100 && (w[0].value & A::kCfgNProgEnable) != 0 && (w[0].value & A::kCfgNValueIndex) == 0);
  CHECK(w.size() == 5 && w[1].offset == 0x650C0 && w[2].offset == kVbl && w[3].offset == kVbl && w[4].offset == 0x650C0);
  CHECK(r.peek(0x650C0) == 0);
  CHECK(audio.enable(AudioStream{.pipe = 0, .transcoder = 4}) == AudioStatus::NoSuchTranscoder);
  r.set_dead(true);
  CHECK(audio.enable(AudioStream{}) == AudioStatus::DeviceNotAnswering && audio.disable(AudioStream{}) == AudioStatus::DeviceNotAnswering);
  for (uint8_t st = 0; st <= uint8_t(AudioStatus::DeviceNotAnswering); ++st) CHECK(audio_status_name(AudioStatus(st))[0] != '?');
}

void test_enable_dp() {
  // Meteor Lake 14.00: DP 2.0 SDP split, no Wa_14020863754; DSC 4K bucket 128 (prog 103 -> code 5), samples room 16 -> 0.
  RegisterModel r("mmio", 0x200000);
  drivertest::FakeDriverTime time;
  FakeVblank vbl(r);
  A mtl(r, time, info_of(Platform::MeteorLake, 14), vbl);
  AudioStream s = dsc_4k();
  s.sdp_split = true;
  CHECK(mtl.enable(s) == AudioStatus::Ok);
  CHECK(r.peek(0x65EF0) == ((1u << 24) | (5u << 3)) && r.peek(0x650BC) == A::kSdpSplit && r.writes_to(0x65F1C).empty());
  CHECK((r.peek(0x65000) & A::kCfgNValueIndex) != 0 && (r.peek(0x65000) & A::kCfgPixelClockMask) == 0);
  // Incomplete DSC stream.
  AudioStream bad = s;
  bad.lanes = 0;
  CHECK(mtl.enable(bad) == AudioStatus::BadStream);
  // Battlemage 14.01: the workaround bit; disable clears it and SDP split.
  RegisterModel b("mmio", 0x200000);
  FakeVblank vb(b);
  A bmg(b, time, info_of(Platform::Battlemage, 14, 1), vb);
  AudioStream plain;
  plain.dp = true, plain.transcoder = 2, plain.pipe = 2, plain.sdp_split = true;
  CHECK(bmg.enable(plain) == AudioStatus::Ok && b.peek(0x65F1C) == A::kDacbeDisableMinHblankFix && b.peek(0x65EF0) == (1u << 26));
  CHECK(bmg.disable(plain) == AudioStatus::Ok && b.peek(0x65F1C) == 0 && b.peek(0x652BC) == 0);
  CHECK((b.peek(0x65200) & (A::kCfgNValueIndex | A::kCfgNProgEnable)) == (A::kCfgNValueIndex | A::kCfgNProgEnable));
  // Ice Lake: early hblank bit 20 - t, no SDP split register.
  RegisterModel i("mmio", 0x200000);
  FakeVblank vi(i);
  A icl(i, time, info_of(Platform::IceLake, 11), vi);
  plain.transcoder = 1, plain.pipe = 1;
  CHECK(icl.enable(plain) == AudioStatus::Ok && i.peek(0x65EF0) == (1u << 19) && i.writes_to(0x651BC).empty());
  // Skylake: no AUD_CONFIG_BE.
  RegisterModel k("mmio", 0x200000);
  FakeVblank vk(k);
  A skl(k, time, info_of(Platform::Skylake, 9), vk);
  CHECK(skl.enable(plain) == AudioStatus::Ok && k.writes_to(0x65EF0).empty());
}

void test_power() {
  RegisterModel r("mmio", 0x200000);
  drivertest::FakeDriverTime time;
  FakeVblank vbl(r);
  // 12+: the fixed value.
  A lnl(r, time, info_of(Platform::LunarLake, 20), vbl);
  r.poke(0x65900, 0x1234);
  lnl.init();
  CHECK(lnl.freq_value() == A::kFreqGen12);
  lnl.get_power();
  lnl.get_power();
  CHECK(r.writes_to(0x65900).size() == 1 && r.peek(0x65900) == A::kFreqGen12 && r.peek(0x48414) == A::kPinBufEnable);
  lnl.put_power();
  lnl.put_power();
  lnl.put_power();   // below zero: ignored
  lnl.get_power();
  CHECK(r.writes_to(0x65900).size() == 2 && lnl.min_cdclk_khz() == 0);
  // Tiger Lake: the firmware value unless it is the broken one.
  A tgl(r, time, info_of(Platform::TigerLake, 12), vbl);
  r.poke(0x65900, 0x4321);
  tgl.init();
  CHECK(tgl.freq_value() == 0x4321);
  r.poke(0x65900, A::kFreqTglBroken);
  tgl.init();
  CHECK(tgl.freq_value() == A::kFreqGen12);
  // Skylake: the firmware value, no pin buffer.
  RegisterModel s("mmio", 0x200000);
  FakeVblank vs(s);
  A skl(s, time, info_of(Platform::Skylake, 9), vs);
  s.poke(0x65900, 0x77);
  skl.init();
  skl.get_power();
  CHECK(skl.freq_value() == 0x77 && s.writes_to(0x48414).empty());
  // Gemini Lake: 192 MHz while powered.
  A glk(s, time, info_of(Platform::GeminiLake, 10), vs);
  CHECK(glk.min_cdclk_khz() == 0);
  glk.get_power();
  CHECK(glk.min_cdclk_khz() == 192000);
  glk.put_power();
  CHECK(glk.min_cdclk_khz() == 0);
  // Codec wake.
  s.clear_log();
  const uint64_t before = time.total_delay_us();
  skl.codec_wake(true);
  CHECK(s.wrote_exactly({{0x65F10, 0}, {0x65F10, A::kCodecWake}}) && time.total_delay_us() - before == 2000);
  s.clear_log();
  skl.codec_wake(false);
  CHECK(s.wrote_exactly({{0x65F10, 0}}));
}

}  // namespace

int main() {
  test_tables();
  test_hblank();
  test_enable_hdmi();
  test_enable_dp();
  test_power();
  if (g_failed) {
    printf("IntelDisplaySklAudioTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklAudioTest: all passed\n");
  return 0;
}
