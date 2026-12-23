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

// The VBT side of the MIPI DSI output (DisplayLegacy.md sections 12.22, 12.22.1 and 12.22.2): block 52 read into a DsiConfig (every
// field at its byte and bit, the dual-link port codes before and after BDB 197, the PPS delays in 100 us units, the PMIC bus of BDB
// 190, the precision of block 43, every refusal), block 53 in versions 1, 2 and 3 (several panel entries, the v3 sizes, the fix-up of
// the init-OTP sequence, truncation at every length and random bit flips under the sanitizers), the GPIO element on the Valleyview
// north-core and the four Cherryview communities (CONF0/VAL and PADCTRL0/1 effects, a locked pad, a Hi-Z pad, gaps in the pad list),
// the PMIC rules (the address per PMIC, the 8-bit mask, the AXP288 semaphore around the access) and the runner (packets with their
// ports and modes, read packets skipped, delays, I2C, PMIC, SPI and unknown v3 elements skipped by size, a v3 size mismatch, the
// board GPIOs around power and backlight).
//
// Every VBT offset is taken from the companion's tables (block 52: mipi_config 122 bytes per panel, PPS at 732, PMIC bus at 816; block
// 43: the precision bits at 257), not from the code.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyDsi.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "FakeIntelDisplayLegacyVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"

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

