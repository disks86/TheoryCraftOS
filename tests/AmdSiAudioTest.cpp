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

// Host test of the audio endpoints of DCE 6 / DCE 8 (docs/Hardware/AMD/SouthernSeaIslands.md section 12.2) against FakeAmdSiGpu with
// an endpoint model written from the document: every endpoint's index/data pair at 0x5E00 + 0x18 * i holding 256 endpoint registers,
// checking that a data access follows its own index write (the same thread, nothing in between), that DCE 6 writes carry
// AZ_ENDPOINT_REG_WRITE_EN and DCE 8 writes do not.
//   - the endpoint and stream counts per chip, the DENTIST divider decoding (every code against the formula), the DP DTO module;
//   - the descriptor, speaker and lip-sync words worked out by hand, also from a real EDID parsed by EdidAudio;
//   - init / shutdown (AUDIO_ENABLED cleared, other bits kept), attach (first connected free endpoint, PORT_CONNECTIVITY 1 skipped, the
//     same endpoint again, none left), detach;
//   - the whole mode set on DCE 6 and DCE 8, HDMI and DisplayPort: AFMT_AUDIO_SRC_SELECT at the encoder's block, the endpoint registers,
//     the DTO source, phase and module (DCE 8 scaled, at 0x05B8 / 0x05BC);
//   - every refusal writing nothing; Hainan; four threads attaching, programming and detaching at once.
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiAudio.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Written from the document: the register numbers and fields of 12.2.
constexpr uint32_t kIndexBase = 0x5E00, kStride = 0x18;
constexpr uint32_t kSpeaker = 0x25, kDescriptor0 = 0x28, kLipsync = 0x37, kHotPlug = 0x54, kConfigDefault = 0x56;
constexpr uint32_t kWriteEnable = 1u << 8;
constexpr uint32_t kAudioEnabled = 1u << 31;
constexpr uint32_t kHdmiConnection = 1u << 16, kDpConnection = 1u << 17;
constexpr uint32_t kDtoSource = 0x05AC, kDto0Phase = 0x05B0, kDto0Module = 0x05B4, kDce6Dto1Phase = 0x05C0, kDce6Dto1Module = 0x05C4,
                   kDce8Dto1Phase = 0x05B8, kDce8Dto1Module = 0x05BC, kDentist = 0x0490;
// AFMT_AUDIO_SRC_CONTROL (0x713C) of each DIG block (DisplayCore.RegistersDce.md instances: DIG0..6).
constexpr uint32_t kAfmt[7] = {0x713C, 0x7D3C, 0x1093C, 0x1153C, 0x1213C, 0x12D3C, 0x1393C};

// A GPU with the endpoints of 12.2.
struct Board {
  explicit Board(Chip chip, uint32_t model_endpoints = 7)
      : info(chip_info(chip)), gfx7(info.generation == Generation::Gfx7), gpu(gfx7 ? Gen::Gfx7 : Gen::Gfx6),
        access(gpu.bar, info.generation, time), display(access, info) {
    for (uint32_t e = 0; e < model_endpoints; ++e) {
      const uint32_t index = kIndexBase + kStride * e;
      gpu.bar.define(index).on_write([this, e](uint64_t v) {
        std::lock_guard<std::mutex> g(mutex);
        selected[e] = static_cast<uint32_t>(v);
        owner[e] = std::this_thread::get_id();
        armed[e] = true;
        if ((v & ~uint64_t{0x1FF}) != 0) ++violations;
      });
      gpu.bar.define(index + 4)
          .on_read([this, e](uint64_t) {
            std::lock_guard<std::mutex> g(mutex);
            if (!armed[e] || owner[e] != std::this_thread::get_id()) ++violations;
            armed[e] = false;
            return uint64_t{regs[e][selected[e] & 0xFF]};
          })
          .on_write([this, e](uint64_t v) {
            std::lock_guard<std::mutex> g(mutex);
            if (!armed[e] || owner[e] != std::this_thread::get_id()) ++violations;
            const bool enable = (selected[e] & kWriteEnable) != 0;
            if (enable == gfx7) ++violations;   // DCE 6 needs the write enable, DCE 8 has none
            armed[e] = false;
            regs[e][selected[e] & 0xFF] = static_cast<uint32_t>(v);
            ++endpoint_writes;
          });
    }
  }
  uint32_t endpoint_reg(uint32_t e, uint32_t r) {
    std::lock_guard<std::mutex> g(mutex);
    return regs[e][r];
  }
  void set_endpoint_reg(uint32_t e, uint32_t r, uint32_t v) {
    std::lock_guard<std::mutex> g(mutex);
    regs[e][r] = v;
  }
  void disconnect(uint32_t e) { set_endpoint_reg(e, kConfigDefault, 1u << 30); }

