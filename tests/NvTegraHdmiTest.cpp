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

// Host test of the Tegra20-124 HDMI block (Tegra.md 4.2, 5.6, 12.8, 12.10, 14.2, 15.1, 16) and of the infoframe packing: the generated TMDS tables against
// literal rows of Tegra.Tables.md, the N/CTS search (the HDMI specification's values where it has them, and the AVAL and rounding properties), the FS
// windows, the timing arithmetic; the enable sequence as exact register values against tests/FakeNvTegraHdmi.hpp and the display model, on Tegra124
// (HDA, HBR, peak current), Tegra30 and Tegra20 (S/PDIF, fuse in LANE_DRIVE_CURRENT, the DC operating point); DVI sinks and the fall back to DVI; the
// CODEC_SCRATCH0 interrupt with valid and invalid formats; every power failure undone; the SOR_PWR timeout; disable, suspend and resume.
//
// Run: tests/run_host_tests.sh NvTegraHdmiTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeNvTegraDisplayBoard.hpp"
#include "FakeNvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Soc = NvTegraSoc;
using RS = driver::ResourceStatus;

constexpr uint32_t kHdmiLine = 107;

// A display board with the HDMI block's node, its model and the block.
struct HdmiBoard {
  FakeNvTegraDisplayBoard display;
  FakeNvTegraHdmi model{&display.log};
  driver::PlatformDevice node;
  NvTegraHdmi hdmi;
  NvTegraHdmi::Config config;
  int clocks = 0;

  explicit HdmiBoard(Soc soc, bool interrupts = false, NvTegraHdmiAudioSource source = NvTegraHdmiAudioSource::Auto) : display(soc) {
    using RefKind = driver::PlatformReferenceKind;
    node = FakePlatformBus::make("hdmi@54280000", "nvidia,tegra124-hdmi");
    FakePlatformBus::add_range(node, "", 0x54280000, 0x40000);
    FakePlatformBus::add_interrupt(node, "", kHdmiLine);
    FakePlatformBus::add_reference(node, RefKind::Clock, "hdmi", 1, {51});
    FakePlatformBus::add_reference(node, RefKind::Clock, "parent", 1, {70});
    FakePlatformBus::add_reference(node, RefKind::Reset, "hdmi", 1, {51});
    for (const char* supply : {"hdmi", "pll", "vdd"}) FakePlatformBus::add_reference(node, RefKind::Supply, supply, 2, {1});
    auto previous = display.resources.observer;
    display.resources.observer = [this, previous](const char* call, const driver::PlatformDevice& d, const std::string& name) {
      if (previous) previous(call, d, name);
      if (strcmp(d.name.c_str(), node.name.c_str()) != 0) return;
      if (name == "hdmi" && !strcmp(call, "clock_enable")) model.set_power(++clocks > 0, model.out_of_reset);
      if (name == "hdmi" && !strcmp(call, "clock_disable")) model.set_power(--clocks > 0, model.out_of_reset);
      if (name == "hdmi" && !strcmp(call, "reset_release")) model.set_power(model.clock_on, true);
      if (name == "hdmi" && !strcmp(call, "reset_assert")) model.set_power(model.clock_on, false);
    };
    config.device = &node;
    config.soc = soc_info(soc);
    config.registers = &model;
    config.resources = &display.resources;
    config.time = &display.time;
    config.interrupts = interrupts ? &display.lines : nullptr;
    config.interrupt_number = kHdmiLine;
    config.has_interrupt = true;
    config.audio_source = source;
  }
  bool build() { return display.build() && hdmi.initialize(config); }
  bool head_on(uint32_t pipe = 0, const NvTegraMode& mode = mode_1080p()) {
    return display.dc[pipe].enable(mode, hdmi_dc_clock(uint64_t{mode.clock_khz} * 1000), NvTegraDcOutput::Hdmi) == 0;
  }
};

NvTegraHdmiSink sink_1080p(bool dvi = false) {
  NvTegraHdmiSink s;
  s.mode = mode_1080p();
  s.dvi = dvi;
  for (uint32_t i = 0; i < 20; ++i) s.eld[i] = static_cast<uint8_t>(0x10 + i);
  s.eld_size = 20;
  return s;
}

// The HDA format word of 14.2: 48 kHz base, x1, /1, 16 bits, `channels`.
uint32_t hda_word(uint32_t channels, bool base_44k1 = false, uint32_t mult = 0, uint32_t div = 0) {
  return (base_44k1 ? 0x4000u : 0) | mult << 11 | div << 8 | 1u << 4 | (channels - 1);
}

