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

// MIPI DSI on version 11+ (document 12.15.1) against a model of the two DSI transcoders (credits, the command FIFO, LP_MSG with BTA
// and ULPS, the receive registers with a panel that answers DCS reads, link ready, TRANSCONF state, DDI buffer idle) and hook and
// panel recorders: every computed value worked by hand (AFE and port clock, escape dividers with the Alder Lake form, tLPX, the D-PHY
// words with their clamps, time-outs, DSI_TRANS_FUNC_CONF, the timings for single link, dual link, DSC and command mode, DSS_CTL),
// packets (short, long, LP/HS, VC, credits, routing), reads (maximum return size, short and long responses, acknowledge only,
// errors, lost payload, time-out), dispatch, ULPS, frame updates, VBT sequences, and the enable and disable orders with a failure at
// each step.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.stepping = step('B', 0);
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x7F;
  info.port_mask = 0x1FF;
  return info;
}

VbtMipiConfig config_888(uint8_t lanes = 4) {
  VbtMipiConfig c;
  c.lane_count = lanes;
  c.pixel_format = DsiPixelFormat::Rgb888;
  c.video_mode = DsiVideoMode::NonBurstSyncPulse;
  c.escape_clock_divider = 1;   // tLPX 100 ns
  c.tclk_prepare = 60, c.tclk_prepare_clkzero = 300, c.tclk_pre = 8;
  c.ths_prepare = 70, c.ths_prepare_hszero = 250, c.ths_exit = 120;
  c.hs_tx_timeout = 0x100000, c.lp_rx_timeout = 0x200000, c.turn_around_timeout = 0x10000;
  c.master_init_timer = 0x7D0;
  c.has_pps = true;
  c.panel_on_delay = 50, c.panel_off_delay = 30, c.panel_power_cycle_delay = 500;
  return c;
}

ModeTiming mode_1080p() {
  ModeTiming m;
  m.clock_khz = 148500;
  m.hdisplay = 1920, m.hblank_start = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.hblank_end = 2200, m.htotal = 2200;
  m.vdisplay = 1080, m.vblank_start = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vblank_end = 1125, m.vtotal = 1125;
  return m;
}

// ------------------------------------------------------------------ values
void test_clocks() {
  const VbtMipiConfig c = config_888();
  DsiClocks k;
  CHECK(dsi_clocks(info_of(Platform::TigerLake, 12), c, 148500, 24 * 16, &k) == DsiStatus::Ok);
  CHECK(k.afe_khz == 891000 && k.port_clock_khz == 178200 && k.esc_div == 45 && !k.adl && k.tlpx_ns == 100);
  // Alder Lake: word clock ceil(891000 / 160000) = 6, odd 7, M = 56, PHY divider 3.
  CHECK(dsi_clocks(info_of(Platform::AlderLakeP, 13), c, 148500, 24 * 16, &k) == DsiStatus::Ok);
  CHECK(k.adl && k.esc_div == 56 && k.adl_phy_div == 3);
  CHECK(dsi_clocks(info_of(Platform::AlderLakeS, 12), c, 50000, 24 * 16, &k) == DsiStatus::Ok);   // AFE 300 MHz: word 2 -> 3
  CHECK(k.afe_khz == 300000 && k.esc_div == 24 && k.adl_phy_div == 1);
  // DSC: 8 bpp compressed over 4 lanes; dual link halves the pixel clock already (8.6.7), so it is not done here.
  CHECK(dsi_clocks(info_of(Platform::TigerLake, 12), c, 148500, 8 * 16, &k) == DsiStatus::Ok && k.afe_khz == 297000 && k.esc_div == 15);
  // tLPX per divider; failures.
  VbtMipiConfig d = c;
  d.escape_clock_divider = 0;
  CHECK(dsi_clocks(info_of(Platform::IceLake, 11), d, 148500, 384, &k) == DsiStatus::Ok && k.tlpx_ns == 50);
  d.escape_clock_divider = 2;
  CHECK(dsi_clocks(info_of(Platform::IceLake, 11), d, 148500, 384, &k) == DsiStatus::Ok && k.tlpx_ns == 200);
  d.escape_clock_divider = 3;
  CHECK(dsi_clocks(info_of(Platform::IceLake, 11), d, 148500, 384, &k) == DsiStatus::BadConfig);
  d = c;
  d.lane_count = 0;
  CHECK(dsi_clocks(info_of(Platform::IceLake, 11), d, 148500, 384, &k) == DsiStatus::BadConfig);
  CHECK(dsi_clocks(info_of(Platform::GeminiLake, 10), c, 148500, 384, &k) == DsiStatus::NotSupported);
  CHECK(dsi_clocks(info_of(Platform::IceLake, 11), c, 148500, 0, &k) == DsiStatus::BadConfig);
  CHECK(dsi_clocks(info_of(Platform::IceLake, 11), c, 2'000'000, 384, &k) == DsiStatus::BadConfig);   // M = 600 > 511
}