  const ChipInfo& info;
  bool gfx7;
  drivertest::FakeDriverTime time;
  FakeAmdSiGpu gpu;
  AmdSiRegisterAccess access;
  AmdSiDisplay display;
  std::mutex mutex;
  uint32_t regs[7][256] = {};
  uint32_t selected[7] = {};
  std::thread::id owner[7];
  bool armed[7] = {};
  uint32_t violations = 0;
  uint32_t endpoint_writes = 0;
};

Sad sad(uint8_t format, uint8_t channels, uint8_t freq, uint8_t byte2) {
  Sad s;
  s.format = format;
  s.channels = channels;
  s.freq = freq;
  s.byte2 = byte2;
  return s;
}

EdidAudio::Info sample_sink() {
  EdidAudio::Info sink;
  sink.sads[0] = sad(1, 1, 0x07, 0x07);    // LPCM 2 ch, 32/44.1/48, 16/20/24 bit
  sink.sads[1] = sad(1, 7, 0x7F, 0x07);    // LPCM 8 ch, every rate
  sink.sads[2] = sad(2, 5, 0x07, 0x50);    // AC-3 6 ch
  sink.sads[3] = sad(7, 5, 0x06, 0xC0);    // DTS 6 ch
  sink.sads[4] = sad(7, 5, 0x01, 0x20);    // DTS 6 ch again: the first of equals stays
  sink.sads[5] = sad(9, 1, 0x02, 0x00);    // one-bit audio: register 8 is left alone
  sink.sads[6] = sad(13, 1, 0x02, 0x00);   // DST: register 12 is left alone
  sink.sads[7] = sad(14, 1, 0x07, 0x03);   // WMA Pro
  sink.sad_count = 8;
  sink.speaker_count = 3;
  sink.speaker_allocation = 0x4F;
  sink.latency_present[0] = true;
  sink.video_latency[0] = 11;
  sink.audio_latency[0] = 21;
  sink.latency_present[1] = true;
  sink.video_latency[1] = 31;
  sink.audio_latency[1] = 41;
  return sink;
}

void test_counts() {
  const uint8_t endpoints[kChipCount] = {6, 6, 6, 2, 0, 7, 7, 7, 3, 3};
  const uint8_t streams[kChipCount] = {6, 6, 6, 2, 0, 6, 6, 4, 2, 2};
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    const AudioEndpointCounts counts = audio_endpoint_counts(chip_info(chip));
    CHECK_EQ(counts.endpoints, endpoints[c]);
    CHECK_EQ(counts.streams, streams[c]);
    Board board(chip);
    AmdSiAudio audio(board.access, board.display, board.info);
    CHECK(audio.ready() == (endpoints[c] != 0));
    CHECK_EQ(audio.endpoint_count(), endpoints[c]);
    CHECK_EQ(audio.encoder_count(), endpoints[c] == 0 ? 0 : board.gfx7 ? 7 : 6);
  }
}

void test_divider() {
  for (uint32_t code = 0; code < 256; ++code) {
    uint32_t expected = 0;
    if (code >= 8 && code <= 63) expected = 200 + 25 * (code - 8);
    else if (code >= 64 && code <= 95) expected = 1600 + 50 * (code - 64);
    else if (code >= 96 && code <= 127) expected = 3200 + 100 * (code - 96);
    CHECK_EQ(audio_dp_reference_divider(code), expected);
  }
  CHECK_EQ(audio_dp_reference_divider(8), 200);
  CHECK_EQ(audio_dp_reference_divider(63), 1575);
  CHECK_EQ(audio_dp_reference_divider(95), 3150);
  CHECK_EQ(audio_dp_reference_divider(127), 6300);
  const ChipInfo& tahiti = chip_info(Chip::Tahiti);
  const ChipInfo& bonaire = chip_info(Chip::Bonaire);
  // DCE 6: no scaling whatever the divider says.
  CHECK_EQ(audio_dp_dto_module(tahiti, 540000, 0x40u << 24), 540000);
  // DCE 8: code 0x40 = divider 1600: 540000 * 100 / 1600.
  CHECK_EQ(audio_dp_dto_module(bonaire, 540000, 0x40u << 24), 33750);
  CHECK_EQ(audio_dp_dto_module(bonaire, 540000, (0x08u << 24) | 0x80FFFFFFu), 270000);   // bit 31 and the low bits ignored
  CHECK_EQ(audio_dp_dto_module(bonaire, 540000, 0x05u << 24), 540000);                   // code 5: no scaling
  CHECK_EQ(audio_dp_dto_module(bonaire, 0xFFFFFFFFu, 0x08u << 24), 0x7FFFFFFFu);         // no wrap in the product
}