void test_tables_and_math() {
  // Tegra.Tables.md rows.
  CHECK(tables::kTegra20HdmiTmds[0].max_pixel_hz == 27000000 && tables::kTegra20HdmiTmds[0].pll0 == 0x31003010 && tables::kTegra20HdmiTmds[1].pe_current == 0x0c0c0c0c);
  CHECK(tables::kTegra30HdmiTmds[1].max_pixel_hz == 74250000 && tables::kTegra30HdmiTmds[2].pll0 == 0x01003310 && tables::kTegra30HdmiTmds[2].max_pixel_hz == UINT64_MAX);
  CHECK(tables::kTegra114HdmiTmds[3].drive_current == 0x303f3f3f && tables::kTegra114HdmiTmds[3].peak_current == 0x040f0f0f);
  CHECK(tables::kTegra124HdmiTmds[2].max_pixel_hz == 148500000 && tables::kTegra124HdmiTmds[2].drive_current == 0x1f1f1f1f);
  // Chips.
  CHECK(hdmi_chip(Soc::Tegra210) == nullptr && hdmi_chip(Soc::Tegra186) == nullptr && hdmi_chip(Soc::Tegra264) == nullptr);
  CHECK(hdmi_chip(Soc::Tegra132) == hdmi_chip(Soc::Tegra124));
  const NvTegraHdmiChip& t20 = *hdmi_chip(Soc::Tegra20);
  const NvTegraHdmiChip& t30 = *hdmi_chip(Soc::Tegra30);
  const NvTegraHdmiChip& t114 = *hdmi_chip(Soc::Tegra114);
  CHECK(!t20.has_hda && !t20.has_hbr && !t20.has_peak_current && t20.fuse_register == 0x07e && t20.fuse_value == 0x80000000u);
  CHECK(t30.has_hda && !t30.has_hbr && !t30.has_peak_current && t30.fuse_register == 0x07e);
  CHECK(t114.has_hda && t114.has_hbr && t114.has_peak_current && t114.fuse_register == 0x0d2);
  // Row choice: pixel clock <= row clock.
  CHECK(&hdmi_tmds(t30, 27000000) == &tables::kTegra30HdmiTmds[0]);
  CHECK(&hdmi_tmds(t30, 27000001) == &tables::kTegra30HdmiTmds[1]);
  CHECK(&hdmi_tmds(t30, 74250000) == &tables::kTegra30HdmiTmds[1]);
  CHECK(&hdmi_tmds(t30, 74250001) == &tables::kTegra30HdmiTmds[2]);
  CHECK(&hdmi_tmds(t30, 600000000) == &tables::kTegra30HdmiTmds[2]);
  // N/CTS: the HDMI specification's recommended values where the AVAL rule allows them.
  Optional<NvTegraHdmiAcr> a = hdmi_acr(48000, 148500000);
  CHECK(a.has_value() && a.value().n == 6144 && a.value().cts == 148500 && a.value().aval == 24000);
  a = hdmi_acr(32000, 74250000);
  CHECK(a.has_value() && a.value().n == 4096 && a.value().cts == 74250 && a.value().aval == 24000);
  a = hdmi_acr(48000, 27000000);
  CHECK(a.has_value() && a.value().n == 6144 && a.value().cts == 27000);
  a = hdmi_acr(192000, 148500000);
  CHECK(a.has_value() && a.value().n == 24576 && a.value().cts == 148500);
  // 44.1 kHz: N must make 24 MHz * N / (128 fs) whole (a multiple of 147), so the spec's 6272 is not taken.
  a = hdmi_acr(44100, 148500000);
  CHECK(a.has_value() && a.value().n == 4704 && a.value().cts == 123750 && a.value().aval == 20000);
  a = hdmi_acr(176400, 74250000);
  CHECK(a.has_value() && a.value().n == 18816 && a.value().cts == 61875 && a.value().aval == 20000);
  // An inexact clock: the least rounding error.
  a = hdmi_acr(44100, 25175000);
  CHECK(a.has_value() && a.value().n == 4410 && a.value().cts == 19668 && a.value().aval == 18750);
  // Properties over every rate and some clocks: AVAL exact, N in the window, CTS the rounded ideal.
  const uint64_t clocks[] = {25175000, 27000000, 54000000, 65000000, 74250000, 108000000, 148500000, 154000000, 297000000};
  for (uint32_t rate : kHdmiAudioRateHz) {
    for (uint64_t pclk : clocks) {
      a = hdmi_acr(rate, pclk);
      CHECK(a.has_value());
      if (!a.has_value()) continue;
      const uint64_t afreq = uint64_t{128} * rate;
      CHECK(uint64_t{a.value().aval} * afreq == uint64_t{24000000} * a.value().n);
      CHECK(a.value().n >= afreq / 1500 && a.value().n <= afreq / 300);
      const uint64_t lhs = uint64_t{a.value().cts} * afreq, rhs = pclk * a.value().n;
      CHECK((lhs > rhs ? lhs - rhs : rhs - lhs) <= afreq / 2 + 1);
    }
  }
  CHECK(!hdmi_acr(0, 148500000).has_value() && !hdmi_acr(48000, 0).has_value());
  CHECK(!hdmi_acr(48000, 0x100000000ull).has_value());
  CHECK(!hdmi_acr(44101, 148500000).has_value());   // no N in afreq / 1500 .. afreq / 300 makes AVAL whole
  // Rates and FS windows: eight_half = 8 x 216 MHz / (128 f).
  CHECK(hdmi_audio_rate_index(48000).value() == 2 && hdmi_audio_rate_index(192000).value() == 6 && !hdmi_audio_rate_index(22050).has_value());
  CHECK(hdmi_audio_fs(0) == ((421u - 9) | (421u + 9) << 16));   // 32 kHz
  CHECK(hdmi_audio_fs(1) == ((306u - 9) | (306u + 9) << 16));   // 44.1 kHz
  CHECK(hdmi_audio_fs(2) == ((281u - 9) | (281u + 9) << 16));   // 48 kHz
  CHECK(hdmi_audio_fs(3) == ((153u - 6) | (153u + 6) << 16));   // 88.2 kHz
  CHECK(hdmi_audio_fs(4) == ((140u - 6) | (140u + 6) << 16));   // 96 kHz
  CHECK(hdmi_audio_fs(5) == ((76u - 2) | (76u + 2) << 16));     // 176.4 kHz
  CHECK(hdmi_audio_fs(6) == ((70u - 2) | (70u + 2) << 16));     // 192 kHz
  // Timing arithmetic of 1080p: blanking 280, hsw 44, hbp 148.
  CHECK(hdmi_max_ac_packet(mode_1080p()) == 6);
  CHECK(hdmi_pulse2_start(mode_1080p()).value() == 183);
  NvTegraMode m = mode_1080p();
  m.htotal = m.hdisplay + 70;
  m.hsync_start = m.hdisplay + 2;
  m.hsync_end = m.hdisplay + 4;
  CHECK(hdmi_max_ac_packet(m) == 0);
  m.htotal = m.hsync_end + 4;   // hsw 2 + hbp 4 + 1 < 10
  CHECK(!hdmi_pulse2_start(m).has_value());
  m = mode_1080p();
  m.htotal = 1920 + 74 + 32 * 40;
  m.hsync_end = m.htotal - 148;
  CHECK(hdmi_max_ac_packet(m) == 31);   // saturated at the field
  CHECK(hdmi_refclk(148500000) == (148u << 8));
  CHECK(hdmi_refclk(25175000) == (25u << 8));
  const NvTegraDcClock c = hdmi_dc_clock(148500000);
  CHECK(c.dc_hz == 148500000 && c.parent_hz == 148500000 && c.shift_divider == 0);
}