void test_dphy_and_timeouts() {
  VbtMipiConfig c = config_888();
  DsiClocks k;
  CHECK(dsi_clocks(info_of(Platform::TigerLake, 12), c, 148500, 384, &k) == DsiStatus::Ok);
  DsiDphy d = dsi_dphy(info_of(Platform::TigerLake, 12), c, k);
  // prepare ceil(240/100) 3, zero ceil(240/100) 3, pre ceil(8/100) 1; HS prepare ceil(280/100) 3, zero ceil(180/100) 2, exit 2.
  CHECK(d.clk_prepare == 3 && d.clk_zero == 3 && d.clk_pre == 1 && d.hs_prepare == 3 && d.hs_zero == 2 && d.hs_exit == 2);
  CHECK(d.clk_word == (0x80000000u | 3u << 28 | 0x08000000u | 3u << 20 | 0x80000u | 1u << 16));
  CHECK(d.data_word == (0x80000000u | 3u << 24 | 0x800000u | 2u << 16 | 0x80u | 2u));
  CHECK(!d.write_ta);
  // Clamps at the field maxima.
  c.tclk_prepare = 250, c.tclk_prepare_clkzero = 2000, c.tclk_pre = 255, c.ths_prepare = 255, c.ths_prepare_hszero = 3000, c.ths_exit = 255;
  d = dsi_dphy(info_of(Platform::TigerLake, 12), c, k);
  CHECK(d.clk_prepare == 7 && d.clk_zero == 15 && d.clk_pre == 3 && d.hs_prepare == 7 && d.hs_zero == 15 && d.hs_exit == 3);
  c.ths_exit = 255 * 1;   // ceil(255/100) = 3
  c.tclk_prepare_clkzero = 10;   // below prepare: zero 0
  d = dsi_dphy(info_of(Platform::TigerLake, 12), c, k);
  CHECK(d.clk_zero == 0);
  // TA-sure on version 11 up to 800 MHz.
  DsiClocks icl = k;
  icl.afe_khz = 800000;
  CHECK(dsi_dphy(info_of(Platform::IceLake, 11), c, icl).write_ta && dsi_dphy(info_of(Platform::IceLake, 11), c, icl).ta_word == 0x80000000u);
  icl.afe_khz = 800001;
  CHECK(!dsi_dphy(info_of(Platform::IceLake, 11), c, icl).write_ta);
  // Time-outs: ceil(x * 8e6 / (100 * 891000 * 1000)).
  c = config_888();
  const DsiTimeouts t = dsi_timeouts(c, k);
  CHECK(t.hs_tx == 95 && t.lp_rx == 189 && t.turn_around == 6);
  c.hs_tx_timeout = 0xFFFFFFFFu;
  CHECK(dsi_timeouts(c, k).hs_tx == 0xFFFF);
}

void test_func_conf() {
  VbtMipiConfig c = config_888();
  DsiClocks k;
  CHECK(dsi_clocks(info_of(Platform::TigerLake, 12), c, 148500, 384, &k) == DsiStatus::Ok);
  // Video sync pulse, RGB888, continuous clock.
  CHECK(dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) == (3u << 28 | 3u << 16 | 3u << 8));
  c.video_mode = DsiVideoMode::Burst, c.bgr = true, c.eot_disabled = true, c.clock_stop = true, c.lp_clock_during_lpm = true,
  c.blanking_during_bllp = true;
  CHECK(dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) == (2u << 28 | 3u << 16 | 1u << 15 | 1u << 7 | 1u << 2 | 1u));
  // Version 11 has neither the LP clock nor the blanking bit.
  CHECK(dsi_func_conf(info_of(Platform::IceLake, 11), c, k, false) == (2u << 28 | 3u << 16 | 1u << 15 | 1u));
  // Formats, DSC, command mode, calibration at 1.5 GHz.
  c = config_888();
  c.pixel_format = DsiPixelFormat::Rgb565;
  CHECK(((dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) >> 16) & 7) == 0);
  c.pixel_format = DsiPixelFormat::Rgb666;
  CHECK(((dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) >> 16) & 7) == 1);
  c.pixel_format = DsiPixelFormat::Rgb666Loose;
  CHECK(((dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) >> 16) & 7) == 2);
  CHECK(((dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, true) >> 16) & 7) == 6);
  c.command_mode = true;
  CHECK((dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) & (0xBu << 27)) == (1u << 28 | 1u << 27));
  k.afe_khz = 1'500'000;
  CHECK(dsi_func_conf(info_of(Platform::TigerLake, 12), c, k, false) & (2u << 4));
}

void test_timings() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  VbtMipiConfig c = config_888();
  DsiTimingRegs t;
  CHECK(dsi_timings(tgl, c, mode_1080p(), 24, 0, &t) == DsiStatus::Ok);
  CHECK(t.video && t.htotal == (2199u << 16 | 1919u) && t.hsync == (2051u << 16 | 2007u) && t.vtotal == (1124u << 16 | 1079u));
  CHECK(t.vsync == (1088u << 16 | 1083u) && t.vsyncshift == 908 && t.write_vblank && t.vblank == (1124u << 16 | 1079u));
  CHECK(dsi_timings(info_of(Platform::IceLake, 11), c, mode_1080p(), 24, 0, &t) == DsiStatus::Ok && !t.write_vblank);
  // Dual link front/back with 4 pixels of overlap: 964 active of 1100, sync 1004-1026.
  c.dual_link = 1, c.pixel_overlap = 4;
  CHECK(dsi_timings(tgl, c, mode_1080p(), 24, 0, &t) == DsiStatus::Ok);
  CHECK(t.htotal == (1099u << 16 | 963u) && t.hsync == (1025u << 16 | 1003u) && t.vsyncshift == (1004u - 550u));
  c.dual_link = 2;   // pixel alternate: no overlap in the active area
  CHECK(dsi_timings(tgl, c, mode_1080p(), 24, 0, &t) == DsiStatus::Ok && (t.htotal & 0xFFFF) == 959);
  // DSC at 8 bpp: a third, rounded up (the 44-pixel sync pulse becomes 14: burst mode, no sync pulses).
  c = config_888();
  c.video_mode = DsiVideoMode::Burst;
  CHECK(dsi_timings(tgl, c, mode_1080p(), 24, 128, &t) == DsiStatus::Ok);
  CHECK(t.htotal == (733u << 16 | 639u) && t.hsync == (683u << 16 | 669u));
  c.video_mode = DsiVideoMode::NonBurstSyncPulse;
  CHECK(dsi_timings(tgl, c, mode_1080p(), 24, 128, &t) == DsiStatus::BadMode);
  // Command mode: htotal = hactive + 160, vtotal = vactive + ceil(400 µs x 148.5 MHz / 2080) = 1080 + 29; no sync registers.
  c.command_mode = true;
  CHECK(dsi_timings(tgl, c, mode_1080p(), 24, 128, &t) == DsiStatus::Ok);   // no DSC scaling in command mode
  CHECK(!t.video && t.htotal == (2079u << 16 | 1919u) && t.vtotal == (1108u << 16 | 1079u) && t.hsync == 0);
  // Constraints.
  c = config_888();
  ModeTiming m = mode_1080p();
  m.hdisplay = 200, m.hsync_start = 300, m.hsync_end = 340, m.htotal = 400;
  CHECK(dsi_timings(tgl, c, m, 24, 0, &t) == DsiStatus::BadMode);
  m = mode_1080p();
  m.hsync_end = m.hsync_start + 10;   // a 10-pixel sync pulse
  CHECK(dsi_timings(tgl, c, m, 24, 0, &t) == DsiStatus::BadMode);
  c.video_mode = DsiVideoMode::Burst;   // fine without sync pulses
  CHECK(dsi_timings(tgl, c, m, 24, 0, &t) == DsiStatus::Ok);
  m = mode_1080p();
  m.hsync_end = m.htotal - 8;   // an 8-pixel back porch with sync pulses
  c.video_mode = DsiVideoMode::NonBurstSyncPulse;
  CHECK(dsi_timings(tgl, c, m, 24, 0, &t) == DsiStatus::BadMode);
  m = mode_1080p();
  m.hdisplay = 1922, m.hblank_start = 1922;
  c.pixel_format = DsiPixelFormat::Rgb666Loose;
  CHECK(dsi_timings(tgl, c, m, 24, 0, &t) == DsiStatus::BadMode);
  m = mode_1080p();
  m.htotal = 70000;
  CHECK(dsi_timings(tgl, config_888(), m, 24, 0, &t) == DsiStatus::BadMode);
  m = mode_1080p();
  m.hsync_start = 1900;
  CHECK(dsi_timings(tgl, config_888(), m, 24, 0, &t) == DsiStatus::BadMode);

  // DSS_CTL for dual link.
  DsiDualLink dl;
  c = config_888();
  CHECK(dsi_dual_link(tgl, c, 0, 1920, &dl) == DsiStatus::Ok && dl.dss_ctl1 == 0 && dl.dss_ctl1_reg == 0);
  c.dual_link = 1, c.pixel_overlap = 4;
  CHECK(dsi_dual_link(info_of(Platform::IceLake, 11), c, 0, 1920, &dl) == DsiStatus::Ok);
  CHECK(dl.dss_ctl1_reg == 0x67400 && dl.dss_ctl2_reg == 0x67404 && dl.dss_ctl1 == (1u << 31 | 4u << 16 | 964u) && dl.dss_ctl2 == 964);
  CHECK(dsi_dual_link(tgl, c, 1, 1920, &dl) == DsiStatus::Ok && dl.dss_ctl1_reg == 0x78200 && dl.dss_ctl2_reg == 0x78204);
  CHECK(dsi_dual_link(tgl, c, 0, 3000, &dl) == DsiStatus::BadMode);   // 1504 > 1440
  c.dual_link = 2;
  CHECK(dsi_dual_link(tgl, c, 0, 3000, &dl) == DsiStatus::Ok && dl.dss_ctl1 == (1u << 31 | 1u << 24 | 4u << 16) && dl.dss_ctl2 == 0);
  c.pixel_overlap = 16;
  CHECK(dsi_dual_link(tgl, c, 0, 1920, &dl) == DsiStatus::BadConfig);
  CHECK(dsidt::is_long(0x39) && dsidt::is_long(0x29) && dsidt::is_long(0x0A) && !dsidt::is_long(0x15) && !dsidt::is_long(0x37) &&
        !dsidt::is_long(0x06));
}

