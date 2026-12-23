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

// Section 12.3 of docs/Hardware/AMD/R600R700.md: the audio source decode (every sample-size code, both base rates, multipliers and
// dividers), the IEC 60958 status word, the audio infoframe and its checksum, the codec enable, the full HDMI mode set with audio on
// DCE2 (RV670) and DCE3.0 (RV635, RV770: the second block at 0x7800 and the DCE3 ACR control register) against a register model,
// the mode set without audio, the block enable with every DCE2 stream and the DCE3 form, the format-change update, the interrupt
// references, stop, every refusal (with no write), DCE3.2 through RadeonKmsCore's AmdRadeonAudio, and several threads.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kAz = 0x7300, kRate = 0x73C0, kStatusBits = 0x73D8;
constexpr uint32_t kDto0Phase = 0x514, kDto0Module = 0x518, kDto1Phase = 0x524, kDto1Module = 0x528, kDtoSelect = 0x534;
constexpr uint32_t kTmdsa = 0x7880, kLvtma = 0x7A80, kDdia = 0x7200;
// Offsets within an HDMI block.
constexpr uint32_t kControl = 0x00, kPacket = 0x08, kAcrDce3 = 0x0C, kVbi = 0x10, kInfo0 = 0x14, kInfo1 = 0x18, kGeneric = 0x1C,
                   kGc = 0x28, kAvi0 = 0x54, kAcr32 = 0xAC, kAudioInfo0 = 0xCC, kAudioInfo1 = 0xD0, kCs0 = 0xD4, kCs1 = 0xD8,
                   kAcrDce2 = 0xDC;
constexpr uint32_t kCodecBits = 1u << 31 | 0xFu << 24;

// A packed AVI infoframe: type, version, length, checksum, PB1..PB13 (distinct bytes so the packing shows).
struct Avi {
  uint8_t bytes[17] = {0x82, 0x02, 0x0D, 0xA0, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D};
  ConstByteView view() const { return ConstByteView(bytes, sizeof(bytes)); }
};

class FakeIrqHardware final : public amd_radeon::IAmdRadeonIrqHardware {
 public:
  void set_enables(uint64_t enabled) override { enabled_ = enabled; }
  void clear_all() override { enabled_ = 0; }
  uint64_t enabled() const { return enabled_; }

 private:
  uint64_t enabled_ = 0;
};
class NoEvents final : public amd_radeon::IAmdRadeonIrqEvents {
 public:
  void hotplug(uint32_t) override {}
  void dp_short_pulse(uint32_t) override {}
  void audio_format(uint32_t) override {}
  void thermal() override {}
};

struct Board {
  explicit Board(Family family, uint16_t id) : chip(AmdR600Chip::for_tests(family, id)), mmio(bar, chip, time) {}
  RegisterModel bar{"bar2", 0x10000};
  FakeDriverTime time;
  AmdR600Chip chip;
  AmdR600Mmio mmio;
};