void test_infoframes() {
  NvTegraInfoframe f = audio_infoframe(2);
  CHECK(f.size == 14 && f.bytes[0] == 0x84 && f.bytes[1] == 1 && f.bytes[2] == 10 && f.bytes[4] == 1 && f.bytes[3] == 0x70 && infoframe_checksum_ok(f));
  CHECK(infoframe_header_word(f) == 0x000a0184 && infoframe_subpacks(f) == 2);
  CHECK(infoframe_subpack_low(f, 0) == 0x00000170 && infoframe_subpack_high(f, 0) == 0);
  CHECK(infoframe_subpack_low(f, 1) == 0 && infoframe_subpack_high(f, 1) == 0 && infoframe_subpack_low(f, 7) == 0);
  CHECK(audio_infoframe(0).bytes[4] == 0 && audio_infoframe(8).bytes[4] == 7 && audio_infoframe(9).bytes[4] == 0);
  f = stereo_vendor_infoframe();
  CHECK(f.size == 9 && infoframe_header_word(f) == 0x00050181 && f.bytes[3] == 0x2a && infoframe_checksum_ok(f));
  CHECK(infoframe_subpacks(f) == 1 && infoframe_subpack_low(f, 0) == 0x000c032a && infoframe_subpack_high(f, 0) == 0x40);
  f = avi_infoframe(mode_1080p(), 0);
  CHECK(f.size == 17 && f.bytes[0] == 0x82 && f.bytes[1] == 2 && f.bytes[2] == 13 && infoframe_checksum_ok(f));
  CHECK(f.bytes[7] == 16);   // PB4: VIC 16
  CHECK(infoframe_subpacks(f) == 2);
  CHECK(infoframe_subpack_low(f, 0) == (uint32_t{f.bytes[3]} | uint32_t{f.bytes[4]} << 8 | uint32_t{f.bytes[5]} << 16 | uint32_t{f.bytes[6]} << 24));
  CHECK(infoframe_subpack_high(f, 1) == (uint32_t{f.bytes[14]} | uint32_t{f.bytes[15]} << 8 | uint32_t{f.bytes[16]} << 16));
  // Payload limits: 27 bytes fit, 28 do not.
  uint8_t data[28] = {};
  CHECK(make_infoframe(0x83, 1, ConstByteView(data).first(27)).has_value());
  CHECK(!make_infoframe(0x83, 1, ConstByteView(data)).has_value());
  const Optional<NvTegraInfoframe> big = make_infoframe(0x83, 1, ConstByteView(data).first(27));
  CHECK(big.has_value() && infoframe_subpacks(big.value()) == 4 && infoframe_checksum_ok(big.value()));
  // Every single-bit flip of a frame breaks its checksum.
  NvTegraInfoframe a = audio_infoframe(6);
  for (uint32_t i = 0; i < a.size; ++i) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      NvTegraInfoframe flipped = a;
      flipped.bytes[i] ^= static_cast<uint8_t>(1u << bit);
      CHECK(!infoframe_checksum_ok(flipped));
    }
  }
}