// ------------------------------------------------------------------ the transcoder model
struct Model {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  struct Sent {
    uint8_t dsi;
    uint32_t header;
    std::vector<uint32_t> payload;
  };
  std::vector<Sent> sent;
  std::vector<uint32_t> pending_payload[2];
  uint32_t header_credits = 16, payload_credits = 64;
  // The panel's answer to the next BTA.
  enum class Answer { Short1, Short2, Long, AckOnly, Error, Nothing, Lost, WrongType } answer = Answer::Short1;
  std::vector<uint8_t> long_data = {0x11, 0x22, 0x33, 0x44, 0x55};
  std::deque<uint32_t> rx_queue[2];
  bool link_ready = true, buf_follows = true, transconf_follows = true, ulps_follows = true, lp_stuck = false;
  uint32_t btas = 0;

  Model() {
    for (uint8_t d = 0; d < 2; ++d) {
      const uint32_t s = 0x800u * d;
      r.define(0x6B0D0 + s).on_read([this](uint64_t) { return uint64_t(header_credits) << 8 | payload_credits; });
      r.define(0x6B104 + s).on_write([this, d](uint64_t v) { pending_payload[d].push_back(uint32_t(v)); });
      r.define(0x6B100 + s).on_write([this, d](uint64_t v) {
        sent.push_back({d, uint32_t(v), pending_payload[d]});
        pending_payload[d].clear();
      });
      r.define(0x6B074 + s).write_one_to_clear();
      r.define(0x6B0D8 + s).on_write([this, d, s](uint64_t v) {
        uint64_t now = v;
        if (v & dsireg::kLpBtaRequest) {
          ++btas;
          now &= ~uint64_t(dsireg::kLpBtaRequest);
          bta(d);
        }
        if ((v & dsireg::kLpEnterUlps) && ulps_follows) now |= dsireg::kLpInUlps;
        if (lp_stuck) now |= dsireg::kLpTxInProgress;
        r.poke(0x6B0D8 + s, now);
      });
      r.define(0x6B0E4 + s).on_read([this, d](uint64_t) {
        if (rx_queue[d].empty()) return uint64_t(0);
        const uint32_t v = rx_queue[d].front();
        rx_queue[d].pop_front();
        r.poke_bits(0x6B0D4 + 0x800u * d, 0, 0);   // (the count below is recomputed on each read of RXCTL)
        return uint64_t(v);
      });
      r.define(0x6B0D4 + s).on_read([this, d](uint64_t v) { return (v & ~uint64_t(0xFF)) | rx_queue[d].size(); });
      // TRANS_DDI_FUNC_CTL -> link ready; TRANSCONF -> state.
      const uint32_t func = 0x6B400 + s, conf = 0x7B008 + s;
      r.define(func).on_write([this, s](uint64_t v) {
        if ((v >> 31) && link_ready) r.poke_bits(0x6B030 + s, dsireg::kLinkReady);
        if (!(v >> 31)) r.poke_bits(0x6B030 + s, 0, dsireg::kLinkReady);
      });
      r.define(0x6B030 + s).on_write([this, s](uint64_t v) {
        // FUNC_CONF writes keep the read-only link-ready bit.
        const uint64_t ready = r.peek(0x6B030 + s) & dsireg::kLinkReady;
        r.poke(0x6B030 + s, (v & ~uint64_t(dsireg::kLinkReady)) | ready);
      });
      r.define(conf).on_write([this, conf](uint64_t v) {
        if (transconf_follows) r.poke(conf, (v & ~uint64_t(kTransconfStateEnable)) | ((v >> 31) ? kTransconfStateEnable : 0u));
      });
      const uint32_t buf = 0x64000 + 0x100u * d;
      r.poke(buf, dsireg::kBufIdle);
      r.define(buf).on_write([this, buf](uint64_t v) {
        if (!buf_follows) return;
        r.poke(buf, (v & ~uint64_t(dsireg::kBufIdle)) | ((v >> 31) ? 0u : dsireg::kBufIdle));
      });
    }
  }

