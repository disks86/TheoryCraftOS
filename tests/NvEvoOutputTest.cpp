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

// The output resources of the NvEvo unit (DisplayEvo.md 12.3.3, 12.4 to 12.6, 12.7.6, 12.9, 12.14.2) against register models: protocol and
// SOR choice, DAC power and load detection (sequence, result, timeout, no sense), SOR power with the sequencer wait, SOR clocks of every
// generation, the G94 TMDS workaround of stage 2 and 3 as exact write orders, PIOR power and clock, DAC clock, RG divider, GM200 routing
// both ways, the DP transfer unit and watermark (golden values worked out from 12.7.6) and its registers per generation, HDA capable
// SORs, ELD upload, plug and unplug, eDP panel power through the GPIO table, and the failure cases (GSP-RM, bad indexes, dead device).
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

NvEvoDcbOutput dcb(uint8_t type, uint8_t or_mask, uint8_t link, uint8_t location = 0) {
  NvEvoDcbOutput o;
  o.type = type;
  o.or_mask = or_mask;
  o.link = link;
  o.location = location;
  o.heads = 3;
  return o;
}

void protocol() {
  NvEvoProtocolRequest q;
  NvEvoProtocolChoice c;
  q.output = dcb(dcb_type::kCrt, 1, 0);
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.type == NvEvoOrType::Dac && c.protocol == 0);
  // TMDS: dual link only from 165 MHz, with a dual-link DCB entry, and not for HDMI.
  q.output = dcb(dcb_type::kTmds, 1, 3);
  q.pixel_clock_khz = 164999;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kTmdsA && c.link == 1);
  q.pixel_clock_khz = 165000;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kTmdsDual && c.link == 3);
  q.hdmi_sink = true;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kTmdsA);
  q.hdmi_sink = false;
  q.output = dcb(dcb_type::kTmds, 1, 1);
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kTmdsA);
  q.output = dcb(dcb_type::kTmds, 1, 2);
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kTmdsB && c.link == 2);
  // LVDS: dual by the panel data, the strap or the transition clock; 24-bit by bpc8.
  q.output = dcb(dcb_type::kLvds, 1, 3);
  q.pixel_clock_khz = 100000;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kLvdsCustom && c.link == 1 && c.depth == 2);
  q.panel.dual_link_clock_khz = 100000;
  q.panel.bpc8 = true;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.link == 3 && c.depth == 5);
  q.panel = NvEvoPanelInfo{};
  q.panel_strap_dual = true;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.link == 3);
  // DP: sublink and depth from bpc.
  q.output = dcb(dcb_type::kDp, 2, 2);
  q.dp_bpc = 10;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kDpB && c.link == 2 && c.depth == 6);
  q.output = dcb(dcb_type::kDp, 2, 1);
  q.dp_bpc = 6;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.protocol == sor_protocol::kDpA && c.depth == 2);
  q.dp_bpc = 7;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::BadArgument);
  // External encoder: a PIOR with EXT_TMDS_ENC and a doubled clock, also for DP.
  q.output = dcb(dcb_type::kDp, 1, 0, 1);
  q.dp_bpc = 8;
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::Ok && c.type == NvEvoOrType::Pior && c.protocol == 0 && c.double_clock && c.depth == 5);
  q.output = dcb(dcb_type::kCrt, 1, 0, 1);
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::BadArgument);
  q.output = dcb(dcb_type::kTv, 1, 0);
  CHECK(nv_evo_choose_protocol(q, c) == NvEvoStatus::BadArgument);
}

void sor_choice() {
  uint32_t sor = 99;
  NvEvoSorChoiceRequest q;
  q.identity = true;
  q.identity_sor = 2;
  q.free_mask = 0;
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::Ok && sor == 2);
  q.identity = false;
  q.armed_sor = 3;
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::Ok && sor == 3);
  q.armed_sor = -1;
  q.free_mask = 0xe;
  q.hda_mask = 0x8;
  q.audio = true;
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::Ok && sor == 3);
  q.audio = false;
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::Ok && sor == 1);
  q.free_mask = 0x8;   // only an HDA SOR is free: taken although no audio is wanted
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::Ok && sor == 3);
  q.free_mask = 0;
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::NoSpace);
  q.identity = true;
  q.identity_sor = 40;
  CHECK(nv_evo_choose_sor(q, sor) == NvEvoStatus::BadArgument);
}