void test_enable_tegra124() {
  HdmiBoard b(Soc::Tegra124);
  CHECK(b.build());
  FakeNvTegraHdmi& h = b.model;
  FakeNvTegraDisplay& d = b.display.display;
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == E::kEinval);   // the head is off
  CHECK(!h.clock_on && !b.display.log.contains("supply_enable hdmi@54280000 hdmi"));
  CHECK(b.head_on());
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
  CHECK(b.hdmi.enabled() && !b.hdmi.dvi() && !b.hdmi.audio_enabled() && std::string(b.hdmi.status()) == "running (HDMI)");
  CHECK(h.violation_count() == 0 && d.clean());
  // Power order (15.1) and supplies (4.2).
  CHECK(b.display.log.in_order({"supply_enable hdmi@54280000 hdmi", "supply_enable hdmi@54280000 pll", "supply_enable hdmi@54280000 vdd",
                                "clock_enable hdmi@54280000 hdmi", "delay 1000", "reset_release hdmi@54280000 hdmi", "clock_set_rate hdmi@54280000 hdmi 148500000"}));
  CHECK(!b.display.log.contains("set_operating_point dc@54200000 148500000 0"));   // Tegra20/30 only
  // Step 1.
  CHECK(h.reg(0x0ce) == 1 && h.reg(0x0cd) == 1);
  // Step 2: PDBG cleared, 10 us, PWR cleared.
  CHECK(b.display.log.in_order({"h 0x57 0x0", "delay 10", "h 0x57 0x0"}));
  // Steps 3, 4 on the head.
  CHECK(d.reg(0, 0x405) == 1 && d.reg(0, 0x430) == 0x8 && d.reg(0, 0x400) == 0x1000);
  CHECK(d.reg(0, 0x415) == 0x180 && d.reg(0, 0x416) == (191u << 16 | 183));
  // Steps 5-7.
  CHECK(h.reg(0x046) == 0x82000210 && h.reg(0x097) == 0x2 && h.reg(0x095) == (148u << 8));
  // Step 8: no rate known yet, so no audio set-up; the ELD.
  CHECK(!h.written(0x08c) && !h.written(0x0ac));
  CHECK(h.eld_writes.size() == 96 && h.eld_writes[0] == 0x10 && h.eld_writes[19] == (19u << 8 | 0x23) && h.eld_writes[20] == (20u << 8) &&
        h.eld_writes[95] == (95u << 8));
  CHECK(h.reg(0x0bd) == 3);
  // Step 9.
  CHECK(h.reg(0x044) == 0x40060038);
  // Step 10: AVI (2 subpacks) and audio (1 subpack) frames, no GENERIC (not stereo).
  const NvTegraInfoframe avi = avi_infoframe(mode_1080p(), 0);
  CHECK(h.reg(0x025) == infoframe_header_word(avi) && h.reg(0x026) == infoframe_subpack_low(avi, 0) && h.reg(0x029) == infoframe_subpack_high(avi, 1));
  CHECK(h.reg(0x020) == 0x000a0184 && h.reg(0x021) == 0x00000170 && h.reg(0x022) == 0);
  CHECK(!h.written(0x02c) && h.write_count(0x021) == 1);
  // Step 11: TMDS row 3 of Tegra124 (148.5 MHz), the fuse bit, peak current.
  CHECK(h.reg(0x057) == 0x01003310 && h.reg(0x058) == 0x10300000 && h.reg(0x099) == 0x0a0a0a0a && h.reg(0x07e) == 0x1f1f1f1f);
  CHECK(h.reg(0x0d2) == 0x80000000u && h.written(0x0d1) && h.reg(0x0d1) == 0);
  // Steps 12-16.
  CHECK(h.reg(0x05f) == 0x8800 && h.reg(0x060) == 0x80a001 && h.reg(0x068) == 0x80a001);
  CHECK(h.reg(0x05a) == 0x02201000);
  CHECK(h.writes_of(0x055) == std::vector<uint32_t>({0x80000001u, 0x1u}));
  CHECK(h.reg(0x003) == 0x171);
  CHECK(h.writes_of(0x001) == std::vector<uint32_t>({0, 1, 0}) && h.reg(0x002) == 0xe);
  // Step 17: HDMI_ENABLE committed; the frames enabled; no audio yet.
  CHECK(d.active(0, 0x402) & 0x40000000u);
  CHECK(h.reg(0x023) == 1 && h.reg(0x01e) == 1 && (h.reg(0x02a) & 0x10000) == 0);
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == E::kEbusy);
  CHECK(b.hdmi.set_audio_params(48000, 2) == E::kEopnotsupp);

  // The HDA codec announces 48 kHz, 2 channels (14.2): polled, as no line is attached.
  CHECK(!b.hdmi.interrupt_driven());
  h.poke(0x0ba, 0x40000000u | hda_word(2));
  CHECK(h.raise(1));
  b.hdmi.poll();
  CHECK(h.reg(0x0cc) == 0 && b.hdmi.scratch_events() == 1);
  CHECK(b.hdmi.sample_rate() == 48000 && b.hdmi.channels() == 2 && b.hdmi.audio_enabled());
  CHECK(h.reg(0x0ac) == 0x20000000u);                  // AUTO | INJECT_NULLSMPL
  CHECK(h.reg(0x08b) == (0xc0u << 24 | 6));
  CHECK(h.reg(0x0ae) == 0x08000000u);                  // HBR
  CHECK(h.reg(0x082) == hdmi_audio_fs(0) && h.reg(0x088) == hdmi_audio_fs(6));
  CHECK(h.writes_of(0x08c) == std::vector<uint32_t>({0x01100000u | 6143, 0x01000000u | 6143}));
  CHECK(h.reg(0x039) == (6144u | 0x80000000u) && h.reg(0x038) == 148500u << 8 && h.reg(0x035) == 0);
  CHECK(h.reg(0x04f) == (1u | 2u | 1u << 16));
  CHECK(h.reg(0x0c3) == 24000 && !h.written(0x0bf));   // AVAL_0480
  CHECK(h.reg(0x02a) == 0x10000 && h.reg(0x01e) == 1);
  // 44.1 kHz x 2 / 1 = 88.2 kHz, 6 channels.
  h.poke(0x0ba, 0x40000000u | hda_word(6, true, 1, 0));
  CHECK(h.raise(1));
  b.hdmi.poll();
  CHECK(b.hdmi.sample_rate() == 88200 && b.hdmi.channels() == 6 && h.reg(0x0c1) == hdmi_acr(88200, 148500000).value().aval);
  CHECK(h.reg(0x0ac) == 0 && h.reg(0x021) == infoframe_subpack_low(audio_infoframe(6), 0));
  // 48 kHz x 2 / 3 = 32 kHz: the corrected decode (16) gives 32 kHz, not 0.
  h.poke(0x0ba, 0x40000000u | hda_word(2, false, 1, 2));
  CHECK(h.raise(1));
  b.hdmi.poll();
  CHECK(b.hdmi.sample_rate() == 32000 && b.hdmi.audio_enabled() && h.reg(0x0bf) == 24000);
  // A rate HDMI does not carry (48 kHz / 2): the audio stops.
  h.poke(0x0ba, 0x40000000u | hda_word(2, false, 0, 1));
  CHECK(h.raise(1));
  b.hdmi.poll();
  CHECK(b.hdmi.sample_rate() == 24000 && !b.hdmi.audio_enabled() && (h.reg(0x02a) & 0x10000) == 0);
  // Not valid: the audio and its infoframe stop.
  h.poke(0x0ba, 0x40000000u | hda_word(2));
  CHECK(h.raise(1));
  b.hdmi.poll();
  CHECK(b.hdmi.audio_enabled());
  h.poke(0x0ba, hda_word(2));
  CHECK(h.raise(1));
  b.hdmi.poll();
  CHECK(!b.hdmi.audio_enabled() && h.reg(0x01e) == 0 && h.reg(0x023) == 1);
  // Other status bits are cleared and do nothing.
  const uint64_t events = b.hdmi.scratch_events();
  CHECK(!h.raise(0x8));
  b.hdmi.poll();
  CHECK(h.reg(0x0cc) == 0 && b.hdmi.scratch_events() == events);

  // Disable (12.8): HDMI_ENABLE off and committed, frames and audio off, interrupts off, then the power (15.1).
  b.display.log.clear();
  CHECK(b.hdmi.disable() == 0 && !b.hdmi.enabled());
  CHECK((d.active(0, 0x402) & 0x40000000u) == 0);
  CHECK(h.reg(0x023) == 0 && h.reg(0x01e) == 0 && (h.reg(0x02a) & 0x10000) == 0 && h.reg(0x0ce) == 0 && h.reg(0x0cd) == 0);
  CHECK(b.display.log.in_order({"reset_assert hdmi@54280000 hdmi", "delay 1000", "clock_disable hdmi@54280000 hdmi", "supply_disable hdmi@54280000 vdd",
                                "supply_disable hdmi@54280000 pll", "supply_disable hdmi@54280000 hdmi"}));
  CHECK(!h.clock_on && b.display.resources.supply_count(b.node, "hdmi") == 0 && h.violation_count() == 0);
  CHECK(b.hdmi.disable() == E::kEinval);
  // Enabled again with the rate it knows: the audio is set up at enable (step 8).
  h.poke(0x0ba, 0x40000000u | hda_word(2));
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
  CHECK(b.hdmi.audio_enabled() && h.reg(0x0c3) == 24000);
  CHECK(b.hdmi.disable() == 0);
  CHECK(b.display.dc[0].disable() == 0 && d.clean() && h.violation_count() == 0);
}