void test_words() {
  const EdidAudio::Info sink = sample_sink();
  // LPCM: the 8-channel descriptor, stereo = every LPCM rate.
  CHECK_EQ(audio_descriptor_word(sink, 0), 7u | (0x7Fu << 8) | (0x07u << 16) | (0x7Fu << 24));
  CHECK_EQ(audio_descriptor_word(sink, 1), 5u | (0x07u << 8) | (0x50u << 16));
  CHECK_EQ(audio_descriptor_word(sink, 2), 0);        // MPEG-1: none
  CHECK_EQ(audio_descriptor_word(sink, 6), 5u | (0x06u << 8) | (0xC0u << 16));   // the first DTS of equals
  CHECK_EQ(audio_descriptor_word(sink, 8), 0);        // one-bit audio is left alone
  CHECK_EQ(audio_descriptor_word(sink, 12), 0);       // DST too
  CHECK_EQ(audio_descriptor_word(sink, 13), 1u | (0x07u << 8) | (0x03u << 16));
  CHECK_EQ(audio_descriptor_word(sink, 14), 0);       // beyond the registers
  CHECK_EQ(audio_descriptor_coding_type(8), 0);
  CHECK_EQ(audio_descriptor_coding_type(12), 0);
  for (uint32_t d = 0; d < 14; ++d) {
    if (d != 8 && d != 12) CHECK_EQ(audio_descriptor_coding_type(d), d + 1);
  }
  // An LPCM descriptor with fewer channels after the larger one: the stereo rates still gather it.
  EdidAudio::Info two;
  two.sads[0] = sad(1, 5, 0x04, 0x01);
  two.sads[1] = sad(1, 1, 0x03, 0x07);
  two.sad_count = 2;
  CHECK_EQ(audio_descriptor_word(two, 0), 5u | (0x04u << 8) | (0x01u << 16) | (0x07u << 24));
  // A count beyond the array is clamped.
  EdidAudio::Info clamp = two;
  clamp.sad_count = 1000;
  CHECK_EQ(audio_descriptor_word(clamp, 0), audio_descriptor_word(two, 0));

  // Speakers: other bits kept, allocation replaced, the connection bit of the link.
  CHECK_EQ(audio_speaker_word(0xFF0000FFu, sink, false), (0xFF0000FFu & ~(0x7Fu | kHdmiConnection | kDpConnection)) | 0x4F | kHdmiConnection);
  CHECK_EQ(audio_speaker_word(0x0001007Fu, sink, true), 0x4Fu | kDpConnection);
  EdidAudio::Info none;
  CHECK_EQ(audio_speaker_word(0, none, false), 5u | kHdmiConnection);
  // Lip-sync: the scan's pair, 0 without one.
  CHECK_EQ(audio_lipsync_word(sink, false), 11u | (21u << 8));
  CHECK_EQ(audio_lipsync_word(sink, true), 31u | (41u << 8));
  CHECK_EQ(audio_lipsync_word(none, false), 0);
  EdidAudio::Info progressive_only = sink;
  progressive_only.latency_present[1] = false;
  CHECK_EQ(audio_lipsync_word(progressive_only, true), 0);
}