  void bta(uint8_t d) {
    const uint32_t s = 0x800u * d;
    // The read request is the last header sent on this transcoder.
    uint8_t command = 0;
    for (auto it = sent.rbegin(); it != sent.rend(); ++it)
      if (it->dsi == d) {
        command = uint8_t(it->header >> 8);
        break;
      }
    switch (answer) {
      case Answer::Short1: r.poke(0x6B0E0 + s, 0x21u | uint32_t(command ^ 0xFF) << 8); r.poke_bits(0x6B074 + s, dsireg::kIdentRxDataOrBta); break;
      case Answer::Short2: r.poke(0x6B0E0 + s, 0x22u | 0xBEEFu << 8); r.poke_bits(0x6B074 + s, dsireg::kIdentRxDataOrBta); break;
      case Answer::Long:
      case Answer::Lost: {
        r.poke(0x6B0E0 + s, 0x1Cu | uint32_t(long_data.size()) << 8);
        for (size_t i = 0; i < long_data.size(); i += 4) {
          uint32_t w = 0;
          for (size_t j = 0; j < 4 && i + j < long_data.size(); ++j) w |= uint32_t(long_data[i + j]) << (8 * j);
          rx_queue[d].push_back(w);
        }
        if (answer == Answer::Lost) r.poke_bits(0x6B0D4 + s, dsireg::kRxPayloadLost);
        r.poke_bits(0x6B074 + s, dsireg::kIdentRxDataOrBta);
        break;
      }
      case Answer::AckOnly: r.poke_bits(0x6B074 + s, dsireg::kIdentNonTeTrigger); break;
      case Answer::Error: r.poke(0x6B0E0 + s, 0x02); r.poke_bits(0x6B074 + s, dsireg::kIdentRxDataOrBta | 0x0100u); break;
      case Answer::WrongType: r.poke(0x6B0E0 + s, 0x21u); r.poke_bits(0x6B074 + s, dsireg::kIdentRxDataOrBta); break;
      case Answer::Nothing: break;
    }
  }
  std::vector<uint32_t> headers(uint8_t d) const {
    std::vector<uint32_t> h;
    for (const Sent& s : sent)
      if (s.dsi == d) h.push_back(s.header);
    return h;
  }
};

constexpr uint32_t kLp = dsireg::kHdrLpData, kHs = dsireg::kHdrPipelineFlush, kPresent = dsireg::kHdrPayloadPresent;

void test_packets() {
  Model m;
  IntelDisplaySklDsiHost host(m.r, m.time);
  // Short DCS write with one parameter, LP.
  const uint8_t brightness[2] = {0x51, 0x80};
  CHECK(host.dcs_write(0, ConstByteView(brightness), false));
  CHECK(m.sent.back().header == (kLp | 0x8051u << 8 | 0x15u) && m.sent.back().payload.empty());
  const uint8_t one[1] = {0x29};
  CHECK(host.dcs_write(0, ConstByteView(one), true) && m.sent.back().header == (kHs | 0x29u << 8 | 0x05u));
  // Long DCS write in HS: payload dwords little-endian and zero padded, word count 5.
  const uint8_t five[5] = {0x2C, 1, 2, 3, 4};
  CHECK(host.dcs_write(0, ConstByteView(five), true));
  CHECK(m.sent.back().header == (kPresent | kHs | 5u << 8 | 0x39u) && m.sent.back().payload == (std::vector<uint32_t>{0x0302012Cu, 4u}));
  // Virtual channel and the vertical blank fence.
  DsiPacket p;
  p.data_type = dsidt::kGenericShortWrite2;
  const uint8_t two[2] = {0xAA, 0xBB};
  p.payload = ConstByteView(two);
  p.virtual_channel = 2;
  p.vblank_fence = true;
  CHECK(host.send(0, p) == DsiStatus::Ok && m.sent.back().header == (kLp | dsireg::kHdrVblankFence | 0xBBAAu << 8 | 2u << 6 | 0x23u));
  // 256 bytes fit (64 dwords), 257 do not; three parameters in a short packet do not.
  std::vector<uint8_t> big(256, 7);
  p = DsiPacket();
  p.data_type = dsidt::kGenericLongWrite;
  p.payload = ConstByteView(big.data(), big.size());
  CHECK(host.send(0, p) == DsiStatus::Ok && m.sent.back().payload.size() == 64 && (m.sent.back().header >> 8 & 0xFFFF) == 256);
  big.push_back(7);
  p.payload = ConstByteView(big.data(), big.size());
  CHECK(host.send(0, p) == DsiStatus::TooLong);
  const uint8_t three[3] = {1, 2, 3};
  p.data_type = dsidt::kDcsShortWrite1;
  p.payload = ConstByteView(three);
  CHECK(host.send(0, p) == DsiStatus::TooLong);
  CHECK(!host.dcs_write(0, ConstByteView(), false));
  // No credits: 100 µs, then CreditTimeout.
  m.header_credits = 0;
  const uint64_t t0 = m.time.now_us();
  CHECK(host.dcs_write(0, ConstByteView(one), false) == false && m.time.now_us() - t0 >= 100);
  m.header_credits = 16, m.payload_credits = 0;
  p.data_type = dsidt::kDcsLongWrite;
  p.payload = ConstByteView(five);
  CHECK(host.send(0, p) == DsiStatus::CreditTimeout);
  m.payload_credits = 64;
  // Routing: only DSI 1 active, a packet for port 0 goes there.
  host.set_active(2);
  CHECK(host.dcs_write(0, ConstByteView(one), false) && m.sent.back().dsi == 1);
  host.set_active(3);
  CHECK(host.dcs_write(0, ConstByteView(one), false) && m.sent.back().dsi == 0);
  CHECK(host.dcs_write(1, ConstByteView(one), false) && m.sent.back().dsi == 1);
  m.r.set_dead(true);
  CHECK(host.send(0, p) == DsiStatus::CreditTimeout);
}