void test_interrupt_line_and_head_b() {
  HdmiBoard b(Soc::Tegra114, true);
  CHECK(b.build());
  FakeNvTegraHdmi& h = b.model;
  CHECK(b.head_on(1));
  NvTegraHdmiSink s = sink_1080p();
  s.stereo = true;
  CHECK(b.hdmi.enable(b.display.dc[1], s) == 0);
  CHECK(b.hdmi.interrupt_driven() && b.display.lines.attached(kHdmiLine) == 1);
  CHECK(h.reg(0x097) == 0x3);   // DISPLAYB | LIMITED
  CHECK((b.display.display.active(1, 0x402) & 0x40000000u) && (b.display.display.active(0, 0x402) & 0x40000000u) == 0);
  // The stereo vendor frame through GENERIC, enabled.
  CHECK(h.reg(0x02c) == 0x00050181 && h.reg(0x02d) == 0x000c032a && h.reg(0x02e) == 0x40 && (h.reg(0x02a) & 1) == 1);
  // TMDS on Tegra114 at 148.5 MHz: row 3, peak current 0.
  CHECK(h.reg(0x057) == 0x01003310 && h.reg(0x0d1) == 0);
  // The line: the fast routine clears the status and (no thread here) the work runs on poll().
  h.poke(0x0ba, 0x40000000u | hda_word(2));
  CHECK(h.raise(1));
  CHECK(b.display.lines.raise(kHdmiLine));
  CHECK(h.reg(0x0cc) == 0 && !b.hdmi.audio_enabled());
  b.hdmi.poll();
  CHECK(b.hdmi.audio_enabled() && b.hdmi.scratch_events() == 1);
  CHECK(!b.display.lines.raise(kHdmiLine));   // nothing pending: not this device's
  CHECK(b.hdmi.disable() == 0);
  CHECK(b.display.lines.attached(kHdmiLine) == 0 && (h.reg(0x02a) & 1) == 0);
  // A 720x576 mode goes out with full range (16).
  NvTegraMode sd;
  sd.clock_khz = 27000;
  sd.hdisplay = 720; sd.hsync_start = 732; sd.hsync_end = 796; sd.htotal = 864;
  sd.vdisplay = 576; sd.vsync_start = 581; sd.vsync_end = 586; sd.vtotal = 625;
  sd.hsync_negative = sd.vsync_negative = true;
  CHECK(b.display.dc[1].disable() == 0);
  CHECK(b.head_on(1, sd));
  s.mode = sd;
  s.stereo = false;
  CHECK(b.hdmi.enable(b.display.dc[1], s) == 0);
  CHECK(h.reg(0x097) == 0x1 && h.reg(0x003) == (0x171u | 0x1000 | 0x2000) && h.reg(0x057) == 0x01003010);
  CHECK(h.reg(0x044) == (56u | 2u << 16 | 0x40000000u));   // blanking 144: (144 - 74) / 32 = 2
  CHECK(b.hdmi.disable() == 0 && b.display.dc[1].disable() == 0 && h.violation_count() == 0);
}