// A base block and one CTA-861 extension with an audio block, a speaker block and the HDMI vendor block with both latency pairs.
std::vector<uint8_t> make_edid() {
  std::vector<uint8_t> edid(256, 0);
  edid[0x7E] = 1;
  uint8_t* cta = &edid[128];
  cta[0] = 0x02;
  cta[1] = 3;
  uint32_t at = 4;
  cta[at++] = (1 << 5) | 6;                       // audio data block, two SADs
  cta[at++] = (1 << 3) | 1; cta[at++] = 0x07; cta[at++] = 0x07;   // LPCM 2 ch
  cta[at++] = (2 << 3) | 5; cta[at++] = 0x06; cta[at++] = 0x50;   // AC-3 6 ch
  cta[at++] = (4 << 5) | 3;                       // speaker allocation
  cta[at++] = 0x0B; cta[at++] = 0; cta[at++] = 0;
  cta[at++] = (3 << 5) | 12;                      // HDMI VSDB with the latency fields
  cta[at++] = 0x03; cta[at++] = 0x0C; cta[at++] = 0x00;
  cta[at++] = 0x10; cta[at++] = 0x00;             // physical address
  cta[at++] = 0; cta[at++] = 0;                   // flags, max TMDS
  cta[at++] = 0xC0;                               // both latency pairs present
  cta[at++] = 9; cta[at++] = 19; cta[at++] = 29; cta[at++] = 39;
  cta[2] = static_cast<uint8_t>(at);
  return edid;
}

void test_from_edid() {
  const std::vector<uint8_t> bytes = make_edid();
  EdidAudio::Info sink;
  EdidAudio::parse(ConstByteView(bytes.data(), bytes.size()), &sink);
  CHECK_EQ(sink.sad_count, 2);
  CHECK_EQ(audio_descriptor_word(sink, 0), 1u | (0x07u << 8) | (0x07u << 16) | (0x07u << 24));
  CHECK_EQ(audio_descriptor_word(sink, 1), 5u | (0x06u << 8) | (0x50u << 16));
  CHECK_EQ(audio_speaker_word(0, sink, false), 0x0Bu | kHdmiConnection);
  CHECK_EQ(audio_lipsync_word(sink, false), 9u | (19u << 8));
  CHECK_EQ(audio_lipsync_word(sink, true), 29u | (39u << 8));
  // Truncated at every length and every bit flipped: the parser stays inside the bytes and the words stay inside their fields.
  for (size_t length = 0; length <= bytes.size(); ++length) {
    EdidAudio::Info cut;
    EdidAudio::parse(ConstByteView(bytes.data(), length), &cut);
    CHECK((audio_descriptor_word(cut, 0) & 0xF8u) == 0);
  }
  for (size_t bit = 0; bit < bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    EdidAudio::Info f;
    EdidAudio::parse(ConstByteView(flipped.data(), flipped.size()), &f);
    for (uint32_t d = 0; d < 14; ++d) CHECK((audio_descriptor_word(f, d) & 0xF8u) == 0);
    CHECK((audio_speaker_word(0, f, false) & ~(0x7Fu | kHdmiConnection)) == 0);
  }
}