void dac() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoOutputs o(bar, time, chip(0x50));
  bar.define(0x61a804).self_clearing(0x80000000u).reset_value(0x00550100u);
  CHECK(o.dac_power(1, false, dac_power::kOn) == NvEvoStatus::Ok);
  CHECK(bar.writes_to(0x61a804) == std::vector<uint64_t>{0x80550100u});
  CHECK(o.dac_power(1, true, dac_power::kHsyncOff | dac_power::kPowerDown | 0x2) == NvEvoStatus::Ok);   // bit 1 is not a control
  CHECK(bar.writes_to(0x61a804).back() == 0x80410100u);
  // Load detection: alternate state 0x15, the load value, 9.5 ms, read, clear, alternate state back to 0x55.
  bar.clear_log();
  bar.define(0x61a80c).script({0xb8000000u});
  uint8_t rgb = 0;
  const uint64_t before = time.total_delay_us();
  CHECK(o.dac_load(1, 0, rgb) == NvEvoStatus::Ok && rgb == 7);
  CHECK(time.total_delay_us() - before == kNvEvoDacLoadWaitUs);
  CHECK(bar.wrote_exactly({{0x61a804, 0x80150100u}, {0x61a80c, 0x00100154u}, {0x61a80c, 0}, {0x61a804, 0x80550100u}}));
  bar.define(0x61a80c).script({0x28000000u});   // bit 31 clear: the sense did not complete
  CHECK(o.dac_load(1, 0x3ff, rgb) == NvEvoStatus::Timeout && rgb == 0);
  CHECK(bar.peek(0x61a80c) == 0 && (bar.peek(0x61a804) & 0x00ff0000u) == 0x00550000u);
  CHECK(o.dac_load(1, 0x100000, rgb) == NvEvoStatus::BadArgument);
  // The apply bit never clears: 2 s, then Timeout, nothing written.
  bar.clear_log();
  bar.define(0x61a004).reset_value(0x80000000u);
  const uint64_t t0 = time.total_delay_us();
  CHECK(o.dac_power(0, false, 0) == NvEvoStatus::Timeout);
  CHECK(time.total_delay_us() - t0 >= kNvEvoOrTimeoutUs && bar.writes_to(0x61a004).empty());
  CHECK(o.dac_power(3, false, 0) == NvEvoStatus::BadArgument);
  NvEvoOutputs gf(bar, time, chip(0xd9));
  bar.define(0x61b804).self_clearing(0x80000000u);
  CHECK(gf.dac_power(3, false, 0) == NvEvoStatus::Ok);   // index 3 exists on EVO2
  CHECK(gf.dac_power(4, false, 0) == NvEvoStatus::BadArgument);
  NvEvoOutputs gv(bar, time, chip(0x140));
  CHECK(gv.dac_power(0, false, 0) == NvEvoStatus::Unsupported && gv.dac_clock(0) == NvEvoStatus::Unsupported);
  bar.set_dead(true);
  CHECK(o.dac_power(1, false, 0) == NvEvoStatus::DeviceLost);
}