void test_tegra20_spdif() {
  HdmiBoard b(Soc::Tegra20);
  CHECK(b.build());
  FakeNvTegraHdmi& h = b.model;
  CHECK(b.hdmi.set_audio_params(0, 2) == E::kEinval && b.hdmi.set_audio_params(48000, 0) == E::kEinval && b.hdmi.set_audio_params(48000, 9) == E::kEinval);
  CHECK(b.hdmi.set_audio_params(48000, 2) == 0);
  CHECK(b.head_on());
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
  CHECK(b.display.log.contains("set_operating_point dc@54200000 148500000 0"));
  CHECK(b.hdmi.audio_enabled() && !b.hdmi.dvi());
  CHECK(h.reg(0x08b) == (0xc0u << 24 | 6) && !h.written(0x0ac) && !h.written(0x0ae) && !h.written(0x0c3));   // no HDA, no HBR, no AVAL
  CHECK(h.eld_writes.empty() && !h.written(0x0bd));
  CHECK(h.reg(0x039) == (6144u | 0x80000000u));
  // Tegra20 TMDS: the second row, the fuse bit in LANE_DRIVE_CURRENT, no peak current.
  CHECK(h.reg(0x057) == 0x31003110 && h.reg(0x07e) == 0x8f0f0f0fu && !h.written(0x0d1) && !h.written(0x0d2));
  // New hw_params on the running output.
  CHECK(b.hdmi.set_audio_params(44100, 2) == 0 && h.reg(0x039) == (4704u | 0x80000000u) && b.hdmi.audio_enabled());
  CHECK(b.hdmi.set_audio_params(22050, 2) == E::kEinval && !b.hdmi.audio_enabled());
  CHECK(b.hdmi.disable() == 0);
  // A rate HDMI does not carry at enable: the output falls back to DVI (12.8 step 8) ...
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
  CHECK(b.hdmi.dvi() && std::string(b.hdmi.status()) == "running (DVI)" && h.reg(0x044) == 0x00060038);
  CHECK(h.reg(0x023) == 0);
  // ... and becomes HDMI when a rate with N/CTS comes.
  CHECK(b.hdmi.set_audio_params(32000, 2) == 0);
  CHECK(!b.hdmi.dvi() && b.hdmi.audio_enabled() && h.reg(0x044) == 0x40060038 && h.reg(0x023) == 1 && h.reg(0x01e) == 1);
  CHECK(std::string(b.hdmi.status()) == "running (HDMI)");
  CHECK(b.hdmi.disable() == 0 && b.display.dc[0].disable() == 0 && h.violation_count() == 0);
}

