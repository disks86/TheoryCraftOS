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

// HDMI mode with audio on DCE 10 / 11.0 / 11.2 (AmdPolarisHdmi and the display engine's HDMI path): the CTA-861 parse of the sink's
// HDMI facts (with truncation and bit flips), the AVI registers, the endpoint pin values, the register sequence of a lit HDMI stream and
// its audio endpoint on Tonga, Carrizo and Polaris (offsets checked against literal values of DisplayCore.RegistersDce.md), endpoint
// choice and exhaustion, the failure paths and several threads lighting and darkening HDMI outputs.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdPolarisDce.hpp"
#include "FakeAmdPolarisDisplayBoard.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisHdmiRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
namespace atomc = amd_atom::legacy;
namespace hr = amd_polaris::hdmi_registers;
namespace disp = amd_display;
using R = disp::AmdDisplayReg;
using ES = DisplayEngineStatus;
using fakepolaris::FakeAmdPolarisSink;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

using namespace fakepolaris_display;

namespace {

// --- EDIDs ------------------------------------------------------------------------------------------------------------------------------

struct CtaOptions {
  bool vsdb = true;
  uint8_t vsdb_length = 12;        // payload bytes after the tag (5 minimum: OUI and the physical address)
  uint8_t deep_color = 0x30;       // byte 6: DC_36bit | DC_30bit
  uint8_t max_tmds_5mhz = 60;      // byte 7: 300 MHz
  uint8_t latency_flags = 0xC0;    // byte 8: progressive and interlaced latencies
  bool forum = false;
  uint8_t forum_flags = 0x88;      // SCDC_Present | LTE_340Mcsc_scramble
  bool basic_audio = true;
  bool audio_block = true;
  bool speaker_block = true;
};

// A base block and one CTA-861 extension carrying the blocks `o` asks for, each block checksummed.
std::vector<uint8_t> hdmi_edid(const CtaOptions& o = CtaOptions{}) {
  std::vector<uint8_t> e = fakepolaris::make_edid(1);
  uint8_t* x = &e[128];
  for (uint32_t i = 0; i < 128; ++i) x[i] = 0;
  x[0] = 0x02;
  x[1] = 0x03;
  x[3] = static_cast<uint8_t>(o.basic_audio ? 0x40 : 0x00);
  uint32_t at = 4;
  const auto put = [&](uint8_t v) { x[at++] = v; };
  if (o.audio_block) {
    // LPCM 2 channels 32/44.1/48 kHz 16/20/24 bit; LPCM 8 channels 32..192 kHz; AC-3 6 channels at 48 kHz, max 640 kbit/s; DTS; one-bit.
    put(0x20 | 15);
    put(0x09); put(0x07); put(0x07);
    put(0x0F); put(0x7F); put(0x07);
    put(0x15); put(0x04); put(0x50);
    put(0x35); put(0x06); put(0x30);
    put(0x49); put(0x02); put(0x00);
  }
  if (o.speaker_block) {
    put(0x80 | 3);
    put(0x4F); put(0x00); put(0x00);
  }
  if (o.vsdb) {
    put(static_cast<uint8_t>(0x60 | o.vsdb_length));
    const uint8_t payload[12] = {0x03, 0x0C, 0x00, 0x10, 0x00, o.deep_color, o.max_tmds_5mhz, o.latency_flags, 20, 30, 40, 50};
    for (uint32_t i = 0; i < o.vsdb_length; ++i) put(i < 12 ? payload[i] : 0);
  }
  if (o.forum) {
    put(0x60 | 7);
    const uint8_t payload[7] = {0xD8, 0x5D, 0xC4, 0x01, 120, o.forum_flags, 0x00};
    for (const uint8_t v : payload) put(v);
  }
  x[2] = static_cast<uint8_t>(at);
  uint8_t sum = 0;
  for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + x[i]);
  x[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

HdmiSinkInfo parse(const std::vector<uint8_t>& edid) {
  HdmiSinkInfo s;
  (void)parse_hdmi_sink(ConstByteView(edid.data(), edid.size()), &s);
  return s;
}

void test_parse() {
  HdmiSinkInfo s = parse(hdmi_edid());
  CHECK(s.hdmi);
  CHECK_EQ(s.max_tmds_khz, 300000);
  CHECK(s.deep_color_30 && s.deep_color_36 && !s.deep_color_48);
  CHECK(s.basic_audio && s.audio());
  CHECK(s.latency && s.interlaced_latency);
  CHECK_EQ(s.video_latency, 20);
  CHECK_EQ(s.audio_latency, 30);
  CHECK_EQ(s.interlaced_video_latency, 40);
  CHECK_EQ(s.interlaced_audio_latency, 50);
  CHECK(s.speaker_allocation_present);
  CHECK_EQ(s.speaker_allocation, 0x4F);
  CHECK_EQ(s.descriptor_count, 5);
  CHECK_EQ(s.descriptors[0].format, 1);
  CHECK_EQ(s.descriptors[0].max_channels, 1);
  CHECK_EQ(s.descriptors[1].max_channels, 7);
  CHECK_EQ(s.descriptors[1].rates, 0x7F);
  CHECK_EQ(s.descriptors[2].format, 2);
  CHECK_EQ(s.descriptors[2].max_channels, 5);
  CHECK_EQ(s.descriptors[2].byte2, 0x50);
  CHECK_EQ(s.descriptors[4].format, 9);
  CHECK(!s.scdc_present && !s.scramble_below_340);
  // The HDMI Forum block.
  CtaOptions o;
  o.forum = true;
  s = parse(hdmi_edid(o));
  CHECK(s.scdc_present && s.scramble_below_340);
  // No HDMI block: not an HDMI sink, and nothing else is kept (a DVI sink with a CTA extension).
  o = CtaOptions{};
  o.vsdb = false;
  s = parse(hdmi_edid(o));
  CHECK(!s.hdmi && !s.audio() && s.descriptor_count == 0 && !s.basic_audio);
  // The shortest HDMI block (OUI and address only): HDMI, no deep colour, no maximum, no latency.
  o = CtaOptions{};
  o.vsdb_length = 5;
  s = parse(hdmi_edid(o));
  CHECK(s.hdmi && s.max_tmds_khz == 0 && !s.deep_color_30 && !s.latency);
  CHECK_EQ(hdmi_sink_max_tmds_khz(s), kHdmiDefaultSinkTmdsKhz);
  // Progressive latency only, and the interlaced flag without room for its pair.
  o = CtaOptions{};
  o.latency_flags = 0x80;
  s = parse(hdmi_edid(o));
  CHECK(s.latency && !s.interlaced_latency);
  o.latency_flags = 0xC0;
  o.vsdb_length = 10;
  s = parse(hdmi_edid(o));
  CHECK(s.latency && !s.interlaced_latency);   // 10 bytes: room for the progressive pair only
  // The interlaced flag alone does nothing.
  o.vsdb_length = 12;
  o.latency_flags = 0x40;
  s = parse(hdmi_edid(o));
  CHECK(!s.latency && !s.interlaced_latency);
  // The interlaced pair with room.
  o.latency_flags = 0xC0;
  s = parse(hdmi_edid(o));
  CHECK(s.interlaced_latency && s.interlaced_video_latency == 40);
  // Without basic audio and SADs: HDMI, no audio.
  o = CtaOptions{};
  o.basic_audio = false;
  o.audio_block = false;
  s = parse(hdmi_edid(o));
  CHECK(s.hdmi && !s.audio());
  // A base block alone, an empty view, a non-CTA extension.
  std::vector<uint8_t> base = fakepolaris::make_edid(0);
  CHECK(!parse(base).hdmi);
  HdmiSinkInfo empty;
  CHECK(!parse_hdmi_sink(ConstByteView(), &empty));
  std::vector<uint8_t> other = hdmi_edid();
  other[128] = 0x70;   // DisplayID
  CHECK(!parse(other).hdmi);
  // A collection end beyond the block, or no collection.
  std::vector<uint8_t> bad = hdmi_edid();
  bad[130] = 200;
  CHECK(!parse(bad).hdmi);
  bad[130] = 4;
  CHECK(!parse(bad).hdmi);
  // Max TMDS above what the unit drives is capped at 340 MHz.
  o = CtaOptions{};
  o.max_tmds_5mhz = 120;
  CHECK_EQ(hdmi_sink_max_tmds_khz(parse(hdmi_edid(o))), kHdmiMaxTmdsKhz);
  // Two extensions: facts of both are merged.
  std::vector<uint8_t> two = fakepolaris::make_edid(2);
  const std::vector<uint8_t> one = hdmi_edid();
  for (uint32_t i = 0; i < 128; ++i) two[128 + i] = one[128 + i];
  for (uint32_t i = 0; i < 128; ++i) two[256 + i] = 0;
  two[256] = 0x02;
  two[258] = 8;
  two[260] = 0x20 | 3;   // one more LPCM SAD
  two[261] = 0x0F; two[262] = 0x7F; two[263] = 0x07;
  s = parse(two);
  CHECK(s.hdmi && s.descriptor_count == 6);
}

void test_parse_truncation_and_flips() {
  const std::vector<uint8_t> good = hdmi_edid(CtaOptions{true, 12, 0x70, 68, 0xC0, true});
  // Every truncation: no crash, and nothing read past the end (sanitizers).
  for (uint32_t n = 0; n <= good.size(); ++n) {
    HdmiSinkInfo s;
    const bool hdmi = parse_hdmi_sink(ConstByteView(good.data(), n), &s);
    CHECK(hdmi == (n == good.size()));   // the extension counts only when whole
  }
  // Every single-bit flip of the extension: the parse ends with consistent results.
  for (uint32_t byte = 128; byte < good.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> e = good;
      e[byte] = static_cast<uint8_t>(e[byte] ^ (1u << bit));
      HdmiSinkInfo s;
      const bool hdmi = parse_hdmi_sink(ConstByteView(e.data(), e.size()), &s);
      CHECK(hdmi == s.hdmi);
      CHECK(s.descriptor_count <= kHdmiMaxAudioDescriptors);
      if (!hdmi) CHECK(s.descriptor_count == 0 && !s.basic_audio);
      CHECK(hdmi_sink_max_tmds_khz(s) <= kHdmiMaxTmdsKhz);
    }
  }
  // Many SADs: the list stops at kHdmiMaxAudioDescriptors.
  std::vector<uint8_t> e = fakepolaris::make_edid(1);
  for (uint32_t i = 0; i < 128; ++i) e[128 + i] = 0;
  uint8_t* x = &e[128];
  x[0] = 0x02;
  uint32_t at = 4;
  x[at++] = 0x60 | 5;
  x[at++] = 0x03; x[at++] = 0x0C; x[at++] = 0x00; x[at++] = 0x10; x[at++] = 0x00;
  for (uint32_t b = 0; b < 4; ++b) {
    const uint32_t sads = b < 3 ? 10 : 7;
    x[at++] = static_cast<uint8_t>(0x20 | (3 * sads));
    for (uint32_t i = 0; i < sads; ++i) {
      x[at++] = 0x09; x[at++] = 0x07; x[at++] = 0x07;
    }
  }
  x[2] = static_cast<uint8_t>(at);
  HdmiSinkInfo s;
  CHECK(parse_hdmi_sink(ConstByteView(e.data(), e.size()), &s));
  CHECK_EQ(s.descriptor_count, kHdmiMaxAudioDescriptors);
  // An audio block whose length is not a multiple of 3: the whole descriptors only.
  x[10] = 0x20 | 4;
  CHECK(parse_hdmi_sink(ConstByteView(e.data(), e.size()), &s));
  CHECK_EQ(s.descriptors[0].format, 1);
}

void test_values() {
  // AVI: header 0x82 0x02 0x0D, all-zero payload: checksum 0x100 - 0x91 = 0x6F; version 2 in INFO3 bits 31:24.
  HdmiAviRegisters avi = hdmi_avi_registers(0);
  CHECK_EQ(avi.info[0], 0x6Fu);
  CHECK_EQ(avi.info[1], 0u);
  CHECK_EQ(avi.info[2], 0u);
  CHECK_EQ(avi.info[3], 0x02000000u);
  // VIC 16 in PB4 (INFO1 bits 7:0), checksum 0x6F - 16.
  avi = hdmi_avi_registers(16);
  CHECK_EQ(avi.info[0], 0x5Fu);
  CHECK_EQ(avi.info[1], 0x10u);
  // The sum of header and payload bytes is 0 mod 256 for every VIC.
  for (uint32_t vic = 0; vic < 128; ++vic) {
    avi = hdmi_avi_registers(static_cast<uint8_t>(vic));
    uint32_t sum = kHdmiAviType + kHdmiAviVersion + kHdmiAviLength;
    for (uint32_t i = 0; i < 12; ++i) sum += (avi.info[i / 4] >> (8 * (i % 4))) & 0xFF;
    sum += avi.info[3] & 0xFF;
    sum += (avi.info[3] >> 8) & 0xFF;
    CHECK_EQ(sum & 0xFF, 0);
  }
  // TMDS clocks and depths.
  uint32_t t = 0;
  CHECK(hdmi_tmds_clock_khz(148500, 8, &t) && t == 148500);
  CHECK(hdmi_tmds_clock_khz(148500, 10, &t) && t == 185625);
  CHECK(hdmi_tmds_clock_khz(148500, 12, &t) && t == 222750);
  CHECK(hdmi_tmds_clock_khz(148500, 16, &t) && t == 297000);
  CHECK(!hdmi_tmds_clock_khz(148500, 6, &t));
  CHECK(!hdmi_tmds_clock_khz(148500, 14, &t));
  HdmiSinkInfo s = parse(hdmi_edid());
  CHECK(hdmi_sink_takes_bpc(s, 8) && hdmi_sink_takes_bpc(s, 10) && hdmi_sink_takes_bpc(s, 12) && !hdmi_sink_takes_bpc(s, 16));
  CHECK(!hdmi_sink_takes_bpc(s, 9));
  // Pin values: speaker allocation 0x4F with HDMI_CONNECTION; lip sync 20 / 30 (progressive) and 40 / 50 (interlaced).
  HdmiPinValues pins = hdmi_pin_values(s, false);
  CHECK_EQ(pins.channel_speaker, 0x4Fu | (1u << 16));
  CHECK_EQ(pins.lipsync, 20u | (30u << 8));
  CHECK_EQ(hdmi_pin_values(s, true).lipsync, 40u | (50u << 8));
  // LPCM: the 8-channel descriptor (7) with its rates and byte 2; stereo rates = the union of the LPCM rates (0x7F).
  CHECK_EQ(pins.descriptors[0], 7u | (0x7Fu << 8) | (0x07u << 16) | (0x7Fu << 24));
  CHECK_EQ(pins.descriptors[1], 5u | (0x04u << 8) | (0x50u << 16));   // AC-3
  CHECK_EQ(pins.descriptors[5], 5u | (0x06u << 8) | (0x30u << 16));   // DTS
  CHECK_EQ(pins.descriptors[8], 0u);                                  // one-bit audio: left 0
  for (const uint32_t n : {2u, 3u, 4u, 6u, 7u, 9u, 10u, 11u, 12u, 13u}) CHECK_EQ(pins.descriptors[n], 0u);
  // No speaker block: 5 (front left / right); no latency: 255 / 255; basic audio only: 2 channels, 32/44.1/48 kHz, 16 bit.
  CtaOptions o;
  o.speaker_block = false;
  o.audio_block = false;
  o.vsdb_length = 7;
  s = parse(hdmi_edid(o));
  pins = hdmi_pin_values(s, false);
  CHECK_EQ(pins.channel_speaker, 5u | (1u << 16));
  CHECK_EQ(pins.lipsync, 0xFFFFu);
  CHECK_EQ(pins.descriptors[0], 1u | (0x07u << 8) | (0x01u << 16) | (0x07u << 24));
  // The status names.
  CHECK(hdmi_status_name(HdmiStatus::NoEndpoint)[0] != 0);
}

// --- the engine -------------------------------------------------------------------------------------------------------------------------

disp::AmdDceTiming cea_1080p() {
  disp::AmdDceTiming t;
  t.h_total = 2200;
  t.h_active = 1920;
  t.h_front_porch = 88;
  t.h_sync_width = 44;
  t.v_total = 1125;
  t.v_active = 1080;
  t.v_front_porch = 4;
  t.v_sync_width = 5;
  return t;
}
DisplayOutputMode mode_1080p() {
  DisplayOutputMode m;
  m.timing = cea_1080p();
  m.pixel_clock_khz = 148500;
  return m;
}
disp::AmdDceSurface surface_1080p(uint64_t address) {
  disp::AmdDceSurface s;
  s.format = disp::AmdDceGrphFormat::Argb8888;
  s.width = 1920;
  s.height = 1080;
  s.pitch_pixels = 1920;
  s.address = address;
  return s;
}
// The register `from_fe` dwords after DIG<dig>_DIG_FE_CNTL.
uint32_t dig_reg(Rig& rig, uint32_t dig, uint32_t from_fe) { return rig.gpu.peek(rig.dce.index(R::DigFeCntl, dig) + from_fe); }
// UNIPHY2 link B (transmitter F): object 0x2121 with enum 2.
constexpr uint16_t kUniphyF = 0x2221;

struct Expect {
  Chip chip;
  uint32_t dig_fe_dig3;          // DIG3_DIG_FE_CNTL from the document
  bool afmt_cntl;                // AFMT_CNTL present (DCE 11.x)
  bool scramble_field;           // HDMI_DATA_SCRAMBLE_EN present (DCE 11.2)
  uint8_t pll;
};

void check_lit_hdmi(Rig& rig, const Expect& x, uint32_t endpoint, uint8_t bpc) {
  const uint32_t dig = 3;   // the standard board's HDMI connector: UNIPHY D, DIG 3
  CHECK_EQ(rig.dce.index(R::DigFeCntl, dig), x.dig_fe_dig3);
  // The tables ran in HDMI mode: SetPixelClock with the plain pixel clock and the deep-colour ratio, SelectCRTC_Source, DIG SETUP.
  CHECK_EQ(rig.byte(kPixelRecord, 6), atomc::ATOM_ENCODER_MODE_HDMI);
  CHECK_EQ(rig.gpu.peek(kPixelRecord), 1485000u);   // 100 Hz units: the plain pixel clock (crev 7 applies the ratio)
  CHECK_EQ(rig.byte(kDigRecord, 2), atomc::ATOM_ENCODER_MODE_HDMI);
  // The transmitter's symbol clock is the TMDS clock / 10.
  uint32_t tmds = 0;
  CHECK(hdmi_tmds_clock_khz(148500, bpc, &tmds));
  CHECK_EQ(rig.gpu.peek(kTransmitterRecord + 1) & 0xFFFF, tmds / 10);
  // 12.9.3: HDMI_CONTROL packet generator 1, keep-out, no extra null; deep colour per bpc.
  const uint32_t control = rig.at(R::HdmiControl, dig);
  disp::AmdDisplayRegisterMap map(rig.dce, disp::amd_display_register_table(identity_of(x.chip).version),
                                  disp::amd_display_default_segments(identity_of(x.chip)));
  using Fd = disp::AmdDisplayField;
  CHECK_EQ(map.field(Fd::HdmiControl_HdmiPacketGenVersion).take(control), 1);
  CHECK_EQ(map.field(Fd::HdmiControl_HdmiKeepoutMode).take(control), 1);
  CHECK_EQ(map.field(Fd::HdmiControl_HdmiNoExtraNullPacketFilled).take(control), 1);
  CHECK_EQ(map.field(Fd::HdmiControl_HdmiDeepColorEnable).take(control), bpc > 8 ? 1 : 0);
  CHECK_EQ(map.field(Fd::HdmiControl_HdmiDeepColorDepth).take(control), bpc == 12 ? 2 : bpc == 10 ? 1 : 0);
  // HDMI_DATA_SCRAMBLE_EN (bit 1) written 0 on DCE 11.x; never written on DCE 10, where bit 1 is not a field: a value someone else left
  // there stays (set here, checked after the disable).
  if (x.scramble_field) {
    CHECK_EQ((control >> 1) & 1u, 0);
  } else {
    rig.set(R::HdmiControl, dig, control | 2u);
  }
  const uint32_t vbi = rig.at(R::HdmiVbiPacketControl, dig);
  CHECK_EQ(map.field(Fd::HdmiVbiPacketControl_HdmiGcCont).take(vbi), 1);
  CHECK_EQ(map.field(Fd::HdmiVbiPacketControl_HdmiGcSend).take(vbi), 1);
  CHECK_EQ(map.field(Fd::HdmiVbiPacketControl_HdmiNullSend).take(vbi), 1);
  CHECK_EQ(map.field(Fd::HdmiVbiPacketControl_HdmiAcpSend).take(vbi), 0);
  // The AVI registers: the literal distance 0x1E from DIG_FE_CNTL (DCE 11.2 DIG0: 0x4A00 / 0x4A1E).
  CHECK_EQ(hr::kAfmtAviInfo0FromDigFe, 0x1E);
  CHECK_EQ(dig_reg(rig, dig, hr::kAfmtAviInfo0FromDigFe), 0x6Fu);
  CHECK_EQ(dig_reg(rig, dig, hr::kAfmtAviInfo3FromDigFe), 0x02000000u);
  const uint32_t ic0 = rig.at(R::HdmiInfoframeControl0, dig), ic1 = rig.at(R::HdmiInfoframeControl1, dig);
  CHECK_EQ(map.field(Fd::HdmiInfoframeControl0_HdmiAviInfoSend).take(ic0), 1);
  CHECK_EQ(map.field(Fd::HdmiInfoframeControl0_HdmiAviInfoCont).take(ic0), 1);
  CHECK_EQ(map.field(Fd::HdmiInfoframeControl1_HdmiAviInfoLine).take(ic1), 2);
  const bool audio = endpoint != kNoAudioEndpoint;
  CHECK_EQ(map.field(Fd::HdmiInfoframeControl0_HdmiAudioInfoSend).take(ic0), audio ? 1 : 0);
  CHECK_EQ(map.field(Fd::HdmiInfoframeControl1_HdmiAudioInfoLine).take(ic1), audio ? 2 : 0);
  CHECK_EQ(map.field(Fd::HdmiGc_HdmiGcAvmute).take(rig.at(R::HdmiGc, dig)), 0);
  // The deep-colour resync of the stream's PLL.
  const uint32_t code = bpc == 12 ? 2 : bpc == 10 ? 1 : 0;
  if (x.pll >= atomc::ATOM_COMBOPHY_PLL0) {
    const Fd f[] = {Fd::PhypllaPixclkResyncCntl_PhypllaDccgDeepColorCntl, Fd::PhypllbPixclkResyncCntl_PhypllbDccgDeepColorCntl,
                    Fd::PhypllcPixclkResyncCntl_PhypllcDccgDeepColorCntl, Fd::PhyplldPixclkResyncCntl_PhyplldDccgDeepColorCntl};
    const Fd chosen = f[x.pll - atomc::ATOM_COMBOPHY_PLL0];
    CHECK_EQ(map.field(chosen).take(rig.at(disp::kAmdDisplayFieldRegister[uint32_t(chosen)], 0)), code);
  } else {
    CHECK_EQ(map.field(Fd::PixclkResyncCntl_DccgDeepColorCntl0).take(rig.at(R::PixclkResyncCntl, x.pll + 1u)), code);
  }
  if (!audio) return;
  // Audio: the endpoint routed, the DTO (DTO0 on CRTC 0, phase 24000, module 148500), N / CTS sent by hardware CTS.
  CHECK_EQ(map.field(Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect).take(rig.at(R::AfmtAudioSrcControl, dig)), endpoint);
  CHECK_EQ(map.field(Fd::DccgAudioDtoSource_DccgAudioDtoSel).take(rig.at(R::DccgAudioDtoSource)), 0);
  CHECK_EQ(map.field(Fd::DccgAudioDtoSource_DccgAudioDto0SourceSel).take(rig.at(R::DccgAudioDtoSource)), 0);
  CHECK_EQ(rig.at(R::DccgAudioDtoPhase), 24000);
  CHECK_EQ(rig.at(R::DccgAudioDtoModule), 148500);
  CHECK_EQ(rig.dce.index(R::DccgAudioDtoSource), 0x016B);
  CHECK_EQ(map.field(Fd::HdmiAcrPacketControl_HdmiAcrAutoSend).take(rig.at(R::HdmiAcrPacketControl, dig)), 1);
  CHECK_EQ(map.field(Fd::HdmiAcr481_HdmiAcrN48).take(rig.at(R::HdmiAcr481, dig)), 6144);   // 48 kHz at 148.5 MHz (Tables.md 6)
  if (x.afmt_cntl) CHECK_EQ(map.field(Fd::AfmtCntl_AfmtAudioClockEn).take(rig.at(R::AfmtCntl, dig)), 1);
  CHECK_EQ(map.has(R::AfmtCntl, dig), x.afmt_cntl);
  // The packets: channel numbers 1, 2, 3..8; all channels; delay and 3 packets a line; FIFO reset, CS update and samples on.
  CHECK_EQ(hr::kAfmt60958_0Afmt60958CsChannelNumberL.take(dig_reg(rig, dig, hr::kAfmt60958_0FromDigFe)), 1);
  CHECK_EQ(hr::kAfmt60958_1Afmt60958CsChannelNumberR.take(dig_reg(rig, dig, hr::kAfmt60958_1FromDigFe)), 2);
  CHECK_EQ(dig_reg(rig, dig, hr::kAfmt60958_2FromDigFe) & 0xFFFFFF, 0x876543u);
  CHECK_EQ(hr::kAfmtAudioPacketControl2AfmtAudioChannelEnable.take(dig_reg(rig, dig, hr::kAfmtAudioPacketControl2FromDigFe)), 0xFF);
  const uint32_t hapc = dig_reg(rig, dig, hr::kHdmiAudioPacketControlFromDigFe);
  CHECK_EQ(hr::kHdmiAudioPacketControlHdmiAudioDelayEn.take(hapc), 1);
  CHECK_EQ(hr::kHdmiAudioPacketControlHdmiAudioPacketsPerLine.take(hapc), 3);
  const uint32_t apc = dig_reg(rig, dig, hr::kAfmtAudioPacketControlFromDigFe);
  CHECK_EQ(apc & ((1u << 0) | (1u << 11) | (1u << 26)), (1u << 0) | (1u << 11) | (1u << 26));
  CHECK_EQ(dig_reg(rig, dig, hr::kAfmtInfoframeControl0FromDigFe), 1u << 7);
  // The endpoint's ELD and AUDIO_ENABLED (index 0x17A8 + 4k, data 0x17A9 + 4k).
  CHECK_EQ(hr::kAzaliaEndpointIndex[endpoint], 0x17A8 + 4 * endpoint);
  CHECK_EQ(rig.dce.pin(endpoint, 0x25), 0x4Fu | (1u << 16));
  CHECK_EQ(rig.dce.pin(endpoint, 0x37), 20u | (30u << 8));
  CHECK_EQ(rig.dce.pin(endpoint, 0x28), 7u | (0x7Fu << 8) | (0x07u << 16) | (0x7Fu << 24));
  CHECK_EQ(rig.dce.pin(endpoint, 0x29), 5u | (0x04u << 8) | (0x50u << 16));
  CHECK_EQ(rig.dce.pin(endpoint, 0x54) >> 31, 1);
}

void test_engine_chips() {
  const Expect cases[] = {
      // Tonga DCE 10: DIG3_DIG_FE_CNTL 0x4D00 (DCE 10 instances 0x4A00 + n * 0x100), PPLL1, no AFMT_CNTL.
      {Chip::Tonga, 0x4D00, false, false, static_cast<uint8_t>(atomc::ATOM_PPLL1)},
      // Carrizo DCE 11.0.
      {Chip::Carrizo, 0x4D00, true, true, static_cast<uint8_t>(atomc::ATOM_PPLL1)},
      // Polaris 10 DCE 11.2: the combo PHY PLL of UNIPHY D.
      {Chip::Polaris10, 0x4D00, true, true, static_cast<uint8_t>(atomc::ATOM_COMBOPHY_PLL0 + 3)},
  };
  for (const Expect& x : cases) {
    Rig rig(standard_board(), x.chip);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    const HdmiSinkInfo sink = parse(hdmi_edid());
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &sink) == ES::Done);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(1, &state) == ES::Done);
    CHECK(state.signal == OutputSignal::Hdmi);
    CHECK_EQ(state.pll, x.pll);
    CHECK_EQ(state.bpc, 8);
    CHECK_EQ(state.audio_endpoint, 0);
    check_lit_hdmi(rig, x, 0, 8);
    // Off: samples off, info frames off, AUDIO_ENABLED 0.
    CHECK(rig.engine.disable_output(1) == ES::Done);
    if (!x.scramble_field) CHECK_EQ((rig.at(R::HdmiControl, 3) >> 1) & 1u, 1);
    CHECK_EQ(dig_reg(rig, 3, hr::kAfmtAudioPacketControlFromDigFe) & 1u, 0);
    CHECK_EQ(rig.at(R::HdmiInfoframeControl0, 3), 0);
    CHECK_EQ(rig.dce.pin(0, 0x54) >> 31, 0);
    CHECK(rig.engine.output_state(1, &state) == ES::Done);
    CHECK(!state.active && state.audio_endpoint == kNoAudioEndpoint);
    // Deep colour 12 bpc (the sink's DC_36bit): 222.75 MHz TMDS.
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &sink, 12) == ES::Done);
    CHECK(rig.engine.output_state(1, &state) == ES::Done);
    CHECK_EQ(state.bpc, 12);
    CHECK_EQ(rig.byte(kPixelRecord, 9), atomc::PIXEL_CLOCK_V7_DEEPCOLOR_RATIO_3_2);
    check_lit_hdmi(rig, x, 0, 12);
    CHECK(rig.engine.disable_output(1) == ES::Done);
    // The resync back at 8 bpc.
    if (x.pll < atomc::ATOM_COMBOPHY_PLL0) {
      disp::AmdDisplayRegisterMap map(rig.dce, disp::amd_display_register_table(identity_of(x.chip).version),
                                      disp::amd_display_default_segments(identity_of(x.chip)));
      CHECK_EQ(map.field(disp::AmdDisplayField::PixclkResyncCntl_DccgDeepColorCntl0).take(rig.at(R::PixclkResyncCntl, x.pll + 1u)), 0);
    }
    // 16 bpc: the sink lacks DC_48bit; refused before anything is written.
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &sink, 16) == ES::NotSupported);
    CHECK(rig.gpu.writes().empty());
  }
}