void test_init_attach_detach() {
  for (Chip chip : {Chip::Tahiti, Chip::Oland, Chip::Bonaire, Chip::Kabini}) {
    Board board(chip);
    AmdSiAudio audio(board.access, board.display, board.info);
    const uint32_t n = audio.endpoint_count();
    for (uint32_t e = 0; e < n; ++e) board.set_endpoint_reg(e, kHotPlug, kAudioEnabled | 0x1234);
    CHECK(audio.init() == AudioStatus::Ok);
    for (uint32_t e = 0; e < n; ++e) CHECK_EQ(board.endpoint_reg(e, kHotPlug), 0x1234);
    // Endpoint 0 is not connected: encoder 3 gets endpoint 1, encoder 0 the next.
    board.disconnect(0);
    CHECK(!audio.endpoint_connected(0));
    CHECK(audio.endpoint_connected(1));
    CHECK(!audio.endpoint_connected(n));
    uint32_t got = 99;
    CHECK(audio.attach(3, &got) == AudioStatus::Ok);
    CHECK_EQ(got, 1);
    CHECK_EQ(audio.endpoint_of(3), 1);
    CHECK_EQ(board.endpoint_reg(1, kHotPlug), 0x1234u | kAudioEnabled);
    CHECK_EQ(board.endpoint_reg(0, kHotPlug), 0x1234);
    // Attaching again keeps the endpoint.
    CHECK(audio.attach(3, &got) == AudioStatus::Ok);
    CHECK_EQ(got, 1);
    // The rest of the encoders take the rest of the connected endpoints, then there are none left.
    uint32_t taken = 1;
    for (uint32_t enc = 0; enc < audio.encoder_count(); ++enc) {
      if (enc == 3) continue;
      const AudioStatus status = audio.attach(enc, &got);
      if (taken < n - 1) {
        CHECK(status == AudioStatus::Ok);
        CHECK_EQ(got, taken + 1);
        ++taken;
      } else {
        CHECK(status == AudioStatus::NoEndpoint);
        CHECK_EQ(audio.endpoint_of(enc), AmdSiAudio::kNone);
      }
    }
    // Detach gives the endpoint back, disabled; another encoder takes it.
    CHECK(audio.detach(3) == AudioStatus::Ok);
    CHECK_EQ(audio.endpoint_of(3), AmdSiAudio::kNone);
    CHECK_EQ(board.endpoint_reg(1, kHotPlug), 0x1234);
    CHECK(audio.detach(3) == AudioStatus::Ok);   // nothing held: still fine
    CHECK(audio.set_enabled(3, true) == AudioStatus::NotAssigned);
    CHECK(audio.attach(3, &got) == AudioStatus::Ok);
    CHECK_EQ(got, 1);
    CHECK(audio.set_enabled(3, false) == AudioStatus::Ok);
    CHECK_EQ(board.endpoint_reg(1, kHotPlug), 0x1234);
    CHECK(audio.set_enabled(3, true) == AudioStatus::Ok);
    CHECK_EQ(board.endpoint_reg(1, kHotPlug), 0x1234u | kAudioEnabled);
    // Shutdown: every endpoint off, nobody holds one.
    audio.shutdown();
    for (uint32_t e = 0; e < n; ++e) CHECK_EQ(board.endpoint_reg(e, kHotPlug), 0x1234);
    for (uint32_t enc = 0; enc < audio.encoder_count(); ++enc) CHECK_EQ(audio.endpoint_of(enc), AmdSiAudio::kNone);
    // Bad encoders.
    CHECK(audio.attach(audio.encoder_count()) == AudioStatus::BadEncoder);
    CHECK(audio.detach(audio.encoder_count()) == AudioStatus::BadEncoder);
    CHECK(audio.set_enabled(audio.encoder_count(), true) == AudioStatus::BadEncoder);
    CHECK_EQ(audio.endpoint_of(audio.encoder_count()), AmdSiAudio::kNone);
    // Raw access refuses endpoints the chip does not have.
    uint32_t value = 0;
    CHECK(!audio.endpoint_read(n, kSpeaker, &value));
    CHECK(!audio.endpoint_write(n, kSpeaker, 1));
    CHECK(!audio.endpoint_read(0, kSpeaker, nullptr));
    CHECK(audio.endpoint_write(0, kSpeaker, 0xABCD));
    CHECK(audio.endpoint_read(0, kSpeaker, &value));
    CHECK_EQ(value, 0xABCD);
    CHECK_EQ(board.violations, 0);
  }
  // No connected endpoint at all.
  Board board(Chip::Kabini);
  AmdSiAudio audio(board.access, board.display, board.info);
  for (uint32_t e = 0; e < 3; ++e) board.disconnect(e);
  CHECK(audio.attach(0) == AudioStatus::NoEndpoint);
  // Port connectivity values 0, 2 and 3 count as connected.
  for (uint32_t pc : {0u, 2u, 3u}) {
    board.set_endpoint_reg(2, kConfigDefault, pc << 30);
    CHECK(audio.endpoint_connected(2));
  }
}

struct ProgramCase {
  Chip chip;
  bool dp;
  uint32_t encoder, crtc;
};