void sor_power_and_clock() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoOutputs o(bar, time, chip(0x94));
  bar.define(0x61c804).self_clearing(0x80000000u).reset_value(0x00010000u);
  CHECK(o.sor_power(1, true) == NvEvoStatus::Ok);
  CHECK(bar.writes_to(0x61c804) == std::vector<uint64_t>{0x80010001u});
  CHECK(bar.read_count(0x61c830) >= 1);
  CHECK(o.sor_power(1, false, true) == NvEvoStatus::Ok && bar.writes_to(0x61c804).back() == 0x80000001u);
  bar.poke(0x61c830, 1u << 28);   // the power sequencer never finishes
  CHECK(o.sor_power(1, true) == NvEvoStatus::Timeout);
  CHECK(o.sor_power(4, true) == NvEvoStatus::BadArgument);
  NvEvoOutputs nv50(bar, time, chip(0x50));
  CHECK(nv50.sor_power(2, true) == NvEvoStatus::BadArgument);   // two SORs before G94
  // Clocks: EVO1 (dual-link divider), GF119 to TU10x (TMDS speed and dividers), GA102 (0xec04 / 0xec08).
  bar.poke(0x614b00, 0xffff0000u);
  CHECK(o.sor_clock(1, sor_protocol::kTmdsDual, 3, 200000) == NvEvoStatus::Ok && bar.peek(0x614b00) == 0xffff0101u);
  CHECK(o.sor_clock(1, sor_protocol::kTmdsA, 1, 100000) == NvEvoStatus::Ok && bar.peek(0x614b00) == 0xffff0000u);
  NvEvoOutputs gf(bar, time, chip(0xe4));
  CHECK(gf.sor_clock(2, sor_protocol::kTmdsA, 1, 400000) == NvEvoStatus::Ok && bar.peek(0x613300) == (0x14u << 18 | 0x100u));
  CHECK(gf.sor_clock(2, sor_protocol::kTmdsDual, 3, 300000) == NvEvoStatus::Ok && bar.peek(0x613300) == (0x0au << 18 | 0x101u));
  bar.poke(0x613300, 0x14u << 18);
  CHECK(gf.sor_clock(2, sor_protocol::kDpA, 1, 400000) == NvEvoStatus::Ok && bar.peek(0x613300) == 0x14u << 18);   // DP: rate untouched
  NvEvoOutputs ga(bar, time, chip(0x172));
  CHECK(ga.sor_clock(3, sor_protocol::kTmdsA, 1, 594000) == NvEvoStatus::Ok);
  CHECK(bar.wrote_in_order({{0xec38, 0}, {0xec34, 1}}));
  CHECK(ga.sor_clock(3, sor_protocol::kTmdsA, 1, 148500) == NvEvoStatus::Ok && bar.peek(0xec34) == 0);
  CHECK(ga.sor_clock(3, sor_protocol::kTmdsDual, 3, 200000) == NvEvoStatus::Ok && bar.peek(0xec34) == 1);   // dual link: div2 = 1
  NvEvoOutputs gsp(bar, time, chip(0x162), true);
  CHECK(gsp.sor_clock(0, sor_protocol::kTmdsA, 1, 148500) == NvEvoStatus::GspOwned && gsp.sor_power(0, true) == NvEvoStatus::GspOwned);
  NvEvoOutputs nv04(bar, time, chip(0x20));
  CHECK(nv04.sor_power(0, true) == NvEvoStatus::Unsupported);
}

void g94_workaround() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoOutputs o(bar, time, chip(0x96));
  const uint32_t s = 0x800;   // SOR 1
  bar.poke(0x61c004 + s, 0x1);
  bar.poke(0x61c030 + s, 0x00000302u);   // power-down program counter 3, power-up 2
  bar.poke(0x61c00c + s, 0x0f000000u);
  CHECK(o.g94_war_stage2(1, sor_protocol::kTmdsA) == NvEvoStatus::Ok);
  CHECK(bar.wrote_exactly({{0xe840, 0x80000000u},
                           {0x614300 + s, 0x03000000u},
                           {0x61c10c + s, 0x1},
                           {0x61c00c + s, 0},
                           {0x61c008 + s, 0x14000000u},
                           {0x61c008 + s, 0},
                           {0x61c00c + s, 0x01000000u},
                           {0x61c040 + s + 2 * 4, 0x1f008000u}}));
  CHECK(time.total_delay_us() == 400);
  bar.clear_log();
  CHECK(o.g94_war_stage3(1, sor_protocol::kTmdsA) == NvEvoStatus::Ok);
  CHECK(bar.wrote_exactly({{0x61c040 + s + 3 * 4, 0x1f008000u},
                           {0x61c004 + s, 0x80000000u},
                           {0x61c040 + s + 3 * 4, 0x00002000u},
                           {0x61c040 + s + 2 * 4, 0x1f000000u},
                           {0x61c10c + s, 0},
                           {0x614300 + s, 0},
                           {0x61c004 + s, 0x80000001u},
                           {0xe840, 0}}));
  // Another SOR still on the DP clock source (bits 25:24 = 2): RPLL2 stays on.
  bar.clear_log();
  bar.poke(0x614300 + 3 * 0x800, 0x02000000u);
  bar.poke(0xe840, 0x80000000u);
  CHECK(o.g94_war_stage3(1, sor_protocol::kTmdsA) == NvEvoStatus::Ok && bar.peek(0xe840) == 0x80000000u);
  // Not needed: a DP clock mode (bits 17:16 = 1), a DP protocol, or another chip.
  bar.clear_log();
  bar.poke(0x614300 + s, 0x00010000u);
  CHECK(o.g94_war_stage2(1, sor_protocol::kTmdsA) == NvEvoStatus::Ok && o.g94_war_stage3(1, sor_protocol::kTmdsA) == NvEvoStatus::Ok);
  bar.poke(0x614300 + s, 0x00030000u);
  CHECK(o.g94_war_stage2(1, sor_protocol::kDpA) == NvEvoStatus::Ok);
  NvEvoOutputs mcp(bar, time, chip(0xaa));
  CHECK(mcp.g94_war_stage2(1, sor_protocol::kTmdsA) == NvEvoStatus::Ok);
  CHECK(bar.writes().empty());
  // Stage 3 with the sequencer stuck: the workaround still finishes and reports the timeout.
  bar.poke(0x614300 + s, 0);
  bar.poke(0x61c030 + s, (1u << 28) | 0x302u);
  CHECK(o.g94_war_stage3(1, sor_protocol::kTmdsA) == NvEvoStatus::Timeout);
  CHECK(bar.writes_to(0x61c004 + s).back() == 0x80000001u);
}