void test_reads() {
  Model m;
  IntelDisplaySklDsiHost host(m.r, m.time);
  uint8_t b1[1] = {};
  // A one-byte DCS read: maximum return size 1, the request, the BTA; the response's data byte.
  CHECK(host.dcs_read(0, 0x0A, ByteView(b1)) && b1[0] == (0x0A ^ 0xFF));
  CHECK(m.headers(0) == (std::vector<uint32_t>{kLp | 1u << 8 | 0x37u, kLp | 0x0Au << 8 | 0x06u}) && m.btas == 1);
  CHECK(m.r.peek(0x6B0D4) & dsireg::kRxReadUnloadsDw);
  // The same size again: no new maximum.
  CHECK(host.dcs_read(0, 0x0B, ByteView(b1)) && m.headers(0).size() == 3);
  // Two bytes.
  uint8_t b2[2] = {};
  m.answer = Model::Answer::Short2;
  CHECK(host.dcs_read(0, 0x52, ByteView(b2)) && b2[0] == 0xEF && b2[1] == 0xBE && m.headers(0)[3] == (kLp | 2u << 8 | 0x37u));
  // A long response of 5 bytes over two dwords.
  uint8_t b5[5] = {};
  m.answer = Model::Answer::Long;
  CHECK(host.dcs_read(0, 0xA1, ByteView(b5)) && b5[0] == 0x11 && b5[4] == 0x55 && m.rx_queue[0].empty());
  // Failures: only an acknowledge, an error report, nothing (100 ms), a lost payload, the wrong type, the wrong length, too much.
  m.answer = Model::Answer::AckOnly;
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b5)) == DsiStatus::NoResponse);
  m.answer = Model::Answer::Error;
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b5)) == DsiStatus::NoResponse);
  m.answer = Model::Answer::Nothing;
  const uint64_t t0 = m.time.now_us();
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b5)) == DsiStatus::NoResponse && m.time.now_us() - t0 >= 100'000);
  m.answer = Model::Answer::Lost;
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b5)) == DsiStatus::NoResponse);
  m.r.poke_bits(0x6B0D4, 0, dsireg::kRxPayloadLost);
  m.rx_queue[0].clear();
  m.answer = Model::Answer::WrongType;
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b5)) == DsiStatus::BadResponse);
  m.answer = Model::Answer::Long;
  uint8_t b4[4] = {};
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b4)) == DsiStatus::BadResponse);   // 5 bytes came
  m.rx_queue[0].clear();
  uint8_t b31[31] = {};
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(b1), ByteView(b31)) == DsiStatus::TooLong);
  CHECK(host.read(0, dsidt::kDcsLongWrite, ConstByteView(b1), ByteView(b1)) == DsiStatus::BadConfig);
  // A generic read with two parameters on DSI 1.
  host.set_active(3);
  m.answer = Model::Answer::Short1;
  const uint8_t params[2] = {0x10, 0x20};
  CHECK(host.read(1, dsidt::kGenericRead2, ConstByteView(params), ByteView(b1)) == DsiStatus::Ok);
  CHECK(m.headers(1).back() == (kLp | 0x2010u << 8 | 0x24u));
}

void test_dispatch_ulps_frames() {
  Model m;
  IntelDisplaySklDsiHost host(m.r, m.time);
  CHECK(host.wait_dispatch(0) == DsiStatus::Ok && m.sent.back().header == (kLp | 0x05u));   // a DCS NOP
  m.header_credits = 15;
  CHECK(host.wait_dispatch(0) == DsiStatus::CreditTimeout);
  m.header_credits = 16;
  m.lp_stuck = true;
  m.r.poke(0x6B0D8, dsireg::kLpTxInProgress);
  CHECK(host.wait_dispatch(0) == DsiStatus::CreditTimeout);
  m.lp_stuck = false;
  m.r.poke(0x6B0D8, dsireg::kLpUlpsTypeLp11);
  CHECK(host.enter_ulps(0) == DsiStatus::Ok && (m.r.peek(0x6B0D8) & (dsireg::kLpUlpsTypeLp11 | dsireg::kLpEnterUlps)) == dsireg::kLpEnterUlps);
  m.ulps_follows = false;
  m.r.poke(0x6B0D8, 0);
  CHECK(host.enter_ulps(0) == DsiStatus::UlpsTimeout);
  CHECK(host.frame_update(0) && (m.r.peek(0x6B034) & (1u << 31)));
  m.r.poke(0x6B034, dsireg::kFrameInProgress);
  CHECK(!host.frame_update(0));
  host.set_periodic_update(0, true);
  CHECK(m.r.peek(0x6B034) & (1u << 29));
  host.set_periodic_update(0, false);
  CHECK(!(m.r.peek(0x6B034) & (1u << 29)));
}

// ------------------------------------------------------------------ sequences and the enable / disable orders
struct Recorder final : IDsiHooks, IDsiPanelHooks {
  std::vector<std::string>* log;
  std::string fail;
  explicit Recorder(std::vector<std::string>* l) : log(l) {}
  bool step(const std::string& s) {
    log->push_back(s);
    return s != fail;
  }
  bool io_power(uint8_t d, bool on) override { return step(std::string("io") + char('0' + d) + (on ? "+" : "-")); }
  bool pll_enable(uint8_t ports, uint32_t clock) override { return step("pll" + std::to_string(ports) + ":" + std::to_string(clock)); }
  void ddi_clock_gate(uint8_t d, bool gated) override { (void)step(std::string("gate") + char('0' + d) + (gated ? "+" : "-")); }
  bool lanes_power_up(uint8_t d, uint32_t lanes) override { return step(std::string("lanes") + char('0' + d) + ":" + std::to_string(lanes)); }
  bool write_dsc_pps() override { return step("pps"); }
  void disable_dsc_and_scaler() override { (void)step("dsc-off"); }
  bool backlight(bool on) override { return step(on ? "bl+" : "bl-"); }
  bool gpio(const MipiElement& e) override { return step("gpio" + std::to_string(e.gpio_number) + "=" + std::to_string(e.gpio_level)); }
  bool i2c(const MipiElement& e) override { return step("i2c" + std::to_string(e.i2c_address)); }
  bool spi(const MipiElement&) override { return step("spi"); }
  bool pmic(const MipiElement&) override { return step("pmic"); }
};

