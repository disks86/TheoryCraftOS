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

// The HDMI audio block of RS600/RS690/RS740 (AMD/R300/AmdR300Audio) against docs/Hardware/AMD/R300.md 7.2 step 12 and 7.7 and the
// DCE2 HDMI block of R600R700.md 12.3, on a register model: the source decode for every size code, rate field and channel count, the
// audio infoframe and its checksum, the whole mode set register by register with and without audio on RS690 and RS600, both CRTCs'
// DTOs, an encoder change, the format-change update, the interrupt bits of HDMI0_AUDIO_PACKET_CONTROL kept across the audio block's
// writes (and the other way round), the IRQ reference, disable, shutdown and init again, every refusal with nothing written, and
// four threads on one block.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace a = hardware::amd_r300::audio_reg;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kRs690 = 0x791E, kRs600 = 0x7941, kRs740 = 0x796C, kR300 = 0x4144, kR520 = 0x7100, kRv515 = 0x7140;

class NoEvents final : public amd_radeon::IAmdRadeonIrqEvents {
 public:
  void hotplug(uint32_t) override {}
  void dp_short_pulse(uint32_t) override {}
  void audio_format(uint32_t) override {}
  void thermal() override {}
};

// 2 channels, 16 bits, 48 kHz; status bits 0x04, category 0x82.
constexpr uint32_t kSourceStereo = (1u << 4) | 1u, kStatusStereo = 0x8204;

struct Rig {
  explicit Rig(uint16_t id) : chip(make(id)), model("mmio", 0x10000), access(model, chip, time), irq(access), common(irq, events),
                              audio(access, irq) {
    model.poke(a::kAudioRateBpsChannel, kSourceStereo);
    model.poke(a::kAudioStatusBits, kStatusStereo);
    irq.capture_controls();
    audio.connect(&common);
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Irq irq;
  NoEvents events;
  amd_radeon::AmdRadeonIrq common;
  AmdR300Audio audio;
};

HdmiOutput output_720p(AvivoEncoder encoder, uint32_t crtc, bool audio) {
  HdmiOutput out;
  out.encoder = encoder;
  out.crtc = crtc;
  out.mode.clock_khz = 74250;
  out.mode.hdisplay = 1280;
  out.mode.vdisplay = 720;
  out.mode.htotal = 1650;
  out.mode.vtotal = 750;
  out.audio = audio;
  return out;
}

uint32_t afmt_count(Rig& rig) { return rig.common.count(amd_radeon::irq_afmt(0)); }

void test_decode() {
  AudioSource s;
  const uint32_t bits[5] = {8, 16, 20, 24, 32};
  for (uint32_t code = 0; code < 16; ++code) {
    AudioSource out;
    out.channels = 99;
    const bool ok = decode_audio_source(code << 4, 0, &out);
    CHECK(ok == (code < 5));
    if (ok) CHECK(out.bits_per_sample == bits[code]);
    if (!ok) CHECK(out.channels == 99);
  }
  for (uint32_t ch = 0; ch < 8; ++ch) {
    CHECK(decode_audio_source(ch, 0, &s));
    CHECK(s.channels == ch + 1);
  }
  // 48 kHz base by default, 44.1 kHz with bit 14; multiplier bits 13:11, divider bits 10:8.
  CHECK(decode_audio_source(0, 0, &s) && s.rate_hz == 48000);
  CHECK(decode_audio_source(1u << 14, 0, &s) && s.rate_hz == 44100);
  CHECK(decode_audio_source(1u << 11, 0, &s) && s.rate_hz == 96000);
  CHECK(decode_audio_source(3u << 11, 0, &s) && s.rate_hz == 192000);
  CHECK(decode_audio_source((1u << 14) | (1u << 11), 0, &s) && s.rate_hz == 88200);
  CHECK(decode_audio_source(1u << 8, 0, &s) && s.rate_hz == 24000);
  CHECK(decode_audio_source((1u << 14) | (3u << 8), 0, &s) && s.rate_hz == 11025);
  CHECK(decode_audio_source(0, 0xABCD, &s) && s.status_bits == 0xCD && s.category == 0xAB);
  CHECK(decode_audio_source(0, 0xFFFF0000u, &s) && s.status_bits == 0 && s.category == 0);
}

void test_infoframe() {
  const uint8_t ca[8] = {0x00, 0x00, 0x01, 0x03, 0x07, 0x0B, 0x0F, 0x13};
  for (uint32_t ch = 1; ch <= 8; ++ch) {
    CHECK(speaker_allocation(ch) == ca[ch - 1]);
    AudioSource s;
    s.channels = ch;
    uint8_t frame[kAudioInfoframeBytes + 2];
    for (uint8_t& b : frame) b = 0xEE;
    CHECK(audio_infoframe(s, ByteView(frame)));
    CHECK(frame[0] == 0x84 && frame[1] == 1 && frame[2] == 10);
    CHECK(frame[4] == ch - 1 && frame[5] == 0 && frame[6] == 0 && frame[7] == ca[ch - 1]);
    for (uint32_t i = 8; i < kAudioInfoframeBytes; ++i) CHECK(frame[i] == 0);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < kAudioInfoframeBytes; ++i) sum += frame[i];
    CHECK((sum & 0xFF) == 0);
    CHECK(frame[kAudioInfoframeBytes] == 0xEE && frame[kAudioInfoframeBytes + 1] == 0xEE);   // past the frame untouched
  }
  CHECK(speaker_allocation(0) == 0 && speaker_allocation(9) == 0);
  AudioSource s;
  s.channels = 2;
  uint8_t small[kAudioInfoframeBytes - 1] = {};
  CHECK(!audio_infoframe(s, ByteView(small)));
  uint8_t frame[kAudioInfoframeBytes] = {};
  s.channels = 0;
  CHECK(!audio_infoframe(s, ByteView(frame)));
  s.channels = 9;
  CHECK(!audio_infoframe(s, ByteView(frame)));
  CHECK(!audio_infoframe(s, ByteView()));
}

