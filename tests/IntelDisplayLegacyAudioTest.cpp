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

// HD audio on the display side (DisplayLegacy.md section 12.25) against the register model: the pixel clock index and HDMI N tables
// generated from the document, the AUD_CONFIG values, the G4x hardware ELD buffer (ELD then zeros to the buffer size, valid last), the
// IBX/CPT/VLV AUD_CFG and port ELD-valid bits, the Haswell/Broadwell presence detect, ELD buffer (Broadwell PRM procedure, with a data
// port model whose address advances by itself), N for HDMI and the hardware CTS, the sample-rate update, the disable order, and the
// refusals (no ELD, an ELD that does not fit, a port or transcoder without audio, a pipe without vblanks).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyAudioTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static constexpr uint64_t kFrameUs = 16667;

static void model_frames(Rig& rig, uint8_t pipe) {
  rig.mmio.define(rig.io.address(reg::kPipeFrmcountG4x, pipe)).on_read([&rig](uint64_t) { return rig.time.now_us() / kFrameUs; });
}

// The index in the model's write log of the first write to `offset` with `value` (or any value), -1 if none.
static long index_of(const Rig& rig, uint64_t offset, int64_t value = -1) {
  const auto all = rig.mmio.writes();
  for (size_t i = 0; i < all.size(); ++i) {
    if (all[i].offset == offset && (value < 0 || all[i].value == static_cast<uint64_t>(value))) return static_cast<long>(i);
  }
  return -1;
}

static const uint8_t kEld[10] = {0x10, 0x00, 0x02, 0x00, 0x21, 0x43, 0x65, 0x87, 0xA9, 0xCB};

static void test_tables() {
  CHECK(sizeof(audio::kPixelClocks) / sizeof(audio::kPixelClocks[0]) == 14 && sizeof(audio::kHdmiN) / sizeof(audio::kHdmiN[0]) == 56);
  CHECK(audio_pixel_clock_index(25175) == 0 && audio_pixel_clock_index(27027) == 3 && audio_pixel_clock_index(74176) == 6);
  CHECK(audio_pixel_clock_index(148500) == 9 && audio_pixel_clock_index(148352) == 8);
  CHECK(audio_pixel_clock_index(148501) == 1 && audio_pixel_clock_index(297000) == 1 && audio_pixel_clock_index(100000) == 1);
  CHECK(audio_pixel_clock_index(0) == 1);
  CHECK(*audio_hdmi_n(297000, 24, 48000) == 5120 && *audio_hdmi_n(296703, 24, 44100) == 4459 && *audio_hdmi_n(594000, 24, 192000) == 24576);
  CHECK(*audio_hdmi_n(371250, 30, 32000) == 6144 && *audio_hdmi_n(370878, 30, 192000) == 46592);
  CHECK(*audio_hdmi_n(445500, 36, 192000) == 20480 && *audio_hdmi_n(445054, 36, 48000) == 5824);
  CHECK(!audio_hdmi_n(148500, 24, 48000) && !audio_hdmi_n(297000, 30, 48000) && !audio_hdmi_n(297000, 24, 22050));
}

static void test_config_values() {
  const uint32_t all = 0xFFFFFFFFu;
  CHECK(audio_config_enable_value(all, AudioSink::DisplayPort, 7, 5120u) == ((all & ~0x3FFFFFF0u) | 0x20000000u));
  CHECK(audio_config_enable_value(0x0FF0FFF0u, AudioSink::Hdmi, 9, {}) == 0x0FF9FFF0u);   // N fields kept, bit 28 cleared, index 9
  // N 5120 = 0x01400: bits 19:12 = 0x01 into 27:20, bits 11:0 = 0x400 into 15:4, bit 28.
  CHECK(audio_config_enable_value(0x20000008u, AudioSink::Hdmi, 1, 5120u) == (0x10000000u | (0x01u << 20) | (0x400u << 4) | (1u << 16) | 8u));
  CHECK(audio_config_disable_value(all, AudioSink::Hdmi) == ((all & ~0x2FF0FFF0u) | 0x10000000u));
  CHECK(audio_config_disable_value(0, AudioSink::DisplayPort) == 0x30000000u);
}