void pior_dac_rg() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoOutputs o(bar, time, chip(0x84));
  bar.define(0x61e804).self_clearing(0x80000000u).reset_value(0x01000100u);
  CHECK(o.pior_power(1, true) == NvEvoStatus::Ok && bar.writes_to(0x61e804) == std::vector<uint64_t>{0x81000001u});
  CHECK(o.pior_power(1, false, true) == NvEvoStatus::Ok && bar.writes_to(0x61e804).back() == 0x80000001u);
  CHECK(o.pior_power(3, true) == NvEvoStatus::BadArgument);
  bar.poke(0x614b80, 0xf0f0f0f0u);
  CHECK(o.pior_clock(1) == NvEvoStatus::Ok && bar.peek(0x614b80) == 0xf0f0f0f1u);
  bar.poke(0x615280, 0xffffffffu - 1);
  CHECK(o.dac_clock(2) == NvEvoStatus::Ok && bar.peek(0x615280) == 0xf8f8f8f8u);
  bar.poke(0x614a00, 0xfffffff0u);
  CHECK(o.rg_divider(1, 1) == NvEvoStatus::Ok && bar.peek(0x614a00) == 0xfffffff1u);
  CHECK(o.rg_divider(2, 0) == NvEvoStatus::BadArgument && o.rg_divider(0, 16) == NvEvoStatus::BadArgument);
  NvEvoOutputs gf(bar, time, chip(0xd9));
  CHECK(gf.pior_power(0, true) == NvEvoStatus::Unsupported && gf.pior_clock(0) == NvEvoStatus::Unsupported);
  CHECK(gf.dac_clock(1) == NvEvoStatus::Ok && bar.writes_to(0x612a80).size() == 1);
  CHECK(gf.rg_divider(3, 2) == NvEvoStatus::Ok && bar.peek(0x613a00) == 2);
}