namespace {

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// ---- Block 52

VbtInfo dsi_info(uint8_t dvo_port, uint8_t panel_type) {
  VbtInfo info;
  info.child_count = 2;
  info.children[0].device_type = 0x60D6;   // an HDMI child first
  info.children[0].dvo_port = 1;
  info.children[1].device_type = static_cast<uint16_t>(vbt::kDeviceTypeMipiOutput);
  info.children[1].dvo_port = dvo_port;
  info.panel.type = panel_type;
  return info;
}

// Panel 1's configuration: 3 lanes (lane_cnt 2), RGB666 packed (2), burst video (3), BTA disabled, EOT disabled, clock stop, CABC,
// pwm_blc 1 (SoC), byte_clk_sel 1, the timers and D-PHY times; PPS 500/600/700/800/9000 (100 us units).
VbtBlock mipi_config_block(uint32_t panel, uint8_t byte6 = 2u << 2, uint8_t byte7 = 0) {
  VbtBlock b{static_cast<uint8_t>(vbt::kBdbMipiConfig), {}};
  b.grow(822);
  const size_t c = panel * 122;
  b.put8(c + 2, 3u << 6);                       // video transfer mode 3 (burst), video mode
  b.put8(c + 3, 1u << 0 | 1u << 1 | 2u << 2);   // CABC, pwm_blc, RGB666 packed
  b.put8(c + 4, 1);                             // BTA disabled
  b.put8(c + 6, byte6);                         // dual link, lane count, overlap
  b.put8(c + 7, byte7);                         // dual-link DCS ports
  b.put32(c + 11, 750000);                      // target burst
  b.put8(c + 23, 1);                            // byte_clk_sel
  b.put8(c + 24, 1u << 1 | 1u << 2);            // EOT disabled, clock stop
  b.put32(c + 30, 0xFFFF);                      // LP RX timeout
  b.put32(c + 34, 0x1F);                        // turnaround
  b.put32(c + 38, 0x3FF);                       // device reset
  b.put32(c + 42, 0x7D0);                       // master init
  b.put32(c + 46, 0x820);                       // DBI BW
  b.put8(c + 94, 50);                           // tclk prepare
  b.put8(c + 97, 51);                           // tclk trail
  b.put16(c + 98, 300);                         // tclk prepare + clk zero
  b.put8(c + 104, 60);                          // ths prepare
  b.put16(c + 105, 200);                        // ths prepare + hs zero
  b.put8(c + 110, 61);                          // ths trail
  const size_t pps = 732 + panel * 10;
  b.put16(pps + 0, 500);
  b.put16(pps + 2, 600);
  b.put16(pps + 4, 700);
  b.put16(pps + 6, 800);
  b.put16(pps + 8, 9000);
  b.put8(816 + panel, 3);                       // PMIC I2C bus
  return b;
}

static void test_config() {
  VbtBlock backlight{static_cast<uint8_t>(vbt::kBdbLfpBacklight), {}};
  backlight.put8(257 + 1, 16);   // panel 1: 16-bit brightness
  std::vector<uint8_t> image = build_vbt(236, {mipi_config_block(1), backlight});
  Vbt vbt;
  CHECK(Vbt::open(view(image), &vbt) == VbtStatus::Ok);
  DsiConfig c;
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipic), 1), &c) == DsiConfigStatus::Ok);
  CHECK(c.ports == kDsiPortC && c.lanes == 3 && c.format == DsiPixelFormat::Rgb666Packed && !c.command_mode);
  CHECK(c.video_mode == DsiVideoMode::Burst && c.dual_link == DsiDualLink::None && c.escape_clock_sel == 1);
  CHECK(c.bta_disabled && c.eot_disabled && c.clock_stop && !c.rgb_flip && c.cabc_supported && c.board == DsiBoardControl::Soc);
  CHECK(c.target_burst_khz == 750000 && c.lp_rx_timeout == 0xFFFF && c.turnaround_timeout == 0x1F && c.device_reset_timer == 0x3FF);
  CHECK(c.master_init_timer == 0x7D0 && c.dbi_bw_timer == 0x820);
  CHECK(c.tclk_prepare == 50 && c.tclk_trail == 51 && c.tclk_prepare_clkzero == 300 && c.ths_prepare == 60 &&
        c.ths_prepare_hszero == 200 && c.ths_trail == 61);
  CHECK(c.panel_on_delay_ms == 50 && c.backlight_on_delay_ms == 60 && c.backlight_off_delay_ms == 70 && c.panel_off_delay_ms == 80 &&
        c.power_cycle_delay_ms == 900);
  CHECK(c.pmic_i2c_bus == 3 && c.dcs_precision_bits == 16 && c.dcs_backlight_ports == kDsiPortC && c.dcs_cabc_ports == kDsiPortC);
  // Port A.
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 1), &c) == DsiConfigStatus::Ok && c.ports == kDsiPortA);

  // Dual link (pixel alternate, overlap 5): both ports; BDB 197+: DCS backlight on port C (code 1), CABC on both (code 2).
  image = build_vbt(236, {mipi_config_block(0, static_cast<uint8_t>(2u | 3u << 2 | 5u << 4), static_cast<uint8_t>(2u | 1u << 2))});
  CHECK(Vbt::open(view(image), &vbt) == VbtStatus::Ok);
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 0), &c) == DsiConfigStatus::Ok);
  CHECK(c.ports == (kDsiPortA | kDsiPortC) && c.lanes == 4 && c.dual_link == DsiDualLink::PixelAlternate && c.pixel_overlap == 5);
  CHECK(c.dcs_backlight_ports == kDsiPortC && c.dcs_cabc_ports == (kDsiPortA | kDsiPortC));
  CHECK(c.dcs_precision_bits == 8);   // no block 43
  // Before BDB 197 both ports; before BDB 190 no PMIC bus.
  image = build_vbt(180, {mipi_config_block(0, static_cast<uint8_t>(1u | 3u << 2), static_cast<uint8_t>(0))});
  CHECK(Vbt::open(view(image), &vbt) == VbtStatus::Ok);
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 0), &c) == DsiConfigStatus::Ok);
  CHECK(c.dual_link == DsiDualLink::FrontBack && c.dcs_backlight_ports == (kDsiPortA | kDsiPortC) && c.pmic_i2c_bus == 0);

  // Refusals.
  image = build_vbt(236, {mipi_config_block(1)});
  CHECK(Vbt::open(view(image), &vbt) == VbtStatus::Ok);
  VbtInfo none = dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 1);
  none.child_count = 1;
  CHECK(parse_dsi_config(vbt, none, &c) == DsiConfigStatus::NoDsiChild);
  CHECK(parse_dsi_config(vbt, dsi_info(22, 1), &c) == DsiConfigStatus::NoDsiChild);   // MIPI port B
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 6), &c) == DsiConfigStatus::NoConfig);
  std::vector<uint8_t> no_block = build_vbt(236, {});
  CHECK(Vbt::open(view(no_block), &vbt) == VbtStatus::Ok);
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 1), &c) == DsiConfigStatus::NoConfig);
  // A short block: panel 1's configuration does not fit.
  VbtBlock shortened = mipi_config_block(0);
  shortened.data.resize(200);
  image = build_vbt(236, {shortened});
  CHECK(Vbt::open(view(image), &vbt) == VbtStatus::Ok);
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 1), &c) == DsiConfigStatus::NoConfig);
  CHECK(parse_dsi_config(vbt, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 0), &c) == DsiConfigStatus::Ok);
  // Values the document does not define.
  auto refused = [&](size_t at, uint8_t value) {
    VbtBlock b = mipi_config_block(0);
    b.put8(at, value);
    std::vector<uint8_t> img = build_vbt(236, {b});
    Vbt v;
    DsiConfig out;
    return Vbt::open(view(img), &v) == VbtStatus::Ok &&
           parse_dsi_config(v, dsi_info(static_cast<uint8_t>(vbt::kDvoPortMipia), 0), &out) == DsiConfigStatus::BadValue;
  };
  CHECK(refused(3, 0));                            // pixel format 0
  CHECK(refused(3, 5u << 2));                      // pixel format 5
  CHECK(refused(2, 0));                            // video transfer mode 0
  CHECK(refused(6, 3u | 3u << 2));                 // dual link 3
  CHECK(refused(23, 3));                           // byte_clk_sel 3
  CHECK(!refused(2, 1u << 5));                     // command mode: the transfer mode is not read
  CHECK(std::string(dsi_config_status_name(DsiConfigStatus::BadValue)).size() > 0);
}