static void test_g4x() {
  {
    Rig rig(Platform::GM45, Pch::None, true);
    model_frames(rig, 1);
    rig.mmio.poke(0x620B4, (21u << 9) | (5u << 5) | reg::kG4xEldValid);   // 21-dword buffer, stale address and valid bit
    IntelDisplayLegacyAudio audio(rig.io);
    CHECK(audio.layout() == AudioLayout::G4x);
    AudioEnable s;
    s.pipe = 1;
    s.pixel_clock_khz = 74250;
    s.eld = ConstByteView(kEld, sizeof(kEld));
    CHECK(audio.enable(s) == DisplayStatus::Ok);
    const auto data = rig.mmio.writes_to(0x6210C);
    CHECK(data.size() == 21 && data[0] == 0x00020010u && data[1] == 0x87654321u && data[2] == 0x0000CBA9u && data[3] == 0 && data[20] == 0);
    const auto control = rig.mmio.writes_to(0x620B4);
    CHECK(control.size() == 2 && control[0] == (21u << 9) && control[1] == ((21u << 9) | reg::kG4xEldValid));
    CHECK(index_of(rig, 0x620B4) < index_of(rig, 0x6210C));
    CHECK(rig.time.now_us() >= kFrameUs - 100);   // a vblank first
    const uint64_t t = rig.time.now_us() / kFrameUs;
    CHECK(audio.disable(s) == DisplayStatus::Ok && rig.mmio.peek(0x620B4) == (21u << 9) && rig.time.now_us() / kFrameUs == t + 2);
  }
  {  // No ELD; an ELD longer than the buffer; no vblank.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x620B4, 2u << 9);   // 8 bytes
    IntelDisplayLegacyAudio audio(rig.io);
    AudioEnable s;
    s.pixel_clock_khz = 25200;
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument);
    s.eld = ConstByteView(kEld, sizeof(kEld));
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument && rig.mmio.write_count() == 0);
    s.eld = ConstByteView(kEld, 8);
    CHECK(audio.enable(s) == DisplayStatus::Timeout && rig.mmio.write_count() == 0);
    CHECK(audio.disable(s, false) == DisplayStatus::Ok);   // a stopped pipe: no wait
    s.pipe = 2;
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument && audio.disable(s) == DisplayStatus::InvalidArgument);
  }
  Rig old(Platform::I965GM, Pch::None, true);
  IntelDisplayLegacyAudio none(old.io);
  AudioEnable s;
  CHECK(none.layout() == AudioLayout::None && none.enable(s) == DisplayStatus::WrongPlatform && none.disable(s) == DisplayStatus::WrongPlatform);
}