void test_encoder_tables() {
  CHECK(hdmi_stream_code(AvivoEncoder::Tmdsa) == 0 && hdmi_stream_code(AvivoEncoder::Lvtma) == 1);
  CHECK(hdmi_stream_code(AvivoEncoder::Dvoa) == 2 && hdmi_stream_code(AvivoEncoder::Ddia) == 3);
  CHECK(encoder_control_register(AvivoEncoder::Tmdsa) == 0x7880 && encoder_control_register(AvivoEncoder::Lvtma) == 0x7A80);
  CHECK(encoder_control_register(AvivoEncoder::Ddia) == 0x7200 && encoder_control_register(AvivoEncoder::Dvoa) == 0);
}

// The writes of a mode set as the document orders them, built independently of the class.
std::vector<W> expected_mode_set(const HdmiOutput& out, uint32_t gc, uint32_t encoder_cntl, uint32_t packet_shadow, uint32_t cs0,
                                 uint32_t cs1, uint32_t codec) {
  std::vector<W> w;
  w.push_back({a::kHdmi0Gc, gc | 1u});
  const uint32_t clock = out.mode.clock_khz;
  if (out.audio) {
    w.push_back({out.crtc ? 0x0524u : 0x0514u, 2400000});
    w.push_back({out.crtc ? 0x0528u : 0x0518u, clock * 100});
    w.push_back({0x0534, out.crtc});
  }
  w.push_back({0x7410, 0x31});   // NULL_SEND | GC_SEND | GC_CONT
  if (out.audio) {
    const amd_radeon::AudioAcr acr = amd_radeon::audio_acr(clock);
    for (uint32_t i = 0; i < 3; ++i) {
      w.push_back({0x74AC + i * 8, acr.cts[i] << 12});
      w.push_back({0x74B0 + i * 8, acr.n[i]});
    }
    w.push_back({0x74DC, (1u << 8) | (1u << 12)});
    w.push_back({0x7408, (packet_shadow & (3u << 28)) | 1u | (1u << 4) | (3u << 16) | (1u << 26)});
    w.push_back({0x74D4, (cs0 & ~0xF0FFFFu) | (kStatusStereo & 0xFF) | ((kStatusStereo >> 8) & 0xFF) << 8 | 1u << 20});
    w.push_back({0x74D8, (cs1 & ~0xF00000u) | 2u << 20});
    // Audio infoframe of 2 channels: PB1 = 1, CA 0; checksum 0x100 - (0x84 + 1 + 10 + 1) = 0x70.
    w.push_back({0x74CC, 0x70u | 1u << 8});
    w.push_back({0x74D0, 0});
  } else {
    w.push_back({0x74DC, 0});
    w.push_back({0x7408, packet_shadow & (3u << 28)});
  }
  uint8_t avi[Hdmi::kAviBytes] = {};
  Hdmi::avi_infoframe(out.mode, ByteView(avi));
  auto pack = [&](uint32_t at) {
    return uint32_t{avi[at]} | uint32_t{avi[at + 1]} << 8 | uint32_t{avi[at + 2]} << 16 | uint32_t{avi[at + 3]} << 24;
  };
  w.push_back({0x7454, pack(3)});
  w.push_back({0x7458, pack(7)});
  w.push_back({0x745C, pack(11)});
  w.push_back({0x7460, uint32_t{avi[15]} | uint32_t{avi[16]} << 8 | 2u << 24});
  w.push_back({0x7418, out.audio ? 0x202u : 0x2u});
  w.push_back({0x7414, out.audio ? 0x33u : 0x3u});
  w.push_back({0x741C, 0});
  w.push_back({0x7400, (1u << 8) | 1u | hdmi_stream_code(out.encoder) << 2});
  w.push_back({encoder_control_register(out.encoder), encoder_cntl | 4u});
  w.push_back({0x7300, out.audio ? (codec | 0x8F000000u) : (codec & ~0x8F000000u)});
  w.push_back({a::kHdmi0Gc, gc & ~1u});
  return w;
}