// ---- Block 53

std::vector<uint8_t> le32v(uint32_t v) { return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }

// Version 3: each sequence is the ID, a u32 size, the elements (opcode, size, data) and the end byte.
std::vector<uint8_t> v3_sequence(uint8_t id, const std::vector<uint8_t>& elements) {
  std::vector<uint8_t> out = {id};
  const std::vector<uint8_t> size = le32v(static_cast<uint32_t>(elements.size() + 1));
  out.insert(out.end(), size.begin(), size.end());
  out.insert(out.end(), elements.begin(), elements.end());
  out.push_back(0);
  return out;
}

std::vector<uint8_t> v3_block(const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& panels) {
  std::vector<uint8_t> data;
  for (const auto& p : panels) {
    data.push_back(p.first);
    const std::vector<uint8_t> size = le32v(static_cast<uint32_t>(p.second.size()));
    data.insert(data.end(), size.begin(), size.end());
    data.insert(data.end(), p.second.begin(), p.second.end());
  }
  std::vector<uint8_t> block = {3};
  const std::vector<uint8_t> size = le32v(static_cast<uint32_t>(data.size()));
  block.insert(block.end(), size.begin(), size.end());
  block.insert(block.end(), data.begin(), data.end());
  return block;
}

// Version 1/2: panel entries with u16 sizes; sequences are the ID, the elements with implicit lengths, the end byte.
std::vector<uint8_t> v12_block(uint8_t version, const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& panels) {
  std::vector<uint8_t> block = {version};
  for (const auto& p : panels) {
    block.push_back(p.first);
    block.push_back(static_cast<uint8_t>(p.second.size()));
    block.push_back(static_cast<uint8_t>(p.second.size() >> 8));
    block.insert(block.end(), p.second.begin(), p.second.end());
  }
  return block;
}

std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}