static void test_pch_and_vlv() {
  {  // Cougar Point, pipe B, port C, HDMI.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    model_frames(rig, 1);
    rig.mmio.poke(0xE50C0, 0x777u);
    rig.mmio.poke(0xE5100, 0x3FFF0008u);
    IntelDisplayLegacyAudio audio(rig.io);
    CHECK(audio.layout() == AudioLayout::Cpt);
    AudioEnable s;
    s.pipe = 1;
    s.port = 2;
    s.pixel_clock_khz = 74250;
    CHECK(audio.enable(s) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xE50C0) == 0x767u);                                       // port C's ELD valid cleared
    CHECK(rig.mmio.peek(0xE5100) == ((0x3FFF0008u & ~0x300F0000u) | (7u << 16)));   // N fields kept
    CHECK(index_of(rig, 0xE50C0) < index_of(rig, 0xE5100));
    s.sink = AudioSink::DisplayPort;
    CHECK(audio.enable(s) == DisplayStatus::Ok && rig.mmio.peek(0xE5100) == ((0x3FFF0008u & ~0x300F0000u) | 0x20000000u));
    CHECK(audio.disable(s) == DisplayStatus::Ok && rig.mmio.peek(0xE5100) == 0x30000008u);
    s.port = 0;
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument);
    s.port = 2;
    s.sink = AudioSink::Hdmi;
    s.pixel_clock_khz = 0;
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument);
    s.pixel_clock_khz = 74250;
    s.pipe_bpp = 32;
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument);
  }
  {  // Ibex Peak registers; Valleyview has no port D, Cherryview does.
    Rig ibx(Platform::Ironlake, Pch::IbexPeak, true);
    model_frames(ibx, 0);
    IntelDisplayLegacyAudio a(ibx.io);
    AudioEnable s;
    s.port = 1;
    s.pixel_clock_khz = 148500;
    CHECK(a.layout() == AudioLayout::Ibx && a.enable(s) == DisplayStatus::Ok && ibx.mmio.peek(0xE2000) == (9u << 16));
    CHECK(!ibx.mmio.writes_to(0xE20C0).empty());
    Rig vlv(Platform::Valleyview);
    model_frames(vlv, 0);
    IntelDisplayLegacyAudio v(vlv.io);
    s.port = 3;
    CHECK(v.enable(s) == DisplayStatus::InvalidArgument);
    Rig chv(Platform::Cherryview);
    model_frames(chv, 2);
    chv.mmio.poke(0x1E20C0, 0x100u);
    IntelDisplayLegacyAudio c(chv.io);
    s.pipe = 2;
    CHECK(c.enable(s) == DisplayStatus::Ok && chv.mmio.peek(0x1E20C0) == 0 && chv.mmio.peek(0x1E2200) == (9u << 16));
  }
}

struct EldBuffer {
  std::vector<uint32_t> words = std::vector<uint32_t>(21, 0);
  uint32_t address = 0;
};

static void model_eld_buffer(Rig& rig, uint8_t transcoder, EldBuffer& buffer) {
  const uint64_t control = 0x650B4 + 0x100u * transcoder, data = 0x65050 + 0x100u * transcoder;
  rig.mmio.poke(control, 0x00005400u);   // reset value: 21 dwords
  rig.mmio.define(control).on_write([&buffer](uint64_t v) { buffer.address = (v >> 5) & 0x1F; });
  rig.mmio.define(data)
      .on_write([&buffer](uint64_t v) {
        if (buffer.address < buffer.words.size()) buffer.words[buffer.address] = static_cast<uint32_t>(v);
        ++buffer.address;
      })
      .on_read([&buffer](uint64_t) {
        const uint64_t value = buffer.address < buffer.words.size() ? buffer.words[buffer.address] : 0;
        ++buffer.address;
        return value;
      });
}