void test_decode() {
  // 2 channels, 16 bits, 44.1 kHz x2 / 1 = 88.2 kHz.
  AmdR600AudioSource s = decode_audio_source(0x1 | 0x1 << 4 | 1u << 14 | 1u << 11, 0x1234);
  CHECK(s.channels == 2 && s.bits_per_sample == 16 && s.rate_hz == 88200 && s.status_bits == 0x34 && s.category_code == 0x12);
  // 8 channels, 24 bits, 48 kHz x4 / 2 = 96 kHz.
  s = decode_audio_source(0x7 | 0x3 << 4 | 3u << 11 | 1u << 8, 0);
  CHECK(s.channels == 8 && s.bits_per_sample == 24 && s.rate_hz == 96000);
  // 48 kHz / 3 = 16 kHz; 44.1 kHz / 2 = 22.05 kHz.
  CHECK(decode_audio_source(2u << 8, 0).rate_hz == 16000);
  CHECK(decode_audio_source(1u << 14 | 1u << 8, 0).rate_hz == 22050);
  // 8 x 44.1 kHz / 1.
  CHECK(decode_audio_source(1u << 14 | 7u << 11, 0).rate_hz == 352800);
  static constexpr uint32_t kSizes[] = {8, 16, 20, 24, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  for (uint32_t code = 0; code < 16; ++code) CHECK(decode_audio_source(code << 4, 0).bits_per_sample == kSizes[code]);
  CHECK(decode_audio_source(0, 0).channels == 1);
}

void test_status_word() {
  using namespace audio_status_bit;
  AmdR600AudioSource s;
  CHECK(iec60958_status_word(s) == 0);
  s.status_bits = kProfessional | kNonAudio | kCopyright | kEmphasis | kLevel | kDigitalEnable | kValidity;
  s.category_code = 0x05;
  CHECK(iec60958_status_word(s) == (1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 0x85u << 8));
  s.status_bits = kCopyright;
  s.category_code = 0xFF;   // bit 7 of the code is not the level: only kLevel sets it
  CHECK(iec60958_status_word(s) == (1u << 2 | 0x7Fu << 8));
}

void test_infoframe() {
  uint8_t frame[16];
  for (uint32_t channels = 1; channels <= 8; ++channels) {
    for (uint8_t& b : frame) b = 0xEE;
    CHECK(audio_infoframe(channels, ByteView(frame, sizeof(frame))));
    CHECK(frame[0] == 0x84 && frame[1] == 1 && frame[2] == 10 && frame[4] == channels - 1);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < kAudioInfoframeBytes; ++i) sum += frame[i];
    CHECK((sum & 0xFF) == 0);
    for (uint32_t i = 5; i < kAudioInfoframeBytes; ++i) CHECK(frame[i] == 0);
    CHECK(frame[14] == 0xEE && frame[15] == 0xEE);   // beyond the frame: left alone
  }
  CHECK(audio_infoframe(2, ByteView(frame, 14)));
  CHECK(!audio_infoframe(0, ByteView(frame, sizeof(frame))));
  CHECK(!audio_infoframe(9, ByteView(frame, sizeof(frame))));
  CHECK(!audio_infoframe(2, ByteView(frame, 13)));
}

// The whole HDMI mode set with audio on block `block` of a chip, checked register by register.
void check_mode_set(Family family, uint16_t id, uint32_t block, uint32_t base, bool dce2) {
  Board b(family, id);
  b.bar.poke(kAz, 1u << 4);                         // a jack-detect bit that must stay
  b.bar.poke(kRate, 0x1 | 0x1 << 4);                // 2 channels, 16 bits, 48 kHz
  b.bar.poke(kStatusBits, 0x02u << 8 | audio_status_bit::kCopyright);
  b.bar.poke(base + kPacket, 1u << 28 | 1u << 12);  // the format-change enable stays; test mode is turned off
  b.bar.poke(base + kInfo0, 1u << 6);               // the codec as the audio infoframe source: cleared
  b.bar.poke(base + kGeneric, 0xFFFFFFFFu);
  b.bar.poke(base + kCs0, 0xFFFFFFFFu);
  AmdR600Audio audio(b.mmio);
  CHECK(!audio.core_engine());
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(kAz) == 1u << 4);                // starts disabled
  CHECK(audio.detect(block, true) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(kAz) == (1u << 4 | kCodecBits));

  Avi avi;
  AmdR600AudioMode mode;
  mode.block = block;
  mode.crtc = block;
  mode.clock_khz = 74250;
  mode.sink_audio = true;
  mode.avi = avi.view();
  b.bar.clear_log();
  CHECK(audio.mode_set(mode) == AmdR600AudioStatus::Ok);

  // DTO of the CRTC: 24 MHz and the pixel clock in 10 Hz units.
  CHECK(b.bar.peek(block ? kDto1Phase : kDto0Phase) == 2400000);
  CHECK(b.bar.peek(block ? kDto1Module : kDto0Module) == 7425000);
  CHECK(b.bar.peek(kDtoSelect) == block);
  CHECK(b.bar.peek(base + kVbi) == (1u | 1u << 4 | 1u << 5));
  const uint32_t acr = base + (dce2 ? kAcrDce2 : kAcrDce3);
  CHECK((b.bar.peek(acr) & (1u << 8 | 1u << 12)) == (1u << 8 | 1u << 12));
  // 74.25 MHz: 32 kHz N 4096 CTS 74250, 44.1 kHz N 6272 CTS 82500, 48 kHz N 6144 CTS 74250.
  CHECK(b.bar.peek(base + kAcr32) == 74250u << 12 && b.bar.peek(base + kAcr32 + 4) == 4096);
  CHECK(b.bar.peek(base + kAcr32 + 8) == 82500u << 12 && b.bar.peek(base + kAcr32 + 12) == 6272);
  CHECK(b.bar.peek(base + kAcr32 + 16) == 74250u << 12 && b.bar.peek(base + kAcr32 + 20) == 6144);
  CHECK(b.bar.peek(base + kPacket) == (1u << 0 | 1u << 4 | 3u << 16 | 1u << 26 | 1u << 28));
  CHECK(b.bar.peek(base + kInfo0) == (1u << 0 | 1u << 1 | 1u << 4 | 1u << 5 | 1u << 7));
  CHECK(b.bar.peek(base + kInfo1) == (2u | 2u << 8));
  CHECK(b.bar.peek(base + kGeneric) == ~(0x7u | 0x30u | 0x3Fu << 16 | 0x3Fu << 24));
  CHECK(b.bar.peek(base + kAvi0) == 0x131211A0u);
  CHECK(b.bar.peek(base + kAvi0 + 4) == 0x17161514u);
  CHECK(b.bar.peek(base + kAvi0 + 8) == 0x1B1A1918u);
  CHECK(b.bar.peek(base + kAvi0 + 12) == (0x1Du << 8 | 0x1Cu | 0x02u << 24));
  // Audio infoframe for 2 channels: PB0 checksum, PB1 = 1.
  const uint32_t checksum = (0x100 - ((0x84 + 1 + 10 + 1) & 0xFF)) & 0xFF;
  CHECK(b.bar.peek(base + kAudioInfo0) == (checksum | 1u << 8));
  CHECK(b.bar.peek(base + kAudioInfo1) == 0);
  // Channel status: copying permitted, category 2, left channel 1, clock accuracy 0; the source number and sampling-frequency fields
  // the driver does not own (and bit 5, which no field covers) stay.
  CHECK(b.bar.peek(base + kCs0) == (1u << 2 | 1u << 5 | 0x02u << 8 | 0xFu << 16 | 1u << 20 | 0xFu << 24 | 0x3u << 30));
  CHECK((b.bar.peek(base + kCs1) >> 20 & 0xF) == 2);
  // AV mute around the update: set first, cleared last.
  const std::vector<uint64_t> gc = b.bar.writes_to(base + kGc);
  CHECK(gc.size() == 2 && gc[0] == 1 && gc[1] == 0);
  const std::vector<RegisterModel::Write> all = b.bar.writes();
  CHECK(!all.empty() && all.front().offset == base + kGc && all.back().offset == base + kGc);
  CHECK(b.bar.violations().empty());
}