static void test_parse() {
  // Version 3 with two panel entries; the second is panel 2.
  const std::vector<uint8_t> otp = {1, 5, 0, 0x05, 1, 0, 0x11, 2, 4, 0x10, 0x27, 0, 0};   // DCS 0x11, delay 10000 us
  const std::vector<uint8_t> entry2 = cat({v3_sequence(2, otp), v3_sequence(10, {3, 3, 0, 11, 1}), v3_sequence(3, {5, 2, 0xAA, 0xBB}), {0}});
  const std::vector<uint8_t> block = v3_block({{0, cat({v3_sequence(3, {}), {0}})}, {2, entry2}});
  DsiSequences s;
  CHECK(DsiSequences::parse(view(block), 2, &s) == DsiSequencesStatus::Ok);
  CHECK(s.version == 3 && s.has(DsiSequenceId::InitOtp) && s.has(DsiSequenceId::PowerOn) && s.has(DsiSequenceId::DisplayOn));
  CHECK(!s.has(DsiSequenceId::DeassertReset) && s.of(DsiSequenceId::InitOtp).size() == otp.size() + 1);
  CHECK(DsiSequences::parse(view(block), 0, &s) == DsiSequencesStatus::Ok && s.has(DsiSequenceId::DisplayOn) && !s.has(DsiSequenceId::InitOtp));
  CHECK(DsiSequences::parse(view(block), 1, &s) == DsiSequencesStatus::NoPanelEntry);
  CHECK(DsiSequences::parse(ConstByteView(), 0, &s) == DsiSequencesStatus::NoBlock);
  std::vector<uint8_t> bad = block;
  bad[0] = 4;
  CHECK(DsiSequences::parse(view(bad), 2, &s) == DsiSequencesStatus::BadVersion);
  bad[0] = 0;
  CHECK(DsiSequences::parse(view(bad), 2, &s) == DsiSequencesStatus::BadVersion);
  // A v3 element whose size runs past the sequence; an unknown sequence ID; a sequence size past the end byte.
  CHECK(DsiSequences::parse(view(v3_block({{0, cat({v3_sequence(2, {1, 9, 0}), {0}})}})), 0, &s) == DsiSequencesStatus::Malformed);
  CHECK(DsiSequences::parse(view(v3_block({{0, cat({v3_sequence(12, {}), {0}})}})), 0, &s) == DsiSequencesStatus::Malformed);
  std::vector<uint8_t> extra = v3_sequence(2, {2, 4, 1, 0, 0, 0});
  extra[1] += 1;
  extra.push_back(0x77);   // a byte inside the size after the end byte
  CHECK(DsiSequences::parse(view(v3_block({{0, cat({extra, {0}})}})), 0, &s) == DsiSequencesStatus::Malformed);
  // A repeated ID: the later one.
  CHECK(DsiSequences::parse(view(v3_block({{0, cat({v3_sequence(3, {}), v3_sequence(3, {2, 4, 1, 0, 0, 0}), {0}})}})), 0, &s) ==
        DsiSequencesStatus::Ok);
  CHECK(s.of(DsiSequenceId::DisplayOn).size() == 7);

  // Version 1 and 2: implicit lengths (send 4 + n, delay 4, GPIO 2, I2C 7 + n).
  const std::vector<uint8_t> v1_otp = {2, 1, 0, 0x05, 1, 0, 0x11, 2, 0x10, 0x27, 0, 0, 3, 11, 1, 4, 0, 1, 2, 0x2C, 0, 0x10, 2, 0xAB, 0xCD, 0};
  const std::vector<uint8_t> v1 = v12_block(1, {{1, cat({v1_otp, {5, 3, 10, 0, 0}, {0}})}});
  CHECK(DsiSequences::parse(view(v1), 1, &s) == DsiSequencesStatus::Ok && s.version == 1);
  CHECK(s.of(DsiSequenceId::InitOtp).size() == v1_otp.size() - 1 && s.has(DsiSequenceId::AssertReset));
  // An unknown v1 element opcode is malformed (its length is unknown).
  CHECK(DsiSequences::parse(view(v12_block(2, {{0, {2, 6, 0, 0}}})), 0, &s) == DsiSequencesStatus::Malformed);
  CHECK(DsiSequences::parse(view(v12_block(2, {{0, {2, 2, 1, 0}}})), 0, &s) == DsiSequencesStatus::Malformed);   // no end byte

  // The fix-up: video mode, v1/v2, init OTP and assert reset present, deassert reset absent: the elements before the first packet
  // become the deassert-reset sequence.
  CHECK(DsiSequences::parse(view(v1), 1, &s) == DsiSequencesStatus::Ok);
  CHECK(!s.fixup(false));
  CHECK(!s.fixup(true) && !s.fixed_up && !s.has(DsiSequenceId::DeassertReset));   // the packet is the first element: no split
  // With a delay and a GPIO before the first packet, the split is there.
  const std::vector<uint8_t> v2_otp = {2, 2, 0x10, 0x27, 0, 0, 3, 11, 1, 1, 0, 0x05, 1, 0, 0x11, 0};
  const std::vector<uint8_t> v2 = v12_block(2, {{0, cat({v2_otp, {5, 3, 10, 0, 0}, {0}})}});
  CHECK(DsiSequences::parse(view(v2), 0, &s) == DsiSequencesStatus::Ok);
  CHECK(s.fixup(true) && s.of(DsiSequenceId::DeassertReset).size() == 8 && s.of(DsiSequenceId::InitOtp)[0] == 1);
  CHECK(!s.fixup(true));   // deassert reset now present
  CHECK(DsiSequences::parse(view(block), 2, &s) == DsiSequencesStatus::Ok && !s.fixup(true));   // version 3
  CHECK(std::string(dsi_sequences_status_name(DsiSequencesStatus::Malformed)).size() > 0);
}