void test_engine_modes() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  const Expect x{Chip::Polaris10, 0x4D00, true, true, static_cast<uint8_t>(atomc::ATOM_COMBOPHY_PLL0 + 3)};
  // No sink facts: DVI mode, as before; the HDMI registers are not touched.
  rig.gpu.clear_log();
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Done);
  DisplayOutputState state;
  CHECK(rig.engine.output_state(1, &state) == ES::Done);
  CHECK(state.signal == OutputSignal::Dvi && state.audio_endpoint == kNoAudioEndpoint);
  CHECK(rig.writes(R::HdmiControl, 3).empty());
  CHECK(rig.engine.disable_output(1) == ES::Done);
  // A DVI sink (no HDMI block) on the HDMI connector: DVI mode; deep colour refused.
  CtaOptions o;
  o.vsdb = false;
  HdmiSinkInfo dvi = parse(hdmi_edid(o));
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &dvi, 10) == ES::NotSupported);
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &dvi) == ES::Done);
  CHECK(rig.engine.output_state(1, &state) == ES::Done);
  CHECK(state.signal == OutputSignal::Dvi);
  CHECK(rig.engine.disable_output(1) == ES::Done);
  // An HDMI sink without audio: HDMI mode, AVI only, no endpoint.
  o = CtaOptions{};
  o.basic_audio = false;
  o.audio_block = false;
  HdmiSinkInfo quiet = parse(hdmi_edid(o));
  const uint32_t pins_before = rig.dce.pin_writes();
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &quiet) == ES::Done);
  CHECK(rig.engine.output_state(1, &state) == ES::Done);
  CHECK(state.signal == OutputSignal::Hdmi && state.audio_endpoint == kNoAudioEndpoint);
  check_lit_hdmi(rig, x, kNoAudioEndpoint, 8);
  CHECK_EQ(rig.dce.pin_writes(), pins_before);
  CHECK(rig.engine.disable_output(1) == ES::Done);
  // The HDMI sink's maximum TMDS clock: 300 MHz takes 1080p at 12 bpc (222.75) but not 2160p30 at 12 bpc (445.5); a sink without a
  // maximum is held to 165 MHz (10 bpc 1080p, 185.6 MHz, refused).
  HdmiSinkInfo sink = parse(hdmi_edid());
  DisplayOutputMode uhd = mode_1080p();
  uhd.pixel_clock_khz = 297000;
  CHECK(rig.engine.enable_output(1, 0, uhd, surface_1080p(0x100000), &sink, 12) == ES::NotSupported);
  CHECK(rig.engine.enable_output(1, 0, uhd, surface_1080p(0x100000), &sink) == ES::Done);
  CHECK(rig.engine.disable_output(1) == ES::Done);
  o = CtaOptions{};
  o.vsdb_length = 6;
  o.deep_color = 0x70;
  HdmiSinkInfo nomax = parse(hdmi_edid(o));
  CHECK(nomax.deep_color_30 && nomax.max_tmds_khz == 0);
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &nomax, 10) == ES::NotSupported);
  // Above 340 MHz even when the sink allows 600: not offered (HDMI 2.0 rates).
  o = CtaOptions{};
  o.max_tmds_5mhz = 120;
  o.forum = true;
  HdmiSinkInfo fast = parse(hdmi_edid(o));
  DisplayOutputMode big = mode_1080p();
  big.pixel_clock_khz = 594000;
  CHECK(rig.engine.enable_output(1, 0, big, surface_1080p(0x100000), &fast) == ES::NotSupported);
  // The helper agrees: HDMI connector, HDMI sink.
  DisplayConnector hdmi_connector;
  hdmi_connector.type = amd_atom::AtomConnectorType::HdmiA;
  hdmi_connector.uniphy = true;
  OutputSignal s = OutputSignal::Dvi;
  CHECK(output_signal(hdmi_connector, 148500, &sink, 8, &s) == ES::Done && s == OutputSignal::Hdmi);
  CHECK(output_signal(hdmi_connector, 148500, &sink, 9, &s) == ES::BadArgument);
  CHECK(output_signal(hdmi_connector, 0, &sink, 8, &s) == ES::BadArgument);
  // A DVI connector with an HDMI sink stays DVI (and refuses deep colour).
  DisplayConnector dvi_connector = hdmi_connector;
  dvi_connector.type = amd_atom::AtomConnectorType::DviD;
  CHECK(output_signal(dvi_connector, 148500, &sink, 8, &s) == ES::Done && s == OutputSignal::Dvi);
  CHECK(output_signal(dvi_connector, 148500, &sink, 10, &s) == ES::NotSupported);
  CHECK(output_signal(hdmi_connector, 148500, nullptr, 8, &s) == ES::Done && s == OutputSignal::Dvi);
  CHECK(output_signal_name(OutputSignal::Hdmi)[0] == 'H');
}