void test_program() {
  const ProgramCase cases[] = {
      {Chip::Tahiti, false, 1, 2}, {Chip::Tahiti, true, 5, 5}, {Chip::Oland, false, 0, 1}, {Chip::Bonaire, false, 6, 3},
      {Chip::Bonaire, true, 2, 0}, {Chip::Kaveri, true, 4, 3}, {Chip::Mullins, false, 3, 1},
  };
  const EdidAudio::Info sink = sample_sink();
  for (const ProgramCase& c : cases) {
    Board board(c.chip);
    AmdSiAudio audio(board.access, board.display, board.info);
    CHECK(audio.init() == AudioStatus::Ok);
    uint32_t endpoint = 0;
    CHECK(audio.attach(c.encoder, &endpoint) == AudioStatus::Ok);
    CHECK_EQ(endpoint, 0);
    board.set_endpoint_reg(endpoint, kSpeaker, 0xF0000000u | kDpConnection | kHdmiConnection | 0x7F);
    board.gpu.bar.poke(kAfmt[c.encoder], 0xFFFFFFF8u);
    board.gpu.bar.poke(kDtoSource, 0xFFFFFF00u);
    board.gpu.bar.poke(kDentist, 0x48u << 24);   // divider 2000
    for (uint32_t d = 0; d < 14; ++d) board.set_endpoint_reg(endpoint, kDescriptor0 + d, 0xDEAD0000u + d);
    AudioStream stream;
    stream.encoder = c.encoder;
    stream.crtc = c.crtc;
    stream.display_port = c.dp;
    stream.interlaced = c.dp;
    stream.pixel_clock_khz = 148500;
    stream.dp_reference_clock_khz = 600000;
    const size_t before = board.gpu.bar.writes().size();
    CHECK(audio.program(stream, sink) == AudioStatus::Ok);
    // Routing.
    CHECK_EQ(board.gpu.bar.peek(kAfmt[c.encoder]), 0xFFFFFFF8u | endpoint);
    // The endpoint registers.
    CHECK_EQ(board.endpoint_reg(endpoint, kSpeaker), 0xF0000000u | 0x4Fu | (c.dp ? kDpConnection : kHdmiConnection));
    CHECK_EQ(board.endpoint_reg(endpoint, kLipsync), c.dp ? (31u | (41u << 8)) : (11u | (21u << 8)));
    for (uint32_t d = 0; d < 14; ++d) {
      const uint32_t expected = d == 8 || d == 12 ? 0xDEAD0000u + d : audio_descriptor_word(sink, d);
      CHECK_EQ(board.endpoint_reg(endpoint, kDescriptor0 + d), expected);
    }
    // The clock.
    CHECK_EQ(board.gpu.bar.peek(kDtoSource), 0xFFFFFF00u | c.crtc | (c.dp ? 0x10u : 0u));
    if (!c.dp) {
      CHECK_EQ(board.gpu.bar.peek(kDto0Phase), 24000);
      CHECK_EQ(board.gpu.bar.peek(kDto0Module), 148500);
    } else if (!board.gfx7) {
      CHECK_EQ(board.gpu.bar.peek(kDce6Dto1Phase), 24000);
      CHECK_EQ(board.gpu.bar.peek(kDce6Dto1Module), 600000);
      CHECK_EQ(board.gpu.bar.writes_to(kDce8Dto1Module).size(), 0);
    } else {
      CHECK_EQ(board.gpu.bar.peek(kDce8Dto1Phase), 24000);
      CHECK_EQ(board.gpu.bar.peek(kDce8Dto1Module), 30000);   // 600000 * 100 / 2000
      CHECK_EQ(board.gpu.bar.writes_to(kDce6Dto1Module).size(), 0);
    }
    // The order: routing first, the DTO source before its phase and module.
    const std::vector<drivertest::RegisterModel::Write> all = board.gpu.bar.writes();
    size_t afmt_at = 0, source_at = 0, module_at = 0;
    const uint32_t module_reg = !c.dp ? kDto0Module : board.gfx7 ? kDce8Dto1Module : kDce6Dto1Module;
    for (size_t i = before; i < all.size(); ++i) {
      if (all[i].offset == kAfmt[c.encoder]) afmt_at = i;
      if (all[i].offset == kDtoSource) source_at = i;
      if (all[i].offset == module_reg) module_at = i;
    }
    CHECK(afmt_at < source_at && source_at < module_at);
    CHECK_EQ(board.violations, 0);
  }
}