static void test_parse_robustness() {
  const std::vector<uint8_t> otp = {1, 5, 0, 0x05, 1, 0, 0x11, 2, 4, 0x10, 0x27, 0, 0, 4, 9, 0, 1, 2, 0x2C, 0, 0x10, 2, 0xAB, 0xCD};
  const std::vector<uint8_t> v3 = v3_block({{0, cat({v3_sequence(2, otp), v3_sequence(6, {6, 15, 0, 0x6E, 0, 0x52, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}), {0}})}});
  const std::vector<uint8_t> v2 = v12_block(2, {{0, {2, 1, 0, 0x05, 1, 0, 0x11, 2, 0x10, 0x27, 0, 0, 3, 11, 1, 0}}});
  DsiSequences s;
  for (const std::vector<uint8_t>* block : {&v3, &v2}) {
    CHECK(DsiSequences::parse(view(*block), 0, &s) == DsiSequencesStatus::Ok);
    // Truncated at every length: never a read past the data (the sanitizers watch), and for v3 never accepted.
    for (size_t n = 0; n < block->size(); ++n) {
      std::vector<uint8_t> cut(block->begin(), block->begin() + static_cast<long>(n));
      const DsiSequencesStatus st = DsiSequences::parse(view(cut), 0, &s);
      if ((*block)[0] == 3) CHECK(st != DsiSequencesStatus::Ok);
      if (st == DsiSequencesStatus::Ok) {
        for (uint32_t id = 1; id < kDsiSequenceCount; ++id) CHECK(s.sequence[id].empty() || s.sequence[id].data() >= cut.data());
      }
    }
  }
  // Random bit flips (a fixed LCG): parse and run every sequence without a sanitizer report.
  Rig rig(Platform::Valleyview, Pch::None, true);
  FakeDsiController ctl(rig);
  FakeMemorySpace nc(4096);
  uint32_t seed = 12345;
  auto next = [&seed]() { return seed = seed * 1103515245u + 12345u; };
  for (int round = 0; round < 3000; ++round) {
    std::vector<uint8_t> flipped = (round & 1) ? v3 : v2;
    const uint32_t flips = 1 + next() % 3;
    for (uint32_t i = 0; i < flips; ++i) {
      const uint32_t at = next() % static_cast<uint32_t>(flipped.size());
      flipped[at] ^= static_cast<uint8_t>(1u << (next() % 8));
    }
    if (DsiSequences::parse(view(flipped), 0, &s) != DsiSequencesStatus::Ok) continue;
    (void)s.fixup(true);
    DsiSequenceSetup setup;
    setup.gpio.valleyview_north = &nc;
    DsiSequenceRunner runner(rig.io, s, setup);
    for (uint32_t id = 1; id < kDsiSequenceCount; ++id) (void)runner.run(static_cast<DsiSequenceId>(id));
  }
}

// ---- GPIO

static void test_gpio() {
  // Valleyview north core: pin 11 is pad 15 (CONF0 at 15 * 16, VAL at + 8).
  FakeMemorySpace nc(4096);
  nc.put32(15 * 16, 0x2003CC82u);   // function 2
  nc.put32(15 * 16 + 8, 0x6u);      // both buffers disabled
  DsiGpioCommunities communities;
  communities.valleyview_north = &nc;
  DsiSocGpio vlv(Platform::Valleyview, communities);
  CHECK(vlv.set_valleyview(11, true) == DisplayStatus::Ok);
  CHECK(nc.get32(15 * 16) == 0x2003CC80u && nc.get32(15 * 16 + 8) == 0x1u);
  CHECK(vlv.set_valleyview(11, false) == DisplayStatus::Ok && nc.get32(15 * 16 + 8) == 0x0u);
  const uint32_t writes = nc.writes;
  CHECK(vlv.set_valleyview(11, true) == DisplayStatus::Ok && nc.writes == writes + 1);   // CONF0 already function 0: VAL only
  CHECK(vlv.set_valleyview(28, true) == DisplayStatus::InvalidArgument);
  // Elements: v3 (index, number, value), v2 (index, value with the source in bits 2:1), v1.
  const uint8_t v3[3] = {0, 10, 1};
  CHECK(vlv.run_element(3, ConstByteView(v3, 3)) == DisplayStatus::Ok && (nc.get32(14 * 16 + 8) & 1u) == 1u);
  const uint8_t v2_off[2] = {10, 0};
  CHECK(vlv.run_element(2, ConstByteView(v2_off, 2)) == DisplayStatus::Ok && (nc.get32(14 * 16 + 8) & 1u) == 0u);
  const uint8_t v2_south[2] = {10, 1u | 1u << 1};
  CHECK(vlv.run_element(2, ConstByteView(v2_south, 2)) == DisplayStatus::NotAvailable);
  const uint8_t v1_bit2[2] = {10, 1u | 1u << 1};   // version 1: bits 2:1 are not a source
  CHECK(vlv.run_element(1, ConstByteView(v1_bit2, 2)) == DisplayStatus::Ok);
  CHECK(vlv.run_element(3, ConstByteView(v3, 2)) == DisplayStatus::InvalidArgument);
  DsiSocGpio unmapped(Platform::Valleyview, DsiGpioCommunities{});
  CHECK(unmapped.set_valleyview(11, true) == DisplayStatus::NotAvailable);
  CHECK(DsiSocGpio(Platform::Haswell, communities).run_element(3, ConstByteView(v3, 3)) == DisplayStatus::WrongPlatform);

  // Cherryview: the East community (VBT base 73), pin 9 at PADCTRL0 0x4448.
  FakeMemorySpace north(0x8000), east(0x8000), southwest(0x8000), southeast(0x8000);
  DsiGpioCommunities chv_c;
  chv_c.cherryview[0] = &north;
  chv_c.cherryview[1] = &east;
  chv_c.cherryview[2] = &southwest;
  chv_c.cherryview[3] = &southeast;
  DsiSocGpio chv(Platform::Cherryview, chv_c);
  east.put32(0x4448, 3u << 8);          // Hi-Z
  east.put32(0x444C, 0x0000F3A5u);      // triggering and inversion set
  const uint8_t e9[3] = {0, 82, 1};
  CHECK(chv.run_element(3, ConstByteView(e9, 3)) == DisplayStatus::Ok);
  CHECK(east.get32(0x444C) == 0x0000F300u);
  CHECK(east.get32(0x4448) == (1u << 15 | 1u << 8 | 1u << 1));
  const uint8_t e9_off[3] = {0, 82, 0};
  CHECK(chv.run_element(3, ConstByteView(e9_off, 3)) == DisplayStatus::Ok && east.get32(0x4448) == (1u << 15 | 1u << 8));
  // Southeast 198 + 1 = 199 (pin 1 at 0x4408); Southwest 115 (pin 15 at 0x4800).
  const uint8_t se[3] = {0, 199, 1};
  const uint8_t sw[3] = {0, 115, 1};
  CHECK(chv.run_element(3, ConstByteView(se, 3)) == DisplayStatus::Ok && (southeast.get32(0x4408) & 0x8702u) == 0x8102u);
  CHECK(chv.run_element(3, ConstByteView(sw, 3)) == DisplayStatus::Ok && (southwest.get32(0x4800) & 0x8702u) == 0x8102u);
  // North pins 9 to 14 do not exist.
  const uint8_t gap[3] = {0, 9, 1};
  CHECK(chv.run_element(3, ConstByteView(gap, 3)) == DisplayStatus::InvalidArgument);
  // A locked pad: only with its GPIO enable set (then PADCTRL1 is left alone).
  north.put32(0x4404, 1u << 31 | 0x55u);
  north.put32(0x4400, 0);
  const uint8_t n0[3] = {0, 0, 1};
  CHECK(chv.run_element(3, ConstByteView(n0, 3)) == DisplayStatus::WrongState && north.get32(0x4400) == 0);
  north.put32(0x4400, 1u << 15 | 2u << 8);
  CHECK(chv.run_element(3, ConstByteView(n0, 3)) == DisplayStatus::Ok && north.get32(0x4404) == (1u << 31 | 0x55u));
  CHECK(north.get32(0x4400) == (1u << 15 | 1u << 8 | 1u << 1));
  // Versions 1 and 2: the North community only.
  const uint8_t v2_n[2] = {8, 1};
  CHECK(chv.run_element(2, ConstByteView(v2_n, 2)) == DisplayStatus::Ok && (north.get32(0x4440) & 2u) == 2u);
  const uint8_t v2_far[2] = {80, 1};
  CHECK(chv.run_element(2, ConstByteView(v2_far, 2)) == DisplayStatus::InvalidArgument);
  CHECK(chv.set_cherryview(4, 0, true) == DisplayStatus::InvalidArgument);
  chv_c.cherryview[1] = nullptr;
  CHECK(DsiSocGpio(Platform::Cherryview, chv_c).run_element(3, ConstByteView(e9, 3)) == DisplayStatus::NotAvailable);
}