void test_mode_set_with_audio() {
  for (uint16_t id : {kRs690, kRs600, kRs740}) {
    for (uint32_t crtc = 0; crtc < 2; ++crtc) {
      Rig rig(id);
      CHECK(rig.audio.present());
      rig.model.poke(a::kAzHotPlugControl, 0x8F000011u);   // left on by the firmware
      CHECK(rig.audio.init() == AudioStatus::Ok);
      CHECK(rig.model.peek(a::kAzHotPlugControl) == 0x11);   // codec off, other bits kept
      rig.model.poke(a::kHdmi0Gc, 0x10);
      rig.model.poke(a::kTmdsaCntl, 0x1);
      rig.model.poke(a::kHdmi0_60958_0, 0x0F000000u | 0xFFFF);   // sampling-frequency field kept, status replaced
      rig.model.poke(a::kHdmi0_60958_1, 0x2);
      rig.model.clear_log();
      const HdmiOutput out = output_720p(AvivoEncoder::Tmdsa, crtc, true);
      CHECK(rig.audio.mode_set(out) == AudioStatus::Ok);
      CHECK(rig.model.wrote_exactly(expected_mode_set(out, 0x10, 0x1, 0, 0x0F00FFFFu, 0x2, 0x11)));
      CHECK(rig.model.peek(a::kHdmi0Gc) == 0x10);
      CHECK(rig.audio.active() && rig.audio.carrying_audio() && rig.audio.holds_irq_reference());
      CHECK(afmt_count(rig) == 1);
      CHECK(rig.audio.source().channels == 2 && rig.audio.source().bits_per_sample == 16 && rig.audio.source().rate_hz == 48000);
      CHECK(rig.model.violations().empty());
      // A second mode set keeps the one reference.
      CHECK(rig.audio.mode_set(out) == AudioStatus::Ok);
      CHECK(afmt_count(rig) == 1);
    }
  }
}