void test_endpoints() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  const HdmiSinkInfo sink = parse(hdmi_edid());
  // Endpoint 0 reports no connectivity (PORT_CONNECTIVITY 1): the HDMI stream takes endpoint 1.
  rig.dce.pin(0, 0x56) = 1u << 30;
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &sink) == ES::Done);
  DisplayOutputState state;
  CHECK(rig.engine.output_state(1, &state) == ES::Done);
  CHECK_EQ(state.audio_endpoint, 1);
  CHECK_EQ(rig.dce.pin(1, 0x54) >> 31, 1);
  CHECK_EQ(rig.dce.pin(0, 0x54) >> 31, 0);
  CHECK(rig.engine.disable_output(1) == ES::Done);
  // Every endpoint disconnected: the stream lights without audio.
  for (uint32_t e = 0; e < hr::kAzaliaEndpoints; ++e) rig.dce.pin(e, 0x56) = 1u << 30;
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &sink) == ES::Done);
  CHECK(rig.engine.output_state(1, &state) == ES::Done);
  CHECK(state.signal == OutputSignal::Hdmi && state.audio_endpoint == kNoAudioEndpoint);
  CHECK(rig.engine.disable_output(1) == ES::Done);
  // Two HDMI streams take two endpoints (a board with HDMI on UNIPHY D and F).
  Board b;
  b.paths = {{kDfp1, 0x310C, kUniphyD, kHpdGpio[0], 0x90}, {kDfp2, 0x310C, kUniphyF, kHpdGpio[1], 0x91}};
  Rig two(b);
  CHECK(two.open());
  CHECK(two.engine.start() == ES::Done);
  CHECK(two.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000), &sink) == ES::Done);
  CHECK(two.engine.enable_output(1, 1, mode_1080p(), surface_1080p(0x900000), &sink) == ES::Done);
  DisplayOutputState a, c;
  CHECK(two.engine.output_state(0, &a) == ES::Done);
  CHECK(two.engine.output_state(1, &c) == ES::Done);
  CHECK_EQ(a.audio_endpoint, 0);
  CHECK_EQ(c.audio_endpoint, 1);
  // The second stream's DTO source is its CRTC (1) after it lit.
  disp::AmdDisplayRegisterMap map(two.dce, disp::amd_display_register_table(identity_of(Chip::Polaris10).version),
                                  disp::amd_display_default_segments(identity_of(Chip::Polaris10)));
  CHECK_EQ(map.field(disp::AmdDisplayField::DccgAudioDtoSource_DccgAudioDto0SourceSel).take(two.at(R::DccgAudioDtoSource)), 1);
  // Endpoint 0 freed by the first output goes to the next one lit.
  CHECK(two.engine.disable_output(0) == ES::Done);
  CHECK(two.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000), &sink) == ES::Done);
  CHECK(two.engine.output_state(0, &a) == ES::Done);
  CHECK_EQ(a.audio_endpoint, 0);
}