// ---- PMIC and I2C

class FakePmic final : public IDsiPmic {
 public:
  explicit FakePmic(PmicKind kind) : kind_(kind) {}
  PmicKind kind() const override { return kind_; }
  DisplayStatus read(uint16_t reg, uint8_t* value) override {
    log.push_back("r" + std::to_string(reg));
    if (fail) return DisplayStatus::LinkFailed;
    *value = regs[reg];
    return DisplayStatus::Ok;
  }
  DisplayStatus write(uint16_t reg, uint8_t value) override {
    log.push_back("w" + std::to_string(reg) + "=" + std::to_string(value));
    regs[reg] = value;
    return DisplayStatus::Ok;
  }
  DisplayStatus acquire_punit_bus() override {
    log.push_back("acquire");
    return semaphore_fails ? DisplayStatus::Timeout : DisplayStatus::Ok;
  }
  void release_punit_bus() override { log.push_back("release"); }
  uint8_t regs[0x10000] = {};
  std::vector<std::string> log;
  bool fail = false, semaphore_fails = false;

 private:
  PmicKind kind_;
};

class FakeI2c final : public IDsiI2c {
 public:
  DisplayStatus write(uint8_t bus, uint16_t address, ConstByteView bytes) override {
    last_bus = bus;
    last_address = address;
    last.assign(bytes.data(), bytes.data() + bytes.size());
    return nak ? DisplayStatus::LinkFailed : DisplayStatus::Ok;
  }
  uint8_t last_bus = 0;
  uint16_t last_address = 0;
  std::vector<uint8_t> last;
  bool nak = false;
};