void test_mode_set_without_audio() {
  Rig rig(kRs690);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  rig.model.poke(a::kDdiaCntl, 0x100);
  rig.model.poke(a::kAzHotPlugControl, 0x8F000000u);
  rig.model.clear_log();
  const HdmiOutput out = output_720p(AvivoEncoder::Ddia, 0, false);
  CHECK(rig.audio.mode_set(out) == AudioStatus::Ok);
  CHECK(rig.model.wrote_exactly(expected_mode_set(out, 0, 0x100, 0, 0, 0, 0x8F000000u)));
  CHECK(rig.model.writes_to(0x0514).empty() && rig.model.writes_to(0x74AC).empty() && rig.model.writes_to(0x74CC).empty());
  CHECK(rig.audio.active() && !rig.audio.carrying_audio() && !rig.audio.holds_irq_reference());
  CHECK(afmt_count(rig) == 0);
  // Audio then none: the reference goes again.
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Ddia, 0, true)) == AudioStatus::Ok);
  CHECK(afmt_count(rig) == 1);
  CHECK(rig.audio.mode_set(out) == AudioStatus::Ok);
  CHECK(afmt_count(rig) == 0 && !rig.audio.holds_irq_reference());
}

void test_encoder_change() {
  Rig rig(kRs690);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::Ok);
  CHECK((rig.model.peek(a::kTmdsaCntl) & 4) != 0);
  rig.model.clear_log();
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Lvtma, 1, true)) == AudioStatus::Ok);
  CHECK((rig.model.peek(a::kTmdsaCntl) & 4) == 0 && (rig.model.peek(a::kLvtmaCntl) & 4) != 0);
  CHECK(rig.model.wrote_in_order({{a::kTmdsaCntl, 0}, {a::kHdmi0Control, 0x105}, {a::kLvtmaCntl, 4}}));
  // The same encoder again does not touch the other one.
  rig.model.clear_log();
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Lvtma, 1, true)) == AudioStatus::Ok);
  CHECK(rig.model.writes_to(a::kTmdsaCntl).empty());
}

void test_interrupt_bits_kept() {
  Rig rig(kRs690);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  // The format-change interrupt enabled by the IRQ layer, then the audio block writes the same register.
  rig.irq.set_enables(amd_radeon::irq_bit(amd_radeon::irq_afmt(0)));
  CHECK((rig.model.peek(a::kHdmi0AudioPacketControl) & (1u << 28)) != 0);
  rig.model.clear_log();
  const HdmiOutput out = output_720p(AvivoEncoder::Tmdsa, 0, true);
  CHECK(rig.audio.mode_set(out) == AudioStatus::Ok);
  CHECK(rig.model.wrote_exactly(expected_mode_set(out, 0, 0, 1u << 28, 0, 0, 0)));
  const uint32_t fields = 1u | (1u << 4) | (3u << 16) | (1u << 26);
  CHECK(rig.model.peek(a::kHdmi0AudioPacketControl) == (fields | 1u << 28));
  // And the other way round: the IRQ layer turning the enable off keeps the audio fields.
  rig.irq.set_enables(0);
  CHECK(rig.model.peek(a::kHdmi0AudioPacketControl) == fields);
  CHECK(rig.irq.hdmi_packet_control_shadow() == fields);
  // The audio block can never set the enable or the acknowledge itself.
  CHECK(rig.irq.update_hdmi_packet_control(~0u, ~0u));
  CHECK((rig.model.peek(a::kHdmi0AudioPacketControl) & (3u << 28)) == 0);
  // A chip without the block: nothing written.
  Rig other(kRv515);
  other.model.clear_log();
  CHECK(!other.irq.update_hdmi_packet_control(1, 1));
  CHECK(other.model.write_count() == 0);
}

void test_format_change() {
  Rig rig(kRs600);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  CHECK(rig.audio.format_changed() == AudioStatus::NotActive);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, false)) == AudioStatus::Ok);
  CHECK(rig.audio.format_changed() == AudioStatus::NotActive);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::Ok);
  // 6 channels, 24 bits, 44.1 kHz * 2; status 0x01, category 0x10.
  rig.model.poke(a::kAudioRateBpsChannel, (1u << 14) | (1u << 11) | (3u << 4) | 5u);
  rig.model.poke(a::kAudioStatusBits, 0x1001);
  rig.model.clear_log();
  CHECK(rig.audio.format_changed() == AudioStatus::Ok);
  const uint32_t pb1 = 5, ca = 0x0B, sum = 0x84 + 1 + 10 + pb1 + ca;
  const uint32_t fields = 1u | (1u << 4) | (3u << 16) | (1u << 26);
  CHECK(rig.model.wrote_exactly({{0x74D4, 0x01u | 0x10u << 8 | 1u << 20},
                                 {0x74D8, 2u << 20},
                                 {0x74CC, ((0x100 - (sum & 0xFF)) & 0xFF) | pb1 << 8},
                                 {0x74D0, ca},
                                 {0x7408, fields}}));
  CHECK(rig.audio.source().channels == 6 && rig.audio.source().bits_per_sample == 24 && rig.audio.source().rate_hz == 88200);
  CHECK(rig.audio.format_changes() == 1);
  // A size code the block does not define: nothing written, the old format kept.
  rig.model.poke(a::kAudioRateBpsChannel, 7u << 4);
  rig.model.clear_log();
  CHECK(rig.audio.format_changed() == AudioStatus::BadSource);
  CHECK(rig.model.write_count() == 0);
  CHECK(rig.audio.source().channels == 6 && rig.audio.format_changes() == 1);
}