void routing() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoOutputs o(bar, time, chip(0x124));
  bar.poke(0x612408, 0xa0u);   // other fields of the link register are kept
  CHECK(o.route(1, 3, 2, 0) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x612408) == 0xa3u && bar.peek(0x612488) == 0x13u);
  bool routed = false;
  uint32_t sor = 0;
  uint8_t links = 0;
  CHECK(o.route_get(1, 3, routed, sor, links) == NvEvoStatus::Ok && routed && sor == 2 && links == 3);
  CHECK(o.route(0, 2, 1, 1) == NvEvoStatus::Ok && bar.peek(0x612388) == 0x12u && bar.peek(0x612308) == 0);
  CHECK(o.route_get(0, 2, routed, sor, links) == NvEvoStatus::Ok && routed && sor == 1 && links == 2);
  CHECK(o.route_get(0, 1, routed, sor, links) == NvEvoStatus::Ok && !routed);   // sublink A of pad 0 has no frontend
  CHECK(o.route(1, 3, -1, 0) == NvEvoStatus::Ok && bar.peek(0x612408) == 0xa0u && bar.peek(0x612488) == 0);
  CHECK(o.route_get(1, 3, routed, sor, links) == NvEvoStatus::Ok && !routed);
  // Two SORs on one output's links: not a route.
  bar.poke(0x612408, 0x01);
  bar.poke(0x612488, 0x12);
  CHECK(o.route_get(1, 3, routed, sor, links) == NvEvoStatus::Ok && !routed);
  CHECK(o.route(1, 3, 2, 1) == NvEvoStatus::BadArgument && o.route(4, 1, 0, 0) == NvEvoStatus::BadArgument &&
        o.route(0, 1, 8, 0) == NvEvoStatus::BadArgument);
  NvEvoOutputs old(bar, time, chip(0x117));
  CHECK(old.route(0, 1, 0, 0) == NvEvoStatus::Unsupported);
  bar.set_dead(true);
  CHECK(o.route_get(1, 1, routed, sor, links) == NvEvoStatus::DeviceLost);
}

void dp_tu() {
  // 1920x1080 at 148.5 MHz, 4 lanes at 2.7 Gb/s, enhanced framing, 24 bpp (raster of 12.2.1: blank start 2111 / 1120, blank end 191 / 40).
  NvEvoDpTuInput in;
  in.lanes = 4;
  in.bw = 0x0a;
  in.enhanced_framing = true;
  in.pixel_khz = 148500;
  in.depth_bits = 24;
  in.h_total = 2200, in.h_blank_start = 2111, in.h_blank_end = 191, in.v_blank_start = 1120, in.v_blank_end = 40;
  NvEvoDpTu tu;
  CHECK(nv_evo_dp_tu(in, tu) == NvEvoStatus::Ok && !tu.skipped);
  CHECK(tu.h_symbols == 490 && tu.v_symbols == 1905);
  CHECK(tu.tu == 56 && tu.vtu_i == 23 && tu.vtu_f == 10 && tu.vtu_a == 0 && tu.watermark == 19);
  in.tu_registers = false;   // GF119+: no search, bestTU 64
  CHECK(nv_evo_dp_tu(in, tu) == NvEvoStatus::Ok && tu.tu == 64 && tu.watermark == 21);
  // 1024x768 at 65 MHz, 2 lanes at 1.62 Gb/s, 18 bpp.
  in = NvEvoDpTuInput{};
  in.lanes = 2, in.bw = 0x06, in.pixel_khz = 65000, in.depth_bits = 18;
  in.h_total = 1344, in.h_blank_start = 1215, in.h_blank_end = 191, in.v_blank_start = 806, in.v_blank_end = 38;
  CHECK(nv_evo_dp_tu(in, tu) == NvEvoStatus::Ok && tu.h_symbols == 774 && tu.v_symbols == 1829);
  CHECK(tu.tu == 36 && tu.vtu_i == 16 && tu.vtu_f == 4 && tu.vtu_a == 0 && tu.watermark == 14);
  in.lanes = 0;
  CHECK(nv_evo_dp_tu(in, tu) == NvEvoStatus::Ok && tu.skipped);
  in.lanes = 1, in.pixel_khz = 600000, in.depth_bits = 30;   // more than one 1.62 Gb/s lane carries
  CHECK(nv_evo_dp_tu(in, tu) == NvEvoStatus::BadArgument);
  // Every TU search case: an exact fit, a large and a small fraction, across a sweep of ratios (never crashes, error never above a symbol).
  for (uint32_t khz = 25000; khz <= 300000; khz += 997) {
    NvEvoDpTuInput s;
    s.lanes = 4, s.bw = 0x14, s.pixel_khz = khz, s.depth_bits = 24, s.h_total = 2000, s.h_blank_start = 1900, s.h_blank_end = 100;
    s.v_blank_start = 1100, s.v_blank_end = 30;
    CHECK(nv_evo_dp_tu(s, tu) == NvEvoStatus::Ok && tu.tu >= 32 && tu.tu <= 64 && tu.vtu_f >= 1 && tu.vtu_f <= 15);
  }
}