static void test_pmic() {
  CHECK(pmic_register_of(PmicKind::CrystalCove, 0x6E, 0x52).value_or(0) == 0x52);
  CHECK(!pmic_register_of(PmicKind::CrystalCove, 0x34, 0x52).has_value());
  CHECK(pmic_register_of(PmicKind::Axp288, 0x34, 0x90).value_or(0) == 0x90);
  CHECK(!pmic_register_of(PmicKind::Axp288, 0x6E, 0x90).has_value());
  CHECK(pmic_register_of(PmicKind::DollarCoveTi, 0x5E, 0x10).value_or(0) == 0x10);
  CHECK(pmic_register_of(PmicKind::WhiskeyCove, 0x4E, 0x2B).value_or(0) == 0x4E2B);
  CHECK(!pmic_register_of(PmicKind::WhiskeyCove, 0x14E, 0x2B).has_value());
  CHECK(!pmic_register_of(PmicKind::CrystalCove, 0x6E, 0x100).has_value());
  FakePmic axp(PmicKind::Axp288);
  axp.regs[0x90] = 0xF0;
  CHECK(pmic_update(axp, 0x90, 0x05, 0x0F) == DisplayStatus::Ok && axp.regs[0x90] == 0xF5);
  CHECK((axp.log == std::vector<std::string>{"acquire", "r144", "w144=245", "release"}));
  axp.log.clear();
  axp.semaphore_fails = true;
  CHECK(pmic_update(axp, 0x90, 0, 1) == DisplayStatus::Timeout && (axp.log == std::vector<std::string>{"acquire"}));
  FakePmic cc(PmicKind::CrystalCove);
  cc.fail = true;
  CHECK(pmic_update(cc, 0x52, 1, 1) == DisplayStatus::LinkFailed && (cc.log == std::vector<std::string>{"r82"}));
}

// ---- The runner