void test_tegra20_hda_source_and_dvi() {
  HdmiBoard b(Soc::Tegra20, false, NvTegraHdmiAudioSource::Hda);
  CHECK(b.build());
  CHECK(b.hdmi.set_audio_params(48000, 2) == 0);
  CHECK(b.head_on());
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
  CHECK(b.hdmi.dvi() && !b.hdmi.audio_enabled() && !b.model.written(0x08c));   // Tegra20 has no HDA: DVI
  CHECK(b.hdmi.disable() == 0);
  // A DVI sink: no frames, no audio, HDMI_CTRL without ENABLE.
  HdmiBoard c(Soc::Tegra30, false, NvTegraHdmiAudioSource::Spdif);
  CHECK(c.build() && c.head_on());
  CHECK(c.hdmi.enable(c.display.dc[0], sink_1080p(true)) == 0);
  CHECK(c.hdmi.dvi() && c.model.reg(0x044) == 0x00060038 && !c.model.written(0x025) && !c.model.written(0x020));
  CHECK(c.model.eld_writes.size() == 96);   // the ELD is written whatever the mode (HDA chip)
  // Tegra30 TMDS at 148.5 MHz: the last row; fuse in LANE_DRIVE_CURRENT.
  CHECK(c.model.reg(0x057) == 0x01003310 && c.model.reg(0x07e) == 0x8a0a0a0au && !c.model.written(0x0d1));
  CHECK(c.display.log.contains("set_operating_point dc@54200000 148500000 0"));
  // A format announced to a DVI sink is kept but sends nothing.
  c.model.poke(0x0ba, 0x40000000u | hda_word(2));
  CHECK(c.model.raise(1));
  c.hdmi.poll();
  CHECK(c.hdmi.sample_rate() == 48000 && !c.hdmi.audio_enabled() && !c.model.written(0x08c));
  CHECK(c.hdmi.disable() == 0);
  // Enabled as HDMI with the S/PDIF source: SOR_AUDIO_CNTRL0 = SPDIF | INJECT_NULLSMPL.
  CHECK(c.hdmi.enable(c.display.dc[0], sink_1080p()) == 0);
  CHECK(c.model.reg(0x0ac) == (0x100000u | 0x20000000u) && c.model.reg(0x08b) == (0xc0u << 24 | 6) && c.hdmi.audio_enabled());
  CHECK(!c.model.written(0x0ae));   // Tegra30: no HBR
  CHECK(c.hdmi.disable() == 0 && c.model.violation_count() == 0);
}