void test_mode_set() {
  check_mode_set(Family::RV670, 0x9501, 0, 0x7400, true);
  check_mode_set(Family::RV670, 0x9501, 1, 0x7700, true);
  check_mode_set(Family::R600, 0x9400, 1, 0x7700, true);
  check_mode_set(Family::RV635, 0x9598, 0, 0x7400, false);
  check_mode_set(Family::RV635, 0x9598, 1, 0x7800, false);
  check_mode_set(Family::RS780, 0x9610, 1, 0x7800, false);
  check_mode_set(Family::RV770, 0x9440, 1, 0x7800, false);
}

void test_without_audio() {
  Board b(Family::RV670, 0x9501);
  AmdR600Audio audio(b.mmio);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  Avi avi;
  AmdR600AudioMode mode;
  mode.clock_khz = 148500;
  mode.avi = avi.view();
  b.bar.clear_log();
  CHECK(audio.mode_set(mode) == AmdR600AudioStatus::Ok);
  for (const RegisterModel::Write& w : b.bar.writes()) {
    const bool avi_reg = w.offset >= 0x7454 && w.offset <= 0x7460;
    CHECK(avi_reg || w.offset == 0x7400 + kInfo0 || w.offset == 0x7400 + kInfo1);
  }
  CHECK(b.bar.peek(0x7454) == 0x131211A0u && b.bar.peek(kDto0Module) == 0 && b.bar.peek(0x7400 + kGc) == 0);
  CHECK(b.bar.peek(kAz) == 0);
}