void test_refusals() {
  const EdidAudio::Info sink = sample_sink();
  Board board(Chip::Bonaire);
  AmdSiAudio audio(board.access, board.display, board.info);
  CHECK(audio.init() == AudioStatus::Ok);
  CHECK(audio.attach(1) == AudioStatus::Ok);
  AudioStream good;
  good.encoder = 1;
  good.crtc = 0;
  good.pixel_clock_khz = 74250;
  good.dp_reference_clock_khz = 540000;
  const size_t before = board.gpu.bar.writes().size();
  AudioStream bad = good;
  bad.encoder = 7;
  CHECK(audio.program(bad, sink) == AudioStatus::BadEncoder);
  bad = good;
  bad.crtc = board.info.crtcs;
  CHECK(audio.program(bad, sink) == AudioStatus::BadCrtc);
  bad = good;
  bad.pixel_clock_khz = 0;
  CHECK(audio.program(bad, sink) == AudioStatus::BadClock);
  bad = good;
  bad.display_port = true;
  bad.dp_reference_clock_khz = 0;
  CHECK(audio.program(bad, sink) == AudioStatus::BadClock);
  bad = good;
  bad.encoder = 2;   // holds no endpoint
  CHECK(audio.program(bad, sink) == AudioStatus::NotAssigned);
  CHECK_EQ(board.gpu.bar.writes().size(), before);
  // A DP stream needs no pixel clock, an HDMI one no reference clock.
  AudioStream dp = good;
  dp.display_port = true;
  dp.pixel_clock_khz = 0;
  CHECK(audio.program(dp, sink) == AudioStatus::Ok);
  AudioStream hdmi = good;
  hdmi.dp_reference_clock_khz = 0;
  CHECK(audio.program(hdmi, sink) == AudioStatus::Ok);

  // Hainan: nothing at all.
  Board hainan(Chip::Hainan);
  AmdSiAudio none(hainan.access, hainan.display, hainan.info);
  CHECK(!none.ready());
  CHECK(none.init() == AudioStatus::NoAudio);
  none.shutdown();
  CHECK(none.attach(0) == AudioStatus::NoAudio);
  CHECK(none.detach(0) == AudioStatus::NoAudio);
  CHECK(none.set_enabled(0, true) == AudioStatus::NoAudio);
  CHECK(none.program(good, sink) == AudioStatus::NoAudio);
  uint32_t value = 0;
  CHECK(!none.endpoint_read(0, kSpeaker, &value));
  CHECK(!none.endpoint_connected(0));
  CHECK_EQ(hainan.gpu.bar.write_count(), 0);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(AudioStatus::RegisterMissing); ++s) {
    CHECK(audio_status_name(static_cast<AudioStatus>(s))[0] != 0);
  }
}

void test_threads() {
  Board board(Chip::Hawaii);
  AmdSiAudio audio(board.access, board.display, board.info);
  CHECK(audio.init() == AudioStatus::Ok);
  const EdidAudio::Info sink = sample_sink();
  std::atomic<uint32_t> errors{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      std::mt19937 random(t + 1);
      for (uint32_t round = 0; round < 400; ++round) {
        const uint32_t encoder = t + 4 * (random() & 1);
        if (encoder >= audio.encoder_count()) continue;
        uint32_t endpoint = 0;
        const AudioStatus attached = audio.attach(encoder, &endpoint);
        if (attached != AudioStatus::Ok) {
          if (attached != AudioStatus::NoEndpoint) ++errors;
          continue;
        }
        AudioStream stream;
        stream.encoder = encoder;
        stream.crtc = t;
        stream.display_port = (round & 1) != 0;
        stream.pixel_clock_khz = 25000 + round;
        stream.dp_reference_clock_khz = 540000;
        if (audio.program(stream, sink) != AudioStatus::Ok) ++errors;
        if (audio.endpoint_of(encoder) != endpoint) ++errors;
        if (audio.detach(encoder) != AudioStatus::Ok) ++errors;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(errors.load(), 0);
  CHECK_EQ(board.violations, 0);
  for (uint32_t e = 0; e < audio.endpoint_count(); ++e) CHECK_EQ(board.endpoint_reg(e, kHotPlug) & kAudioEnabled, 0);
  // Two encoders never held one endpoint: after attaching all, every endpoint number is distinct.
  uint32_t seen = 0;
  for (uint32_t enc = 0; enc < audio.encoder_count(); ++enc) {
    uint32_t endpoint = 0;
    if (audio.attach(enc, &endpoint) == AudioStatus::Ok) {
      CHECK(((seen >> endpoint) & 1) == 0);
      seen |= 1u << endpoint;
    }
  }
  CHECK_EQ(seen, (1u << audio.endpoint_count()) - 1);
}

}  // namespace

int main() {
  test_counts();
  test_divider();
  test_words();
  test_from_edid();
  test_init_attach_detach();
  test_program();
  test_refusals();
  test_threads();
  if (g_failed) {
    printf("AmdSiAudioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiAudioTest: all passed\n");
  return 0;
}