void test_failures() {
  // Initialisation.
  {
    HdmiBoard b(Soc::Tegra186);
    CHECK(b.display.build() && !b.hdmi.initialize(b.config));   // no HDMI block
    HdmiBoard c(Soc::Tegra124);
    NvTegraHdmi::Config bad = c.config;
    bad.registers = nullptr;
    CHECK(!c.hdmi.initialize(bad));
    bad = c.config;
    bad.time = nullptr;
    CHECK(!c.hdmi.initialize(bad));
    CHECK(c.hdmi.initialize(c.config) && !c.hdmi.initialize(c.config));
  }
  // Modes refused before anything is powered.
  {
    HdmiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on());
    NvTegraHdmiSink s = sink_1080p();
    s.eld_size = 97;
    CHECK(b.hdmi.enable(b.display.dc[0], s) == E::kEinval);
    s = sink_1080p();
    s.mode.hsync_end = s.mode.hsync_start + 2;   // hsw 2 + hbp 4 + 1 < 10: no room for H_PULSE2
    s.mode.htotal = s.mode.hsync_end + 4;
    CHECK(b.hdmi.enable(b.display.dc[0], s) == E::kEinval);
    s = sink_1080p();
    s.mode.clock_khz = 0;
    CHECK(b.hdmi.enable(b.display.dc[0], s) == E::kEinval);
    CHECK(!b.display.log.contains("supply_enable hdmi@54280000 hdmi") && !b.hdmi.enabled());
  }
  // nvdisplay heads have no HDMI block to drive.
  {
    HdmiBoard b(Soc::Tegra124);
    CHECK(b.build());
    FakeNvTegraDisplayBoard nv(Soc::Tegra186);
    CHECK(nv.build() && nv.dc[0].enable(mode_1080p(), hdmi_dc_clock(148500000), NvTegraDcOutput::Sor) == 0);
    CHECK(b.hdmi.enable(nv.dc[0], sink_1080p()) == E::kEinval);
    CHECK(nv.dc[0].disable() == 0);
  }
  // Each power step failing, undone in reverse order.
  struct Case {
    const char* call;
    const char* resource;
    RS status;
    int error;
    const char* status_text;
  };
  const Case cases[] = {
      {"supply_enable", "pll", RS::Failed, E::kEio, "hdmi: supply pll: failed"},
      {"clock_enable", "hdmi", RS::Timeout, E::kEtimedout, "hdmi: clock hdmi: timed out"},
      {"reset_release", "hdmi", RS::Failed, E::kEio, "hdmi: reset hdmi: failed"},
      {"clock_set_rate", "hdmi", RS::Failed, E::kEio, "hdmi: clock rate hdmi: failed"},
  };
  for (const Case& k : cases) {
    HdmiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on());
    b.display.resources.fail(k.call, k.resource, k.status);
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == k.error);
    CHECK(std::string(b.hdmi.status()) == k.status_text);
    CHECK(!b.hdmi.enabled() && b.display.resources.supply_count(b.node, "hdmi") == 0 && b.display.resources.supply_count(b.node, "pll") == 0 &&
          b.display.resources.supply_count(b.node, "vdd") == 0 && b.clocks == 0);
    CHECK(b.model.violation_count() == 0);
    // It works once the failure is gone.
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0 && b.hdmi.disable() == 0);
  }
  // The DC operating point refused on Tegra30.
  {
    HdmiBoard b(Soc::Tegra30);
    CHECK(b.build() && b.head_on());
    b.display.resources.fail("set_operating_point", "", RS::Failed);
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == E::kEio && b.clocks == 0);
    CHECK(std::string(b.hdmi.status()) == "hdmi: operating point dc: failed");
    b.display.resources.fail("set_operating_point", "", RS::Unsupported);
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0 && b.hdmi.disable() == 0);
  }
  // A board without supplies (NotFound) and an unsupported clock rate still works.
  {
    HdmiBoard b(Soc::Tegra124);
    b.node.reference_count = 0;
    using RefKind = driver::PlatformReferenceKind;
    FakePlatformBus::add_reference(b.node, RefKind::Clock, "hdmi", 1, {51});
    FakePlatformBus::add_reference(b.node, RefKind::Reset, "hdmi", 1, {51});
    CHECK(b.build() && b.head_on());
    b.display.resources.fail("clock_set_rate", "hdmi", RS::Unsupported);
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0 && b.hdmi.disable() == 0);
  }
  // SOR_PWR never takes the setting: ETIMEDOUT after 1000 reads, everything off again.
  {
    HdmiBoard b(Soc::Tegra124, true);
    CHECK(b.build() && b.head_on());
    b.model.pwr_stuck = true;
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == E::kEtimedout);
    CHECK(std::string(b.hdmi.status()) == "hdmi: SOR_PWR setting still pending");
    CHECK(!b.hdmi.enabled() && b.clocks == 0 && b.display.lines.attached(kHdmiLine) == 0);
    CHECK((b.display.display.reg(0, 0x402) & 0x40000000u) == 0);   // the head never got HDMI_ENABLE
    b.model.pwr_stuck = false;
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0 && b.hdmi.disable() == 0);
    CHECK(b.model.violation_count() == 0);
  }
  // Firmware-owned power (no resource control).
  {
    HdmiBoard b(Soc::Tegra124);
    b.config.resources = nullptr;
    CHECK(b.build() && b.head_on());
    b.model.set_power(true, true);
    CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
    CHECK(b.model.reg(0x095) == (148u << 8));   // the pixel clock stands in for the unknown rate
    CHECK(b.hdmi.disable() == 0 && b.model.violation_count() == 0);
  }
}

void test_suspend_resume() {
  HdmiBoard b(Soc::Tegra124);
  CHECK(b.build() && b.head_on());
  b.hdmi.suspend();
  CHECK(b.hdmi.resume() == 0 && !b.hdmi.enabled());   // nothing was on
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == 0);
  b.hdmi.suspend();
  CHECK(!b.hdmi.enabled() && b.clocks == 0);
  CHECK(b.hdmi.enable(b.display.dc[0], sink_1080p()) == E::kEbusy);   // asleep
  b.display.dc[0].suspend();
  CHECK(b.display.dc[0].resume() == 0);
  b.model.clear_history();
  CHECK(b.hdmi.resume() == 0 && b.hdmi.enabled());
  CHECK(b.model.reg(0x044) == 0x40060038 && b.model.eld_writes.size() == 96 && (b.display.display.active(0, 0x402) & 0x40000000u));
  CHECK(b.hdmi.disable() == 0 && b.display.dc[0].disable() == 0 && b.model.violation_count() == 0);
}

}  // namespace

int main() {
  test_tables_and_math();
  test_infoframes();
  test_enable_tegra124();
  test_interrupt_line_and_head_b();
  test_tegra20_spdif();
  test_tegra20_hda_source_and_dvi();
  test_failures();
  test_suspend_resume();
  if (g_failed) {
    printf("NvTegraHdmiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraHdmiTest: all passed\n");
  return 0;
}