void dp_tu_registers() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoDpTu tu;
  tu.h_symbols = 0x12345, tu.v_symbols = 0x1234567, tu.tu = 56, tu.vtu_i = 23, tu.vtu_f = 10, tu.vtu_a = 1, tu.watermark = 19;
  NvEvoOutputs g94(bar, time, chip(0x94));
  const uint32_t b = 0x61c000 + 0x800 + 0x80;   // SOR 1, sublink B
  bar.poke(b + 0x10c, 0xffffffffu - 1);
  CHECK(g94.dp_tu_program(1, 2, 0, tu, true) == NvEvoStatus::Ok);
  CHECK(bar.peek(b - 0x80 + 0x1e8) == 0x2345 && bar.peek(b - 0x80 + 0x1ec) == 0x234567);   // audio symbols: the SOR's registers
  CHECK(bar.peek(b + 0x1e8) == 0 && bar.peek(b + 0x1ec) == 0);
  CHECK(bar.peek(b + 0x10c) == ((0xfffffffeu & ~0x1fcu) | 56u << 2));
  CHECK(bar.peek(b + 0x128) == (1u << 24 | 10u << 16 | 23u << 8 | 19u));
  NvEvoOutputs gf(bar, time, chip(0xd9));
  CHECK(gf.dp_tu_program(0, 1, 2, tu, false) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x616620 + 0x1000) == 0x2345 && bar.peek(0x616624 + 0x1000) == 0x234567 && bar.peek(0x616610 + 0x1000) == 0x08000013u);
  NvEvoOutputs gv(bar, time, chip(0x140));
  bar.poke(0x616550 + 0x800, 0x0400003fu);
  CHECK(gv.dp_tu_program(0, 1, 1, tu, false) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x616568 + 0x800) == 0x12345 && bar.peek(0x61656c + 0x800) == 0x34567 && bar.peek(0x616550 + 0x800) == 0x08000013u);
  NvEvoOutputs nv50(bar, time, chip(0x50));
  CHECK(nv50.dp_tu_program(0, 1, 0, tu, true) == NvEvoStatus::Unsupported);
  tu.skipped = true;
  bar.clear_log();
  CHECK(gv.dp_tu_program(0, 1, 1, tu, false) == NvEvoStatus::Ok && bar.writes().empty());
}