void test_direct_failures() {
  // AmdPolarisHdmi over a map: bad arguments and endpoints the part lacks.
  Rig rig;
  CHECK(rig.open());
  const disp::AmdDisplayIdentity id = identity_of(Chip::Polaris10);
  disp::AmdDisplayRegisterMap map(rig.dce, disp::amd_display_register_table(id.version), disp::amd_display_default_segments(id));
  AmdPolarisHdmi hdmi(map, id);
  CHECK(hdmi.endpoint_count() >= 1 && hdmi.endpoint_count() <= hr::kAzaliaEndpoints);
  uint32_t v = 0;
  CHECK(!hdmi.endpoint_read(hr::kAzaliaEndpoints, 0x25, &v));
  CHECK(!hdmi.endpoint_write(0, 0x4000, 0));   // beyond the 14-bit index
  CHECK(!hdmi.endpoint_connected(hr::kAzaliaEndpoints));
  CHECK(hdmi.disable_audio(hr::kAzaliaEndpoints) == HdmiStatus::NoEndpoint);
  HdmiStreamSetup s;
  s.dig = 3;
  s.pll = static_cast<uint8_t>(atomc::ATOM_COMBOPHY_PLL0 + 3);
  s.pixel_clock_khz = 148500;
  rig.gpu.clear_log();
  s.bpc = 9;
  CHECK(hdmi.enable_stream(s, false) == HdmiStatus::BadArgument);
  s.bpc = 8;
  s.pixel_clock_khz = 0;
  CHECK(hdmi.enable_stream(s, false) == HdmiStatus::BadArgument);
  s.pixel_clock_khz = 594000;   // TMDS above 340 MHz
  CHECK(hdmi.enable_stream(s, false) == HdmiStatus::BadArgument);
  CHECK(rig.gpu.writes().empty());
  s.pixel_clock_khz = 148500;
  // A DIG the version lacks.
  s.dig = 40;
  CHECK(hdmi.enable_stream(s, false) == HdmiStatus::MissingRegister);
  s.dig = 3;
  // A PLL that is no combo PHY PLL on DCE 11.2.
  s.pll = static_cast<uint8_t>(atomc::ATOM_PPLL1);
  CHECK(hdmi.enable_stream(s, false) == HdmiStatus::BadArgument);
  s.pll = static_cast<uint8_t>(atomc::ATOM_COMBOPHY_PLL0 + 3);
  CHECK(hdmi.enable_stream(s, false) == HdmiStatus::Done);
  const HdmiSinkInfo sink = parse(hdmi_edid());
  CHECK(hdmi.enable_audio(s, hr::kAzaliaEndpoints, sink, false) == HdmiStatus::NoEndpoint);
  HdmiStreamSetup zero = s;
  zero.pixel_clock_khz = 0;
  CHECK(hdmi.enable_audio(zero, 0, sink, false) == HdmiStatus::BadArgument);
  CHECK(hdmi.enable_audio(s, 0, sink, false) == HdmiStatus::Done);
  CHECK(hdmi.disable_audio(0) == HdmiStatus::Done);
  CHECK(hdmi.disable_stream(s) == HdmiStatus::Done);
  // DCE 10: a combo PHY PLL is no pixel PLL there.
  Rig tonga(standard_board(), Chip::Tonga);
  CHECK(tonga.open());
  const disp::AmdDisplayIdentity tid = identity_of(Chip::Tonga);
  disp::AmdDisplayRegisterMap tmap(tonga.dce, disp::amd_display_register_table(tid.version), disp::amd_display_default_segments(tid));
  AmdPolarisHdmi thdmi(tmap, tid);
  CHECK(thdmi.enable_stream(s, false) == HdmiStatus::BadArgument);
  s.pll = static_cast<uint8_t>(atomc::ATOM_PPLL2);
  CHECK(thdmi.enable_stream(s, false) == HdmiStatus::Done);
  CHECK(thdmi.disable_stream(s) == HdmiStatus::Done);
  // The engine before start.
  Rig cold;
  CHECK(cold.open());
  CHECK(cold.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000), &sink) == ES::NotStarted);
}