// Version 3 element streams: each sequence logs itself through a GPIO element numbered by the sequence.
struct Sequences {
  std::vector<uint8_t> streams[uint32_t(MipiSequence::Count)];
  VbtMipiSequences seq;
  Sequences() {
    seq.version = 3;
    for (uint32_t i = 1; i < uint32_t(MipiSequence::Count); ++i) {
      streams[i] = {uint8_t(MipiElementType::Gpio), 3, 0, uint8_t(i), 1, 0};
      seq.sequence[i] = ConstByteView(streams[i].data(), streams[i].size());
    }
    // Init OTP sends a DCS long write in LP on port 0, waits 1000 µs, an unknown element 9 (skipped), an I2C write.
    streams[uint32_t(MipiSequence::InitOtp)] = {uint8_t(MipiElementType::SendPacket), 8, 0, 0x39, 4, 0, 0xB0, 1, 2, 3,
                                                uint8_t(MipiElementType::Delay), 4, 0xE8, 0x03, 0, 0,
                                                9, 2, 0xAA, 0xBB,
                                                uint8_t(MipiElementType::I2c), 8, 0, 0, 1, 0x2C, 0, 0x10, 1, 0x55,
                                                0};
    seq.sequence[uint32_t(MipiSequence::InitOtp)] = ConstByteView(streams[2].data(), streams[2].size());
  }
};

void test_sequences() {
  Model m;
  IntelDisplaySklDsiHost host(m.r, m.time);
  std::vector<std::string> log;
  Recorder rec(&log);
  Sequences s;
  IntelDisplaySklMipiSequences runner(host, m.time, s.seq, rec);
  const uint64_t t0 = m.time.now_us();
  CHECK(runner.run(MipiSequence::InitOtp) == DsiStatus::Ok);
  CHECK(m.sent.size() == 1 && m.sent[0].header == (kPresent | kLp | 4u << 8 | 0x39u) && m.sent[0].payload == std::vector<uint32_t>{0x030201B0u});
  CHECK(m.time.now_us() - t0 >= 1000 && log == std::vector<std::string>{"i2c44"});
  CHECK(runner.run(MipiSequence::PowerOn) == DsiStatus::Ok && log.back() == "gpio10=1");
  // A refused element, a malformed stream, an absent sequence, a sequence id out of range.
  rec.fail = "gpio3=1";
  CHECK(runner.run(MipiSequence::DisplayOn) == DsiStatus::SequenceFailed);
  rec.fail.clear();
  s.streams[uint32_t(MipiSequence::TearOn)] = {uint8_t(MipiElementType::Gpio), 9, 0};
  s.seq.sequence[uint32_t(MipiSequence::TearOn)] = ConstByteView(s.streams[8].data(), s.streams[8].size());
  CHECK(runner.run(MipiSequence::TearOn) == DsiStatus::SequenceFailed);
  s.seq.sequence[uint32_t(MipiSequence::TearOff)] = ConstByteView();
  CHECK(runner.run(MipiSequence::TearOff) == DsiStatus::Ok);
  CHECK(runner.run(MipiSequence::Count) == DsiStatus::SequenceFailed);
  // A packet that finds no credit.
  m.header_credits = 0;
  CHECK(runner.run(MipiSequence::InitOtp) == DsiStatus::CreditTimeout);
}

struct Bench {
  Model m;
  IntelDisplaySklDsiHost host{m.r, m.time};
  std::vector<std::string> log;
  Recorder rec{&log};
  Sequences s;
  IntelDisplaySklMipiSequences runner{host, m.time, s.seq, rec};
  DisplayInfo info;
  IntelDisplaySklDsi dsi;
  explicit Bench(const DisplayInfo& i) : info(i), dsi(m.r, m.time, info, host, runner, rec) {
    // The sequences log as GPIO numbers; give them names.
  }
  bool logged(const std::string& s) const {
    for (const auto& l : log)
      if (l == s) return true;
    return false;
  }
  size_t index(const std::string& s) const {
    for (size_t i = 0; i < log.size(); ++i)
      if (log[i] == s) return i;
    return 999;
  }
};

DsiOutput output_tgl(bool dual = false) {
  DsiOutput o;
  o.config = config_888();
  o.ports = dual ? 3 : 1;
  o.config.dual_link = dual ? 1 : 0;
  o.config.pixel_overlap = dual ? 4 : 0;
  o.pipe = 0;
  o.mode = mode_1080p();
  if (dual) o.mode.clock_khz = 148500 / 2;
  o.bpp = 24;
  return o;
}

std::string seq(MipiSequence s) { return "gpio" + std::to_string(uint32_t(s)) + "=1"; }