void test_enable() {
  Board b(Family::RV670, 0x9501);
  b.bar.poke(kTmdsa, 0x11);
  AmdR600Audio audio(b.mmio);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(0x7400) == (1u << 8 | 1u));
  CHECK(b.bar.peek(kTmdsa) == (0x11u | 1u << 2));
  CHECK(audio.block_enabled(0));
  CHECK(audio.enable(1, AmdR600HdmiStream::Lvtma, true) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(0x7700) == (1u << 8 | 1u | 1u << 2));
  CHECK(b.bar.peek(kLvtma) == 1u << 2);
  CHECK(audio.enable(1, AmdR600HdmiStream::Ddia, true) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(0x7700) == (1u << 8 | 1u | 3u << 2) && b.bar.peek(kDdia) == 1u << 2);
  b.bar.clear_log();
  CHECK(audio.enable(1, AmdR600HdmiStream::Dvoa, true) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.wrote_exactly({{0x7700, 1u << 8 | 1u | 2u << 2}}));   // DVOA has no HDMI bit of its own
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, false) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(0x7400) == 1u << 8 && b.bar.peek(kTmdsa) == 0x11u);
  CHECK(!audio.block_enabled(0) && audio.block_enabled(1));
  // stop(): the enabled block off, its encoder's bit (DDIA was turned on before DVOA and stays: the last stream of the block is DVOA).
  audio.stop();
  CHECK(b.bar.peek(0x7700) == 1u << 8);
  CHECK(!audio.started() && !audio.block_enabled(1));
  audio.stop();   // twice: nothing

  // DCE3: only HDMI0_ENABLE, the other bits of the control register stay; no encoder register is touched.
  Board d(Family::RV635, 0x9598);
  d.bar.poke(0x7800, 1u << 9);
  AmdR600Audio audio3(d.mmio);
  CHECK(audio3.start() == AmdR600AudioStatus::Ok);
  d.bar.clear_log();
  CHECK(audio3.enable(1, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::Ok);
  CHECK(d.bar.peek(0x7800) == (1u << 9 | 1u));
  CHECK(d.bar.writes_to(kTmdsa).empty());
  CHECK(audio3.enable(1, AmdR600HdmiStream::Tmdsa, false) == AmdR600AudioStatus::Ok);
  CHECK(d.bar.peek(0x7800) == 1u << 9);
}

void test_irq_references() {
  Board b(Family::RV670, 0x9501);
  FakeIrqHardware hw;
  NoEvents events;
  amd_radeon::AmdRadeonIrq irq(hw, events);
  (void)irq.install();
  AmdR600Audio audio(b.mmio);
  CHECK(audio.start(&irq) == AmdR600AudioStatus::Ok);
  const uint64_t bit0 = amd_radeon::irq_bit(amd_radeon::irq_afmt(0)), bit1 = amd_radeon::irq_bit(amd_radeon::irq_afmt(1));
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::Ok);
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::Ok);   // again: one reference
  CHECK(irq.count(amd_radeon::irq_afmt(0)) == 1 && (hw.enabled() & bit0));
  CHECK(audio.enable(1, AmdR600HdmiStream::Lvtma, true) == AmdR600AudioStatus::Ok);
  CHECK(hw.enabled() & bit1);
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, false) == AmdR600AudioStatus::Ok);
  CHECK(irq.count(amd_radeon::irq_afmt(0)) == 0 && !(hw.enabled() & bit0));
  audio.stop();
  CHECK(irq.count(amd_radeon::irq_afmt(1)) == 0 && !(hw.enabled() & bit1));
  irq.uninstall();
}