static void test_haswell() {
  {  // HDMI on transcoder B at 297 MHz, 48 kHz: N from the table; the ELD into the hardware buffer.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    model_frames(rig, 1);
    EldBuffer eld;
    model_eld_buffer(rig, 1, eld);
    eld.words[5] = 0xDEADBEEFu;   // the buffer is not cleared, and only the ELD's dwords are written
    rig.mmio.poke(0x650C0, 0x10u);   // a stale ELD valid of transcoder B
    rig.mmio.poke(0x65128, 0x00300000u);
    IntelDisplayLegacyAudio audio(rig.io);
    CHECK(audio.layout() == AudioLayout::Hsw);
    AudioEnable s;
    s.pipe = 1;
    s.transcoder = 1;
    s.pixel_clock_khz = 297000;
    s.sample_rate_hz = 48000;
    s.eld = ConstByteView(kEld, sizeof(kEld));
    CHECK(audio.enable(s) == DisplayStatus::Ok);
    const auto vld = rig.mmio.writes_to(0x650C0);
    CHECK(vld.size() == 3 && vld[0] == 0x50u && vld[1] == 0x40u && vld[2] == 0x50u);   // presence, valid off, valid after the ELD
    CHECK(eld.words[0] == 0x00020010u && eld.words[1] == 0x87654321u && eld.words[2] == 0x0000CBA9u && eld.words[5] == 0xDEADBEEFu);
    CHECK(rig.mmio.writes_to(0x65150).size() == 3);
    CHECK(rig.mmio.peek(0x65100) == (0x10000000u | (0x01u << 20) | (0x400u << 4) | (1u << 16)));
    CHECK(rig.mmio.peek(0x65128) == 0);   // hardware CTS
    CHECK(index_of(rig, 0x650C0, 0x40) < index_of(rig, 0x65150) && index_of(rig, 0x65150) < index_of(rig, 0x65100));
    uint8_t back[84] = {};
    uint32_t count = 0;
    CHECK(audio.read_eld(1, ByteView(back, sizeof(back)), &count) == DisplayStatus::Ok && count == 84);
    CHECK(back[0] == 0x10 && back[2] == 0x02 && back[9] == 0xCB && back[10] == 0 && back[20] == 0xEF);
    uint8_t small[6] = {};
    CHECK(audio.read_eld(1, ByteView(small, sizeof(small)), &count) == DisplayStatus::Ok && count == 4);
    // The audio driver reports 44.1 kHz: N 4704 = 0x1260; then an unknown rate: the hardware's N.
    CHECK(audio.update_sample_rate(s, 44100) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x65100) == (0x10000000u | (0x01u << 20) | (0x260u << 4) | (1u << 16)));
    CHECK(audio.update_sample_rate(s, 0) == DisplayStatus::Ok && (rig.mmio.peek(0x65100) & 0x10000000u) == 0);
    // Disable: AUD_CFG, valid off, two vblanks, presence off.
    const uint64_t t = rig.time.now_us() / kFrameUs;
    CHECK(audio.disable(s) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x65100) == ((0x01u << 20 | 0x260u << 4 | 1u << 16) & ~0x2FF0FFF0u) + 0x10000000u);
    CHECK(rig.mmio.peek(0x650C0) == 0 && rig.time.now_us() / kFrameUs == t + 2);
  }
  {  // DisplayPort on transcoder A: hardware Maud/Naud, M/CTS left alone, no ELD written.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    model_frames(rig, 0);
    rig.mmio.poke(0x65000, 0x1FFFFFF0u);
    rig.mmio.poke(0x65028, 0x00300000u);
    IntelDisplayLegacyAudio audio(rig.io);
    AudioEnable s;
    s.sink = AudioSink::DisplayPort;
    CHECK(audio.enable(s) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x65000) == 0x20000000u && rig.mmio.peek(0x65028) == 0x00300000u && rig.mmio.peek(0x650C0) == 0x4u);
    CHECK(rig.mmio.writes_to(0x65050).empty());
    CHECK(audio.update_sample_rate(s, 48000) == DisplayStatus::InvalidArgument);
    CHECK(audio.disable(s) == DisplayStatus::Ok && rig.mmio.peek(0x65000) == 0x30000000u && rig.mmio.peek(0x650C0) == 0);
  }
  {  // Refusals: the eDP transcoder, an ELD past the buffer, no vblank (presence detect withdrawn).
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    rig.mmio.poke(0x650B4, 0x00000800u);   // 2 dwords
    IntelDisplayLegacyAudio audio(rig.io);
    AudioEnable s;
    s.pixel_clock_khz = 148500;
    s.transcoder = kTranscoderEdp;
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument && audio.read_eld(3, ByteView(), nullptr) == DisplayStatus::InvalidArgument);
    s.transcoder = 0;
    s.eld = ConstByteView(kEld, sizeof(kEld));
    CHECK(audio.enable(s) == DisplayStatus::InvalidArgument && rig.mmio.write_count() == 0);
    s.eld = ConstByteView();
    CHECK(audio.enable(s) == DisplayStatus::Timeout && rig.mmio.peek(0x650C0) == 0);
    Rig snb(Platform::SandyBridge, Pch::CougarPoint);
    IntelDisplayLegacyAudio other(snb.io);
    CHECK(other.update_sample_rate(s, 48000) == DisplayStatus::WrongPlatform && other.read_eld(0, ByteView(), nullptr) == DisplayStatus::WrongPlatform);
  }
}

int main() {
  test_tables();
  test_config_values();
  test_g4x();
  test_pch_and_vlv();
  test_haswell();
  if (g_failed != 0) {
    printf("IntelDisplayLegacyAudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyAudioTest: all passed\n");
  return 0;
}