void test_disable_shutdown_init() {
  Rig rig(kRs690);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Lvtma, 0, true)) == AudioStatus::Ok);
  rig.model.poke_bits(a::kHdmi0Control, 1u << 9);   // the error mask, kept
  rig.model.clear_log();
  CHECK(rig.audio.disable() == AudioStatus::Ok);
  CHECK(rig.model.wrote_exactly({{0x7408, 0},
                                 {0x7414, 0},
                                 {0x7400, (1u << 9) | (1u << 8) | (1u << 2)},
                                 {0x7A80, 0},
                                 {0x7300, 0}}));
  CHECK(!rig.audio.active() && !rig.audio.holds_irq_reference() && afmt_count(rig) == 0);
  // Disable again: only the codec (already off) is written; still Ok.
  rig.model.clear_log();
  CHECK(rig.audio.disable() == AudioStatus::Ok);
  CHECK(rig.model.wrote_exactly({{0x7300, 0}}));
  // Shutdown with audio on, then everything refused until init.
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 1, true)) == AudioStatus::Ok);
  CHECK(afmt_count(rig) == 1);
  rig.audio.shutdown();
  CHECK(!rig.audio.started() && !rig.audio.active() && afmt_count(rig) == 0);
  CHECK((rig.model.peek(a::kTmdsaCntl) & 4) == 0 && (rig.model.peek(a::kHdmi0Control) & 1) == 0);
  rig.model.clear_log();
  rig.audio.shutdown();   // twice: nothing
  CHECK(rig.model.write_count() == 0);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::NotStarted);
  CHECK(rig.audio.disable() == AudioStatus::NotStarted);
  CHECK(rig.audio.format_changed() == AudioStatus::NotStarted);
  CHECK(rig.model.write_count() == 0);
  // init after a recovery that skipped shutdown drops the reference left over.
  CHECK(rig.audio.init() == AudioStatus::Ok);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::Ok);
  CHECK(afmt_count(rig) == 1);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  CHECK(afmt_count(rig) == 0 && !rig.audio.holds_irq_reference() && !rig.audio.active());
}