void test_enable_disable() {
  Bench b(info_of(Platform::TigerLake, 12));
  const DsiOutput o = output_tgl();
  CHECK(b.dsi.enable(o) == DsiStatus::Ok && b.dsi.enabled());
  // The order of the other layers' steps and the sequences.
  CHECK(b.index(seq(MipiSequence::PowerOn)) < b.index(seq(MipiSequence::DeassertReset)));
  CHECK(b.index(seq(MipiSequence::DeassertReset)) < b.index("io0+") && b.index("io0+") < b.index("pll1:178200"));
  CHECK(b.index("pll1:178200") < b.index("lanes0:4") && b.index("lanes0:4") < b.index("gate0+"));
  CHECK(b.index("gate0+") < b.index("i2c44") && b.index("i2c44") < b.index(seq(MipiSequence::DisplayOn)));
  CHECK(b.index(seq(MipiSequence::DisplayOn)) < b.index("bl+") && b.index("bl+") < b.index(seq(MipiSequence::BacklightOn)));
  CHECK(!b.logged("pps") && !b.logged("io1+"));
  // The panel-on delay (5 ms) between Power On and Deassert Reset happened.
  // Registers: IO mode, escape dividers, the D-PHY and DSI copies, T_INIT, time-outs, FUNC_CONF, FUNC_CTL, timings, TRANSCONF.
  auto& r = b.m.r;
  CHECK(r.peek(0x6B094) == 1 && (r.peek(0x6B090) & 0x1FF) == 45 && (r.peek(0x162190) & 0x1FF) == 45);
  CHECK(r.peek(0x162180) == r.peek(0x6B080) && r.peek(0x6B080) == (0x80000000u | 3u << 28 | 0x08000000u | 3u << 20 | 0x80000u | 1u << 16));
  CHECK(r.peek(0x162184) == r.peek(0x6B084) && r.writes_to(0x6B098).empty() && r.writes_to(0x162188).empty());
  CHECK((r.peek(0x6B088) & 0xFFFF) == 0x7D0 && (r.peek(0x6B044) >> 16) == 95 && (r.peek(0x6B048) & 0xFFFF) == 189 && (r.peek(0x6B04C) & 0xFFFF) == 6);
  CHECK((r.peek(0x6B030) & ~dsireg::kLinkReady) == (3u << 28 | 3u << 16 | 3u << 8) && (r.peek(0x6B030) & dsireg::kLinkReady));
  CHECK(r.peek(0x6B400) == (1u << 31 | 3u << 1));
  CHECK(r.peek(0x6B000) == (2199u << 16 | 1919u) && r.peek(0x6B008) == (2051u << 16 | 2007u) && r.peek(0x6B00C) == (1124u << 16 | 1079u));
  CHECK(r.peek(0x6B010) == (1124u << 16 | 1079u) && r.peek(0x6B028) == 908);
  CHECK(r.peek(0x7B008) == (kTransconfEnable | kTransconfStateEnable) && (r.peek(0x64000) >> 31) && !(r.peek(0x64000) & dsireg::kBufIdle));
  CHECK(r.writes_to(0x48400).empty());   // video mode: no TE pin
  CHECK(r.writes_to(0x6B0C0).empty() && r.writes_to(0x42080).empty());
  // Combo PHY lane sequence and swing on PHY A.
  CHECK(!(r.peek(phy::IclPortTxDw4Aux(0)) & phy::kLoadgenSelect.mask()) && (r.peek(phy::IclPortTxDw4Ln(0, 0)) & phy::kLoadgenSelect.mask()) &&
        !(r.peek(phy::IclPortTxDw4Ln(2, 0)) & phy::kLoadgenSelect.mask()) && (r.peek(phy::IclPortTxDw4Ln(3, 0)) & phy::kLoadgenSelect.mask()));
  CHECK((r.peek(phy::IclPortTxDw2Ln(1, 0)) & 0x7FF) == (5u << 8 | 0x98u) && (r.peek(phy::IclPortTxDw2Aux(0)) & 0x3800) == 2u << 11);
  CHECK((r.peek(phy::IclPortPcsDw1Aux(0)) & 0xC) == 0 && (r.peek(phy::IclPortPcsDw1Ln(2, 0)) & 0xC) == 4);
  CHECK((r.peek(phy::IclPortTxDw4Ln(1, 0)) & 0x3FFFF) == 0x3F && (r.peek(phy::IclPortTxDw5Ln(3, 0)) >> 29) == 7 &&
        (r.peek(phy::IclPortTxDw5Ln(3, 0)) & 0x1C0038) == (2u << 18 | 6u << 3));
  CHECK((r.peek(phy::IclPortClDw5(0)) & 3) == 3);
  // Maximum return size 4 x RXCTL's count (0 here), then Init OTP, then the NOP of the dispatch wait.
  const auto h = b.m.headers(0);
  CHECK(h.size() >= 3 && h[0] == (kLp | 0x37u) && h[1] == (kPresent | kLp | 4u << 8 | 0x39u) && h[2] == (kLp | 0x05u));

  // Disable: the order of 12.15.1.
  b.log.clear();
  CHECK(b.dsi.disable(o) == DsiStatus::Ok && !b.dsi.enabled());
  CHECK(b.index(seq(MipiSequence::BacklightOff)) < b.index("bl-") && b.index("bl-") < b.index(seq(MipiSequence::DisplayOff)));
  CHECK(b.index(seq(MipiSequence::DisplayOff)) < b.index("dsc-off") && b.index("dsc-off") < b.index("gate0-"));
  CHECK(b.index("gate0-") < b.index("io0-") && b.index("io0-") < b.index(seq(MipiSequence::AssertReset)));
  CHECK(b.index(seq(MipiSequence::AssertReset)) < b.index(seq(MipiSequence::PowerOff)));
  CHECK(!(r.peek(0x7B008) >> 31) && !(r.peek(0x6B400) >> 31) && !(r.peek(0x64000) >> 31) && r.peek(0x6B094) == 0 &&
        (r.peek(0x6B0D8) & dsireg::kLpInUlps));
  CHECK(b.dsi.disable(o) == DsiStatus::Ok);   // already off
  // Enabling right away waits out the 50 ms power cycle (counted from the disable).
  const uint64_t t0 = b.m.time.now_us();
  b.log.clear();
  CHECK(b.dsi.enable(o) == DsiStatus::Ok && b.m.time.now_us() - t0 >= 50'000);
}

void test_variants() {
  // Dual link on Ice Lake, command mode, pipe B, DSC: port sync, DSS_CTL, the TE pin, the chicken bit, the TA copies, the PPS.
  {
    Bench b(info_of(Platform::IceLake, 11));
    DsiOutput o = output_tgl(true);
    o.config.command_mode = true;
    o.pipe = 1;
    o.dsc_bpp_x16 = 8 * 16;
    CHECK(b.dsi.enable(o) == DsiStatus::Ok);
    auto& r = b.m.r;
    CHECK(b.logged("io0+") && b.logged("io1+") && b.logged("pll3:29700") && b.logged("lanes1:4") && b.logged("pps"));
    CHECK((r.peek(0x6B404) & (1u << 4)) && (r.peek(0x6BC04) & (1u << 4)));
    CHECK(r.peek(0x67400) == (1u << 31 | 4u << 16 | 964u) && (r.peek(0x67404) & 0xFFF) == 964);
    CHECK((r.peek(0x48400) & (1u << 31 | 1u << 19)) == (1u << 31 | 1u << 19) && (r.peek(0x42080) & (1u << 23)));
    CHECK(r.peek(0x6B400) == (1u << 31 | 3u << 1 | 0x5000u) && r.peek(0x6BC00) == r.peek(0x6B400));
    CHECK(!r.writes_to(0x6B098).empty() && !r.writes_to(0x6C188).empty());   // AFE 99 MHz: TA-sure written
    CHECK((r.peek(0x6B030) & (0xFu << 27)) == (1u << 28 | 1u << 27) && ((r.peek(0x6B030) >> 16) & 7) == 6);
    CHECK(r.writes_to(0x6B008).empty() && r.peek(0x6B000) == ((964u + 160u - 1u) << 16 | 963u));
    CHECK(r.peek(0x7B008) >> 31 && r.peek(0x7B808) >> 31);
    // Disable clears the TE pin and the port sync.
    b.log.clear();
    CHECK(b.dsi.disable(o) == DsiStatus::Ok && !(r.peek(0x48400) >> 31) && !(r.peek(0x6B404) & (1u << 4)));
  }
  // Alder Lake-P: the PHY escape divider, the version 13 guard band; Jasper Lake: the AFE-over-PPI strap.
  {
    Bench b(info_of(Platform::AlderLakeP, 13));
    CHECK(b.dsi.enable(output_tgl()) == DsiStatus::Ok);
    CHECK(((b.m.r.peek(0x1621A0) >> 16) & 0xFF) == 3 && (b.m.r.peek(0x6B090) & 0x1FF) == 56 && ((b.m.r.peek(0x6B0C0) >> 12) & 0xF) == 4);
    Bench j(info_of(Platform::JasperLake, 11));
    CHECK(j.dsi.enable(output_tgl()) == DsiStatus::Ok && (j.m.r.peek(0x162194) & (1u << 7)));
    CHECK((j.m.r.peek(phy::IclPortPcsDw1Ln(0, 0)) & 0xC) == 4);
    Bench icl(info_of(Platform::IceLake, 11));
    CHECK(icl.dsi.enable(output_tgl()) == DsiStatus::Ok && icl.m.r.writes_to(phy::IclPortPcsDw1Ln(0, 0)).size() == 1);   // keeper only
  }
  // Refusals before any hardware is touched.
  {
    Bench b(info_of(Platform::TigerLake, 12));
    DsiOutput o = output_tgl();
    o.ports = 3;   // two ports without dual link
    CHECK(b.dsi.enable(o) == DsiStatus::BadConfig && b.log.empty() && b.m.r.writes().empty());
    o = output_tgl();
    o.mode.hsync_end = o.mode.hsync_start + 4;
    CHECK(b.dsi.enable(o) == DsiStatus::BadMode && b.log.empty());
    o = output_tgl();
    o.ports = 4;
    CHECK(b.dsi.enable(o) == DsiStatus::NotSupported);
    Bench g(info_of(Platform::GeminiLake, 10));
    CHECK(g.dsi.enable(output_tgl()) == DsiStatus::NotSupported);
  }
}

void test_failures() {
  struct Case {
    const char* name;
    void (*setup)(Bench&);
    DsiStatus want;
    bool io_released;
  };
  const Case cases[] = {
      {"power on", [](Bench& b) { b.rec.fail = seq(MipiSequence::PowerOn); }, DsiStatus::SequenceFailed, false},
      {"io power", [](Bench& b) { b.rec.fail = "io0+"; }, DsiStatus::HookFailed, true},
      {"pll", [](Bench& b) { b.rec.fail = "pll1:178200"; }, DsiStatus::HookFailed, true},
      {"lanes", [](Bench& b) { b.rec.fail = "lanes0:4"; }, DsiStatus::HookFailed, true},
      {"buffer", [](Bench& b) { b.m.buf_follows = false; }, DsiStatus::BufferNotIdle, true},
      {"link ready", [](Bench& b) { b.m.link_ready = false; }, DsiStatus::LinkNotReady, true},
      {"init otp", [](Bench& b) { b.rec.fail = "i2c44"; }, DsiStatus::SequenceFailed, true},
      {"transconf", [](Bench& b) { b.m.transconf_follows = false; }, DsiStatus::TranscoderTimeout, true},
      {"display on", [](Bench& b) { b.rec.fail = seq(MipiSequence::DisplayOn); }, DsiStatus::SequenceFailed, true},
      {"backlight", [](Bench& b) { b.rec.fail = "bl+"; }, DsiStatus::HookFailed, true},
      {"backlight on", [](Bench& b) { b.rec.fail = seq(MipiSequence::BacklightOn); }, DsiStatus::SequenceFailed, true},
  };
  for (const Case& c : cases) {
    Bench b(info_of(Platform::TigerLake, 12));
    c.setup(b);
    const DsiStatus s = b.dsi.enable(output_tgl());
    const bool ok = s == c.want && !b.dsi.enabled() && b.logged(seq(MipiSequence::PowerOff)) && b.logged("io0-") == c.io_released &&
                    (!c.io_released || b.m.r.peek(0x6B094) == 0) && !(b.m.r.peek(0x7B008) >> 31) && !(b.m.r.peek(0x6B400) >> 31);
    if (!ok) {
      printf("enable failure case %s: %s\n", c.name, dsi_status_name(s));
      CHECK(false);
    }
  }
  // DSC PPS refused.
  {
    Bench b(info_of(Platform::TigerLake, 12));
    b.rec.fail = "pps";
    DsiOutput o = output_tgl();
    o.dsc_bpp_x16 = 128;
    o.config.video_mode = DsiVideoMode::Burst;
    CHECK(b.dsi.enable(o) == DsiStatus::HookFailed && b.logged("io0-"));
  }
  // Disable keeps going after a failure and returns the first.
  {
    Bench b(info_of(Platform::TigerLake, 12));
    CHECK(b.dsi.enable(output_tgl()) == DsiStatus::Ok);
    b.m.transconf_follows = false;
    b.m.ulps_follows = false;
    b.log.clear();
    CHECK(b.dsi.disable(output_tgl()) == DsiStatus::TranscoderTimeout && !b.dsi.enabled());
    CHECK(b.logged("io0-") && b.logged(seq(MipiSequence::PowerOff)) && b.m.r.peek(0x6B094) == 0);
  }
}

}  // namespace

int main() {
  test_clocks();
  test_dphy_and_timeouts();
  test_func_conf();
  test_timings();
  test_packets();
  test_reads();
  test_dispatch_ulps_frames();
  test_sequences();
  test_enable_disable();
  test_variants();
  test_failures();
  if (g_failed) {
    printf("IntelDisplaySklDsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDsiTest: passed\n");
  return 0;
}