void test_threads() {
  // Two HDMI connectors lit and darkened from two threads each, while a fifth reads the states: the endpoints stay distinct.
  Board b;
  b.paths = {{kDfp1, 0x310C, kUniphyD, kHpdGpio[0], 0x90}, {kDfp2, 0x310C, kUniphyF, kHpdGpio[1], 0x91}};
  Rig rig(b);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  const HdmiSinkInfo sink = parse(hdmi_edid());
  std::atomic<bool> stop{false};
  std::atomic<int> lit{0};
  const auto worker = [&](uint32_t connector) {
    for (int i = 0; i < 25; ++i) {
      const ES e = rig.engine.enable_output(connector, connector, mode_1080p(), surface_1080p(0x100000 + 0x800000 * connector), &sink);
      if (e == ES::Done) {
        ++lit;
        (void)rig.engine.disable_output(connector);
      }
    }
  };
  std::thread reader([&] {
    while (!stop) {
      DisplayOutputState a, c;
      if (rig.engine.output_state(0, &a) == ES::Done && rig.engine.output_state(1, &c) == ES::Done && a.active && c.active) {
        CHECK(a.audio_endpoint != c.audio_endpoint);
      }
    }
  });
  std::thread t0(worker, 0), t1(worker, 0), t2(worker, 1), t3(worker, 1);
  t0.join();
  t1.join();
  t2.join();
  t3.join();
  stop = true;
  reader.join();
  CHECK(lit.load() >= 50);
  DisplayOutputState a;
  CHECK(rig.engine.output_state(0, &a) == ES::Done && !a.active);
}

}  // namespace

int main() {
  test_parse();
  test_parse_truncation_and_flips();
  test_values();
  test_engine_chips();
  test_engine_modes();
  test_endpoints();
  test_direct_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdPolarisHdmiTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisHdmiTest: all passed\n");
  return 0;
}