void test_format_change() {
  Board b(Family::RV670, 0x9501);
  b.bar.poke(kRate, 0x1);
  AmdR600Audio audio(b.mmio);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  CHECK(audio.detect(0, true) == AmdR600AudioStatus::Ok);
  CHECK(audio.detect(1, false) == AmdR600AudioStatus::Ok);
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::Ok);
  CHECK(audio.enable(1, AmdR600HdmiStream::Lvtma, true) == AmdR600AudioStatus::Ok);
  // The source switches to 6 channels, 24 bits, 44.1 kHz, non-audio.
  b.bar.poke(kRate, 0x5 | 0x3 << 4 | 1u << 14);
  b.bar.poke(kStatusBits, audio_status_bit::kNonAudio);
  b.bar.clear_log();
  audio.format_changed(0x3);
  const AmdR600AudioSource s = audio.last_source();
  CHECK(s.channels == 6 && s.bits_per_sample == 24 && s.rate_hz == 44100);
  const uint32_t checksum = (0x100 - ((0x84 + 1 + 10 + 5) & 0xFF)) & 0xFF;
  CHECK(b.bar.peek(0x7400 + kAudioInfo0) == (checksum | 5u << 8));
  CHECK((b.bar.peek(0x7400 + kCs0) & 0xFFFF) == 1u << 1);
  CHECK((b.bar.peek(0x7400 + kInfo0) & (1u << 5 | 1u << 7)) == (1u << 5 | 1u << 7));
  CHECK((b.bar.peek(0x7400) & (1u << 8)) != 0);    // error acknowledged
  // Block 1 has no sink with audio: untouched.
  for (const RegisterModel::Write& w : b.bar.writes()) CHECK(w.offset < 0x7700 || w.offset >= 0x7800);
  // A mask without the block, a disabled block and a stopped unit: nothing.
  b.bar.clear_log();
  audio.format_changed(0x2);
  CHECK(b.bar.write_count() == 0);
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, false) == AmdR600AudioStatus::Ok);
  b.bar.clear_log();
  audio.format_changed(0x1);
  CHECK(b.bar.write_count() == 0);
  audio.stop();
  b.bar.clear_log();
  audio.format_changed(0x3);
  CHECK(b.bar.write_count() == 0);
  // The codec followed the sinks: on with block 0's, off after stop.
  CHECK((b.bar.peek(kAz) & kCodecBits) == 0);
}

void test_codec_follows_sinks() {
  Board b(Family::RV610, 0x94C1);
  AmdR600Audio audio(b.mmio);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  CHECK(audio.detect(0, true) == AmdR600AudioStatus::Ok);
  CHECK(audio.detect(1, true) == AmdR600AudioStatus::Ok);
  CHECK((b.bar.peek(kAz) & kCodecBits) == kCodecBits);
  CHECK(audio.detect(0, false) == AmdR600AudioStatus::Ok);
  CHECK((b.bar.peek(kAz) & kCodecBits) == kCodecBits);   // block 1 still has one
  CHECK(audio.detect(1, false) == AmdR600AudioStatus::Ok);
  CHECK((b.bar.peek(kAz) & kCodecBits) == 0);
  b.bar.clear_log();
  CHECK(audio.detect(1, false) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.write_count() == 0);   // no change: no write
}

void test_refusals() {
  Board b(Family::RV670, 0x9501);
  AmdR600Audio audio(b.mmio);
  Avi avi;
  AmdR600AudioMode mode;
  mode.clock_khz = 74250;
  mode.sink_audio = true;
  mode.avi = avi.view();
  CHECK(audio.mode_set(mode) == AmdR600AudioStatus::NotStarted);
  CHECK(audio.detect(0, true) == AmdR600AudioStatus::NotStarted);
  CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::NotStarted);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  b.bar.clear_log();
  AmdR600AudioMode bad = mode;
  bad.block = 2;
  CHECK(audio.mode_set(bad) == AmdR600AudioStatus::BadBlock);
  bad = mode;
  bad.crtc = 2;
  CHECK(audio.mode_set(bad) == AmdR600AudioStatus::BadCrtc);
  bad = mode;
  bad.clock_khz = 0;
  CHECK(audio.mode_set(bad) == AmdR600AudioStatus::BadClock);
  bad = mode;
  bad.avi = avi.view().first(16);
  CHECK(audio.mode_set(bad) == AmdR600AudioStatus::BadInfoframe);
  Avi wrong;
  wrong.bytes[0] = 0x84;
  bad = mode;
  bad.avi = wrong.view();
  CHECK(audio.mode_set(bad) == AmdR600AudioStatus::BadInfoframe);
  bad = mode;
  bad.dp = true;
  CHECK(audio.mode_set(bad) == AmdR600AudioStatus::NoDpAudio);
  CHECK(audio.detect(2, true) == AmdR600AudioStatus::BadBlock);
  CHECK(audio.enable(2, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::BadBlock);
  CHECK(audio.enable(0, static_cast<AmdR600HdmiStream>(4), true) == AmdR600AudioStatus::BadStream);
  CHECK(b.bar.write_count() == 0);
  static constexpr AmdR600AudioStatus kAll[] = {
      AmdR600AudioStatus::Ok,        AmdR600AudioStatus::BadBlock, AmdR600AudioStatus::BadCrtc,   AmdR600AudioStatus::BadClock,
      AmdR600AudioStatus::BadInfoframe, AmdR600AudioStatus::BadStream, AmdR600AudioStatus::NoDpAudio, AmdR600AudioStatus::NoSink,
      AmdR600AudioStatus::NotStarted, AmdR600AudioStatus::CoreFailed};
  for (AmdR600AudioStatus s : kAll) CHECK(audio_status_name(s)[0] != '\0' && audio_status_name(s)[0] != 'u');
}