void test_refusals() {
  for (uint16_t id : {kR300, kR520, kRv515}) {
    Rig rig(id);
    CHECK(!rig.audio.present());
    rig.model.clear_log();
    CHECK(rig.audio.init() == AudioStatus::NoHdmiBlock);
    CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::NoHdmiBlock);
    CHECK(rig.audio.disable() == AudioStatus::NoHdmiBlock);
    CHECK(rig.audio.format_changed() == AudioStatus::NoHdmiBlock);
    rig.audio.shutdown();
    CHECK(rig.model.write_count() == 0);
  }
  Rig rig(kRs690);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::NotStarted);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  rig.model.clear_log();
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Dvoa, 0, true)) == AudioStatus::BadEncoder);
  CHECK(rig.audio.mode_set(output_720p(static_cast<AvivoEncoder>(7), 0, true)) == AudioStatus::BadEncoder);
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 2, true)) == AudioStatus::BadCrtc);
  HdmiOutput out = output_720p(AvivoEncoder::Tmdsa, 0, true);
  out.mode.clock_khz = 0;
  CHECK(rig.audio.mode_set(out) == AudioStatus::BadClock);
  out.mode.clock_khz = AmdR300Audio::kMaxClockKhz + 1;
  CHECK(rig.audio.mode_set(out) == AudioStatus::BadClock);
  out = output_720p(AvivoEncoder::Tmdsa, 0, true);
  out.mode.hdisplay = 0;
  CHECK(rig.audio.mode_set(out) == AudioStatus::BadMode);
  out = output_720p(AvivoEncoder::Tmdsa, 0, true);
  out.mode.vdisplay = 0;
  CHECK(rig.audio.mode_set(out) == AudioStatus::BadMode);
  for (uint32_t code = 5; code < 16; ++code) {
    rig.model.poke(a::kAudioRateBpsChannel, code << 4);
    CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, true)) == AudioStatus::BadSource);
  }
  CHECK(rig.model.write_count() == 0);
  CHECK(!rig.audio.active() && afmt_count(rig) == 0);
  // Without audio the source is not read, so a bad one does not matter.
  CHECK(rig.audio.mode_set(output_720p(AvivoEncoder::Tmdsa, 0, false)) == AudioStatus::Ok);
  // The highest clock is accepted.
  rig.model.poke(a::kAudioRateBpsChannel, kSourceStereo);
  out = output_720p(AvivoEncoder::Tmdsa, 0, true);
  out.mode.clock_khz = AmdR300Audio::kMaxClockKhz;
  CHECK(rig.audio.mode_set(out) == AudioStatus::Ok);
  CHECK(rig.model.peek(0x0518) == AmdR300Audio::kMaxClockKhz * 100);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(AudioStatus::NotActive); ++s) {
    CHECK(audio_status_name(static_cast<AudioStatus>(s))[0] != '\0');
  }
}

void test_threads() {
  Rig rig(kRs690);
  CHECK(rig.audio.init() == AudioStatus::Ok);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, t] {
      for (uint32_t i = 0; i < 300; ++i) {
        const AvivoEncoder enc = (i + t) % 3 == 0 ? AvivoEncoder::Tmdsa : (i + t) % 3 == 1 ? AvivoEncoder::Lvtma : AvivoEncoder::Ddia;
        switch ((i * 7 + t) % 4) {
          case 0: CHECK(rig.audio.mode_set(output_720p(enc, t & 1, true)) == AudioStatus::Ok); break;
          case 1: CHECK(rig.audio.mode_set(output_720p(enc, t & 1, false)) == AudioStatus::Ok); break;
          case 2: {
            const AudioStatus s = rig.audio.format_changed();
            CHECK(s == AudioStatus::Ok || s == AudioStatus::NotActive);
            break;
          }
          default: CHECK(rig.audio.disable() == AudioStatus::Ok); break;
        }
        if (i % 16 == 0) rig.irq.set_enables(i % 32 == 0 ? amd_radeon::irq_bit(amd_radeon::irq_afmt(0)) : 0);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(afmt_count(rig) == (rig.audio.holds_irq_reference() ? 1u : 0u));
  CHECK(rig.audio.holds_irq_reference() == rig.audio.carrying_audio());
  // The register and the shadow agree, and at most one encoder carries the HDMI bit.
  CHECK((rig.model.peek(a::kHdmi0AudioPacketControl) & ~(1u << 29)) == rig.irq.hdmi_packet_control_shadow());
  const uint32_t hdmi_bits = ((rig.model.peek(a::kTmdsaCntl) >> 2) & 1) + ((rig.model.peek(a::kLvtmaCntl) >> 2) & 1) +
                             ((rig.model.peek(a::kDdiaCntl) >> 2) & 1);
  CHECK(hdmi_bits == (rig.audio.active() ? 1u : 0u));
  rig.audio.shutdown();
  CHECK(afmt_count(rig) == 0);
}

}  // namespace

int main() {
  test_decode();
  test_infoframe();
  test_encoder_tables();
  test_mode_set_with_audio();
  test_mode_set_without_audio();
  test_encoder_change();
  test_interrupt_bits_kept();
  test_format_change();
  test_disable_shutdown_init();
  test_refusals();
  test_threads();
  if (g_failed != 0) {
    printf("AmdR300AudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300AudioTest: passed\n");
  return 0;
}