static void test_runner() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  FakeDsiController ctl(rig);
  FakePmic pmic(PmicKind::CrystalCove);
  FakeI2c i2c;
  FakeMemorySpace nc(4096);
  // Init OTP (v3): an HS DCS long write on port C's link (flags: HS, channel 1, port 1), a DCS read (skipped), a delay, an I2C write,
  // a PMIC write, an SPI element and an unknown opcode (skipped by size), a generic short write with two parameters.
  const std::vector<uint8_t> elements = {
      1, 8, 1u | 1u << 1 | 1u << 3, 0x39, 4, 0, 0x2C, 1, 2, 3,
      1, 5, 0, 0x06, 1, 0, 0x54,
      2, 4, 0xE8, 0x03, 0, 0,
      4, 9, 0, 0, 2, 0x2C, 0, 0x10, 2, 0xAB, 0xCD,
      6, 15, 0, 0x6E, 0, 0x4B, 0, 0, 0, 0x03, 0, 0, 0, 0x0F, 0, 0, 0,
      5, 3, 9, 9, 9,
      9, 1, 7,
      1, 6, 0, 0x23, 2, 0, 0xB0, 0x04,
  };
  const std::vector<uint8_t> block = v3_block({{0, cat({v3_sequence(2, elements), v3_sequence(10, {}), v3_sequence(11, {}), {0}})}});
  DsiSequences s;
  CHECK(DsiSequences::parse(view(block), 0, &s) == DsiSequencesStatus::Ok);
  DsiSequenceSetup setup;
  setup.ports = kDsiPortA | kDsiPortC;
  setup.board = DsiBoardControl::Pmic;
  setup.pmic = &pmic;
  setup.i2c = &i2c;
  setup.gpio.valleyview_north = &nc;
  DsiSequenceRunner runner(rig.io, s, setup);
  pmic.regs[0x4B] = 0xF0;
  const uint64_t before = rig.time.now_us();
  CHECK(runner.run(DsiSequenceId::InitOtp) == DisplayStatus::Ok);
  CHECK(rig.time.now_us() - before >= 1000);
  CHECK(runner.packets_sent() == 2 && runner.elements_skipped() == 3);
  CHECK(ctl.packets.size() == 2);
  if (ctl.packets.size() == 2) {
    const DsiPacketRecord& a = ctl.packets[0];
    CHECK(a.port == 1 && a.hs && a.type() == 0x39 && a.channel() == 1 && (a.payload == std::vector<uint8_t>{0x2C, 1, 2, 3}));
    const DsiPacketRecord& b = ctl.packets[1];
    CHECK(b.port == 0 && !b.hs && b.type() == 0x23 && b.header[1] == 0xB0 && b.header[2] == 0x04);
  }
  CHECK(i2c.last_bus == 2 && i2c.last_address == 0x2C && (i2c.last == std::vector<uint8_t>{0x10, 0xAB, 0xCD}));
  CHECK(pmic.regs[0x4B] == 0xF3);
  // Failures do not stop the sequence; the first is returned.
  i2c.nak = true;
  ctl.packets.clear();
  CHECK(runner.run(DsiSequenceId::InitOtp) == DisplayStatus::LinkFailed && ctl.packets.size() == 2);
  i2c.nak = false;
  // The panel GPIO (Crystal Cove register 0x52 bit 0) before power-on and after power-off.
  CHECK(runner.run(DsiSequenceId::PowerOn) == DisplayStatus::Ok && (pmic.regs[0x52] & 1u) == 1u);
  CHECK(runner.run(DsiSequenceId::PowerOff) == DisplayStatus::Ok && (pmic.regs[0x52] & 1u) == 0u);
  CHECK(runner.take_over(true) == DisplayStatus::Ok && (pmic.regs[0x52] & 1u) == 1u);
  CHECK(runner.run(DsiSequenceId::TearOn) == DisplayStatus::Ok);   // absent
  // No PMIC: the panel GPIO cannot be driven.
  DsiSequenceSetup no_pmic = setup;
  no_pmic.pmic = nullptr;
  DsiSequenceRunner without(rig.io, s, no_pmic);
  CHECK(without.run(DsiSequenceId::PowerOn) == DisplayStatus::NotAvailable);
  // Another PMIC: no panel GPIO; its elements need the PMIC's own address.
  FakePmic axp(PmicKind::Axp288);
  no_pmic.pmic = &axp;
  DsiSequenceRunner other(rig.io, s, no_pmic);
  CHECK(other.run(DsiSequenceId::PowerOn) == DisplayStatus::Ok && axp.log.empty());
  CHECK(other.run(DsiSequenceId::InitOtp) == DisplayStatus::InvalidArgument);   // the PMIC element names 0x6E
  // SoC board on Valleyview: panel pin 11 (pad 15), backlight pin 10 (pad 14).
  DsiSequenceSetup soc = setup;
  soc.board = DsiBoardControl::Soc;
  DsiSequenceRunner board(rig.io, s, soc);
  CHECK(board.run(DsiSequenceId::PowerOn) == DisplayStatus::Ok && (nc.get32(15 * 16 + 8) & 1u) == 1u);
  CHECK(board.run(DsiSequenceId::BacklightOn) == DisplayStatus::Ok && (nc.get32(14 * 16 + 8) & 1u) == 1u);
  CHECK(board.run(DsiSequenceId::BacklightOff) == DisplayStatus::Ok && (nc.get32(14 * 16 + 8) & 1u) == 0u);
  CHECK(board.take_over(false) == DisplayStatus::Ok && (nc.get32(15 * 16 + 8) & 1u) == 0u);

  // A v3 element whose size does not match its opcode stops the sequence: the packet after it is not sent.
  const std::vector<uint8_t> mismatch = {2, 5, 0, 0, 0, 0, 0, 1, 5, 0, 0x05, 1, 0, 0x29};
  const std::vector<uint8_t> mblock = v3_block({{0, cat({v3_sequence(3, mismatch), {0}})}});
  CHECK(DsiSequences::parse(view(mblock), 0, &s) == DsiSequencesStatus::Ok);
  DsiSequenceRunner stops(rig.io, s, setup);
  ctl.packets.clear();
  CHECK(stops.run(DsiSequenceId::DisplayOn) == DisplayStatus::InvalidArgument && ctl.packets.empty());
  // A single port C link maps every packet to port C; a short write with too few parameter bytes is refused.
  const std::vector<uint8_t> shortp = {1, 4, 0, 0x15, 0, 0, 1, 5, 0, 0x05, 1, 0, 0x29};
  const std::vector<uint8_t> sblock = v3_block({{0, cat({v3_sequence(3, shortp), {0}})}});
  CHECK(DsiSequences::parse(view(sblock), 0, &s) == DsiSequencesStatus::Ok);
  DsiSequenceSetup port_c = setup;
  port_c.ports = kDsiPortC;
  DsiSequenceRunner c_only(rig.io, s, port_c);
  CHECK(c_only.run(DsiSequenceId::DisplayOn) == DisplayStatus::InvalidArgument && ctl.packets.size() == 1 && ctl.packets[0].port == 1);
  // A full FIFO: Timeout.
  ctl.fifo_stuck_full = true;
  CHECK(c_only.run(DsiSequenceId::DisplayOn) != DisplayStatus::Ok);
  ctl.fifo_stuck_full = false;
}

}  // namespace

int main() {
  test_config();
  test_parse();
  test_parse_robustness();
  test_gpio();
  test_pmic();
  test_runner();
  if (g_failed == 0) printf("IntelDisplayLegacyDsiSequenceTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