// DCE3.2 (RV730, RV710, RV740): the codec, the DTO and the packets through RadeonKmsCore; the audio settings from the source here.
void test_dce32() {
  Board b(Family::RV730, 0x9490);
  b.bar.poke(kRate, 0x7);   // 8 channels
  AmdR600Audio audio(b.mmio);
  CHECK(audio.core_engine());
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  CHECK(audio.detect(1, true) == AmdR600AudioStatus::Ok);
  CHECK((b.bar.peek(kAz) & kCodecBits) == kCodecBits);
  Avi avi;
  AmdR600AudioMode mode;
  mode.block = 1;
  mode.crtc = 1;
  mode.clock_khz = 148500;
  mode.sink_audio = true;
  mode.avi = avi.view();
  CHECK(audio.mode_set(mode) == AmdR600AudioStatus::NoSink);
  EdidAudio::Info sink;
  sink.sad_count = 1;
  sink.sads[0].format = 1;
  sink.sads[0].channels = 7;
  sink.sads[0].freq = 0x7;
  mode.sink = &sink;
  CHECK(audio.mode_set(mode) == AmdR600AudioStatus::Ok);
  CHECK(b.bar.peek(kDto1Module) == 148500);   // RadeonKmsCore's DCE3.2 DTO: the clock in kHz
  CHECK(b.bar.peek(0x7800 + kAcr32 + 16) == 148500u << 12 && b.bar.peek(0x7800 + kAcr32 + 20) == 6144);
  const uint32_t checksum = (0x100 - ((0x84 + 1 + 10 + 7) & 0xFF)) & 0xFF;
  CHECK(b.bar.peek(0x7800 + kAudioInfo0) == (checksum | 7u << 8));
  CHECK(b.bar.peek(0x7800 + kAvi0) == 0x131211A0u);
  // DisplayPort is allowed on DCE3.2.
  mode.dp = true;
  mode.dp_vco_frequency = 270000;
  CHECK(audio.mode_set(mode) == AmdR600AudioStatus::Ok);
  audio.stop();
  CHECK((b.bar.peek(kAz) & kCodecBits) == 0);
}

// Mode sets on both blocks, hot-plug and format changes from four threads: every call completes, the lock keeps the model consistent.
void test_threads() {
  Board b(Family::RV670, 0x9501);
  b.bar.poke(kRate, 0x1);
  AmdR600Audio audio(b.mmio);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  Avi avi;
  std::vector<std::thread> threads;
  int failures = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      const uint32_t block = t & 1;
      for (uint32_t i = 0; i < 200; ++i) {
        AmdR600AudioMode mode;
        mode.block = block;
        mode.crtc = block;
        mode.clock_khz = (i & 1) ? 74250 : 148500;
        mode.sink_audio = true;
        mode.avi = avi.view();
        if (t < 2) {
          if (audio.detect(block, true) != AmdR600AudioStatus::Ok) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
          if (audio.mode_set(mode) != AmdR600AudioStatus::Ok) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        } else {
          if (audio.enable(block, AmdR600HdmiStream::Tmdsa, (i & 1) != 0) != AmdR600AudioStatus::Ok) {
            __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
          }
          audio.format_changed(0x3);
        }
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(failures == 0);
  CHECK((b.bar.peek(kAz) & kCodecBits) == kCodecBits);
  const uint32_t module = static_cast<uint32_t>(b.bar.peek(kDto0Module));
  CHECK(module == 7425000 || module == 14850000);
  audio.stop();
  CHECK(!audio.block_enabled(0) && !audio.block_enabled(1));
}

}  // namespace

int main() {
  test_decode();
  test_status_word();
  test_infoframe();
  test_mode_set();
  test_without_audio();
  test_enable();
  test_irq_references();
  test_format_change();
  test_codec_follows_sinks();
  test_refusals();
  test_dce32();
  test_threads();
  if (g_failed) {
    printf("AmdR600AudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600AudioTest: all passed\n");
  return 0;
}