void hda() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  uint32_t mask = 0;
  CHECK(NvEvoOutputs(bar, time, chip(0xa3)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0xf);
  CHECK(NvEvoOutputs(bar, time, chip(0x94)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0);
  CHECK(NvEvoOutputs(bar, time, chip(0xe4)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0xf);
  bar.poke(0x101034, 0x5);
  bar.poke(0x10ebb0, 0x600);
  bar.poke(0x118fb0, 0x900);
  CHECK(NvEvoOutputs(bar, time, chip(0x120)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0x5);
  CHECK(NvEvoOutputs(bar, time, chip(0x134)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0x6);
  CHECK(NvEvoOutputs(bar, time, chip(0x140)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0x9);
  CHECK(NvEvoOutputs(bar, time, chip(0x162)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0);   // TU102: always 0x08a15c
  bar.poke(0x08a15c, 0x4000000au);
  CHECK(NvEvoOutputs(bar, time, chip(0x120)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0xa);
  CHECK(NvEvoOutputs(bar, time, chip(0x162)).hda_sors(4, mask) == NvEvoStatus::Ok && mask == 0xa);
  CHECK(NvEvoOutputs(bar, time, chip(0x120)).hda_sors(9, mask) == NvEvoStatus::BadArgument);
  // GT215 to GF116: presence, the ELD bytes padded to 0x60, ELD valid; unplug clears both.
  const uint8_t eld_bytes[3] = {0x10, 0x20, 0x30};
  const ConstByteView eld(eld_bytes, 3);
  NvEvoOutputs gt(bar, time, chip(0xa3));
  bar.clear_log();
  CHECK(gt.hda_plug(1, 0, eld) == NvEvoStatus::Ok);
  const auto w = bar.writes();
  CHECK(w.size() == 2 + 0x60 && w.front().offset == 0x61cc48 && w.front().value == 1 && w.back().offset == 0x61cc48 && w.back().value == 0x80000003u);
  CHECK(w[1].offset == 0x61cc40 && w[1].value == 0x10 && w[3].value == (2u << 8 | 0x30) && w[4].value == 3u << 8 && w[0x60].value == 0x5fu << 8);
  CHECK(gt.hda_unplug(1, 0) == NvEvoStatus::Ok && bar.peek(0x61cc48) == 0x80000000u);
  // GF119+: device entry, presence, ELD, ELD valid; GV100 moves the device entry.
  NvEvoOutputs gf(bar, time, chip(0xe4));
  bar.clear_log();
  CHECK(gf.hda_plug(2, 1, eld) == NvEvoStatus::Ok);
  const uint32_t data = 0x10ec00 + 2 * 0x30 + 4, control = data + 0x10;
  const auto g = bar.writes();
  CHECK(g.size() == 3 + 0x60 && g[0].offset == 0x616548 + 0x800 && g[0].value == 0x10 && g[1].offset == control && g[1].value == 0x80000001u);
  CHECK(g[2].offset == data && g.back().offset == control && g.back().value == 0x80000003u);
  CHECK(gf.hda_unplug(2, 1) == NvEvoStatus::Ok && bar.peek(control) == 0x80000000u);
  NvEvoOutputs gv(bar, time, chip(0x140));
  bar.clear_log();
  CHECK(gv.hda_plug(0, 3, ConstByteView()) == NvEvoStatus::Ok);
  CHECK(bar.wrote_exactly({{0x616528 + 3 * 0x800, 0x30}, {0x10ec10 + 12, 0x80000001u}}));
  uint8_t big[0x61] = {};
  CHECK(gv.hda_plug(0, 0, ConstByteView(big, sizeof big)) == NvEvoStatus::BadArgument && gv.hda_plug(0, 4, eld) == NvEvoStatus::BadArgument);
  CHECK(NvEvoOutputs(bar, time, chip(0x94)).hda_plug(0, 0, eld) == NvEvoStatus::Unsupported);
  CHECK(NvEvoOutputs(bar, time, chip(0x172), true).hda_plug(0, 0, eld) == NvEvoStatus::GspOwned);
  bar.set_dead(true);
  CHECK(NvEvoOutputs(bar, time, chip(0x120)).hda_sors(4, mask) == NvEvoStatus::DeviceLost);
}

void panel_power() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  nvevotest::FakeNvEvoBios bios;
  const NvEvoChip c = chip(0xe4);
  NvEvoGpio gpio(bar, c);
  NvEvoPanelPower p(gpio, bios, time);
  CHECK(p.on() == NvEvoStatus::NotFound && time.total_delay_us() == 0);
  bios.gpio(3, gpio_function::kPanelPower, 0, 1);
  // Off: turned on, then 300 ms; off() turns it off again.
  CHECK(p.on() == NvEvoStatus::Ok && p.driver_turned_on() && time.total_delay_us() == 300'000);
  CHECK(!bar.writes_to(0xd61c).empty() && bar.writes_to(0xd604).size() == 1);
  CHECK(p.off() == NvEvoStatus::Ok && !p.driver_turned_on() && bar.writes_to(0xd604).size() == 2);
  // Already on (sensed high): nothing written, still 300 ms; off() leaves it on.
  bar.clear_log();
  bar.poke(0xd61c, 1u << 14);
  CHECK(p.on() == NvEvoStatus::Ok && !p.driver_turned_on() && time.total_delay_us() == 600'000);
  CHECK(bar.writes().empty() && p.off() == NvEvoStatus::Ok && bar.writes().empty());
}

}  // namespace

int main() {
  protocol();
  sor_choice();
  dac();
  sor_power_and_clock();
  g94_workaround();
  pior_dac_rg();
  routing();
  dp_tu();
  dp_tu_registers();
  hda();
  panel_power();
  if (g_failed) {
    printf("NvEvoOutputTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoOutputTest: all passed\n");
  return 0;
}
